#include "sfh/runtime_bridge.h"
#include <cstring>

namespace {
template <typename Function>
Function load_export(HMODULE module, const char* name) noexcept {
    static_assert(sizeof(Function) == sizeof(FARPROC));
    const auto address = GetProcAddress(module, name);
    Function function{};
    std::memcpy(&function, &address, sizeof(function));
    return function;
}
}
namespace sfh {
bool RuntimeApi::resolve(HMODULE module) noexcept {
    if (!module) return false;

    RuntimeApi resolved{};
    resolved.objc_getClass = load_export<ObjcGetClassFn>(module, "objc_getClass");
    resolved.sel_registerName = load_export<SelRegisterNameFn>(module, "sel_registerName");
    resolved.class_getInstanceMethod = load_export<ClassGetInstanceMethodFn>(module, "class_getInstanceMethod");
    resolved.class_getSuperclass = load_export<ClassGetSuperclassFn>(module, "class_getSuperclass");
    resolved.method_getImplementation = load_export<MethodGetImplementationFn>(module, "method_getImplementation");
    resolved.method_getTypeEncoding = load_export<MethodGetTypeEncodingFn>(module, "method_getTypeEncoding");
    resolved.method_setImplementation = load_export<MethodSetImplementationFn>(module, "method_setImplementation");
    resolved.object_getClass = load_export<ObjectGetClassFn>(module, "object_getClass");
    resolved.class_getInstanceVariable = load_export<ClassGetInstanceVariableFn>(module, "class_getInstanceVariable");
    resolved.ivar_getOffset = load_export<IvarGetOffsetFn>(module, "ivar_getOffset");
    resolved.ivar_getTypeEncoding = load_export<IvarGetTypeEncodingFn>(module, "ivar_getTypeEncoding");
    resolved.object_getIvar = load_export<ObjectGetIvarFn>(module, "object_getIvar");
    resolved.class_getInstanceSize = load_export<ClassGetInstanceSizeFn>(module, "class_getInstanceSize");
    resolved.objc_msg_lookup = load_export<ObjcMsgLookupFn>(module, "objc_msg_lookup");
    resolved.objc_msg_lookup_super = load_export<ObjcMsgLookupSuperFn>(module, "objc_msg_lookup_super");
    resolved.objc_allocateClassPair = load_export<ObjcAllocateClassPairFn>(module, "objc_allocateClassPair");
    resolved.class_addMethod = load_export<ClassAddMethodFn>(module, "class_addMethod");
    resolved.objc_registerClassPair = load_export<ObjcRegisterClassPairFn>(module, "objc_registerClassPair");
    resolved.objc_disposeClassPair = load_export<ObjcDisposeClassPairFn>(module, "objc_disposeClassPair");

    if (!resolved.objc_getClass || !resolved.sel_registerName ||
        !resolved.class_getInstanceMethod || !resolved.class_getSuperclass ||
        !resolved.method_getImplementation ||
        !resolved.method_getTypeEncoding || !resolved.method_setImplementation ||
        !resolved.object_getClass || !resolved.class_getInstanceVariable ||
        !resolved.ivar_getOffset || !resolved.ivar_getTypeEncoding || !resolved.object_getIvar ||
        !resolved.class_getInstanceSize || !resolved.objc_msg_lookup ||
        !resolved.objc_msg_lookup_super || !resolved.objc_allocateClassPair ||
        !resolved.class_addMethod || !resolved.objc_registerClassPair ||
        !resolved.objc_disposeClassPair) {
        return false;
    }

    *this = resolved;
    return true;
}

bool encoding_equals(const char* actual, std::string_view expected) noexcept {
    return actual && std::string_view{actual} == expected;
}

Selector RuntimeBridge::selector(const char* name) const noexcept {
    return name && api_.sel_registerName ? api_.sel_registerName(name) : nullptr;
}

ObjcMethod RuntimeBridge::instance_method(const char* class_name, Selector selector) const noexcept {
    if (!class_name || !selector || !api_.objc_getClass || !api_.class_getInstanceMethod) return nullptr;
    const auto cls = api_.objc_getClass(class_name);
    return cls ? api_.class_getInstanceMethod(cls, selector) : nullptr;
}

ObjcMethod RuntimeBridge::class_method(const char* class_name, Selector selector) const noexcept {
    if (!class_name || !selector || !api_.objc_getClass || !api_.object_getClass ||
        !api_.class_getInstanceMethod) {
        return nullptr;
    }
    const auto cls = api_.objc_getClass(class_name);
    if (!cls) return nullptr;
    const auto meta_class = api_.object_getClass(reinterpret_cast<ObjcId>(cls));
    return meta_class ? api_.class_getInstanceMethod(meta_class, selector) : nullptr;
}

ObjcClass RuntimeBridge::superclass(ObjcClass cls) const noexcept {
    return cls && api_.class_getSuperclass ? api_.class_getSuperclass(cls) : nullptr;
}

ObjcIvar RuntimeBridge::validated_ivar(ObjcClass cls, const char* name) const noexcept {
    if (!cls || !name || !api_.class_getInstanceVariable || !api_.ivar_getOffset ||
        !api_.class_getInstanceSize) {
        return nullptr;
    }
    const auto ivar = api_.class_getInstanceVariable(cls, name);
    if (!ivar) return nullptr;
    const auto offset = api_.ivar_getOffset(ivar);
    if (offset < 0) return nullptr;
    const auto instance_size = api_.class_getInstanceSize(cls);
    const auto storage_offset = static_cast<std::size_t>(offset);
    if (storage_offset > instance_size || sizeof(ObjcId) > instance_size - storage_offset) return nullptr;
    return ivar;
}

Imp RuntimeBridge::lookup_imp(ObjcId receiver, Selector selector) const noexcept {
    return receiver && selector && api_.objc_msg_lookup ? api_.objc_msg_lookup(receiver, selector) : nullptr;
}

Imp OriginalImpSlot::wait() noexcept {
    auto original = fast_imp_.load(std::memory_order_acquire);
    if (original != unpublished) return reinterpret_cast<Imp>(original);
    AcquireSRWLockExclusive(&lock_);
    while ((original = fast_imp_.load(std::memory_order_acquire)) == unpublished) {
        if (!SleepConditionVariableSRW(&ready_condition_, &lock_, INFINITE, 0)) {
            ReleaseSRWLockExclusive(&lock_);
            return nullptr;
        }
    }
    ReleaseSRWLockExclusive(&lock_);
    return reinterpret_cast<Imp>(original);
}

void OriginalImpSlot::publish(Imp original) noexcept {
    AcquireSRWLockExclusive(&lock_);
    fast_imp_.store(reinterpret_cast<std::uintptr_t>(original), std::memory_order_release);
    WakeAllConditionVariable(&ready_condition_);
    ReleaseSRWLockExclusive(&lock_);
}

HookTransaction::~HookTransaction() {
    if (!committed_) rollback();
}

Imp HookTransaction::stage(ObjcMethod method, std::string_view encoding, Imp replacement,
                           OriginalImpSlot& original_slot) noexcept {
    return stage(method, encoding, replacement, original_slot, nullptr);
}

Imp HookTransaction::stage(ObjcMethod method, std::string_view encoding, Imp replacement,
                           OriginalImpSlot& original_slot, Imp expected_original) noexcept {
    if (committed_ || !method || !replacement || !api_.method_getImplementation ||
        !api_.method_getTypeEncoding || !api_.method_setImplementation ||
        !encoding_equals(api_.method_getTypeEncoding(method), encoding)) {
        original_slot.publish(nullptr);
        return nullptr;
    }
    const auto restoration_candidate = api_.method_getImplementation(method);
    if (!restoration_candidate ||
        (expected_original && restoration_candidate != expected_original)) {
        original_slot.publish(nullptr);
        return nullptr;
    }
    try {
        records_.push_back({method, restoration_candidate});
    } catch (...) {
        original_slot.publish(nullptr);
        return nullptr;
    }
    const auto displaced = api_.method_setImplementation(method, replacement);
    if (!displaced) {
        if (api_.method_setImplementation(method, restoration_candidate)) records_.pop_back();
        original_slot.publish(nullptr);
        return nullptr;
    }
    records_.back().original = displaced;
    if (expected_original && displaced != expected_original) {
        if (api_.method_setImplementation(method, displaced)) records_.pop_back();
        original_slot.publish(nullptr);
        return nullptr;
    }
    original_slot.publish(displaced);
    return displaced;
}

bool HookTransaction::record_added(ObjcMethod method, std::string_view encoding, Imp rollback_imp,
                                   OriginalImpSlot& original_slot) noexcept {
    if (committed_ || !method || !rollback_imp || !api_.method_getTypeEncoding ||
        !api_.method_setImplementation ||
        !encoding_equals(api_.method_getTypeEncoding(method), encoding)) {
        original_slot.publish(nullptr);
        return false;
    }
    try {
        records_.push_back({method, rollback_imp});
    } catch (...) {
        api_.method_setImplementation(method, rollback_imp);
        original_slot.publish(nullptr);
        return false;
    }
    original_slot.publish(rollback_imp);
    return true;
}

void HookTransaction::commit() noexcept {
    committed_ = true;
}

bool HookTransaction::rollback_to(std::size_t checkpoint) noexcept {
    if (committed_ || checkpoint > records_.size()) return false;
    for (auto index = records_.size(); index != checkpoint; --index) {
        auto& record = records_[index - 1];
        if (api_.method_setImplementation(record.method, record.original)) {
            record.method = nullptr;
        }
    }
    std::size_t write_index = checkpoint;
    for (std::size_t index = checkpoint; index < records_.size(); ++index) {
        if (records_[index].method) records_[write_index++] = records_[index];
    }
    records_.resize(write_index);
    return records_.size() == checkpoint;
}

bool HookTransaction::rollback() noexcept {
    for (auto index = records_.size(); index != 0; --index) {
        auto& record = records_[index - 1];
        if (api_.method_setImplementation(record.method, record.original)) record.method = nullptr;
    }
    std::size_t write_index = 0;
    for (const auto& record : records_) {
        if (record.method) records_[write_index++] = record;
    }
    records_.resize(write_index);
    return records_.empty();
}
}
