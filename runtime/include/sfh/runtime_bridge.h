#pragma once
#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace sfh {
extern "C" {
struct objc_object;
struct objc_class;
struct objc_method;
struct objc_ivar;
struct objc_selector;

using ObjcId = objc_object*;
using ObjcClass = objc_class*;
using ObjcMethod = objc_method*;
using ObjcIvar = objc_ivar*;
using Selector = objc_selector*;
using Imp = ObjcId (*)(ObjcId, Selector, ...);
using ObjcBool = unsigned char;

struct ObjcSuper {
    ObjcId self;
    ObjcClass super_class;
};

using ObjcGetClassFn = ObjcClass (*)(const char*);
using SelRegisterNameFn = Selector (*)(const char*);
using ClassGetInstanceMethodFn = ObjcMethod (*)(ObjcClass, Selector);
using ClassGetSuperclassFn = ObjcClass (*)(ObjcClass);
using MethodGetImplementationFn = Imp (*)(ObjcMethod);
using MethodGetTypeEncodingFn = const char* (*)(ObjcMethod);
using MethodSetImplementationFn = Imp (*)(ObjcMethod, Imp);
using ObjectGetClassFn = ObjcClass (*)(ObjcId);
using ClassGetInstanceVariableFn = ObjcIvar (*)(ObjcClass, const char*);
using IvarGetOffsetFn = std::ptrdiff_t (*)(ObjcIvar);
using IvarGetTypeEncodingFn = const char* (*)(ObjcIvar);
using ObjectGetIvarFn = ObjcId (*)(ObjcId, ObjcIvar);
using ClassGetInstanceSizeFn = std::size_t (*)(ObjcClass);
using ObjcMsgLookupFn = Imp (*)(ObjcId, Selector);
using ObjcMsgLookupSuperFn = Imp (*)(ObjcSuper*, Selector);
using ObjcAllocateClassPairFn = ObjcClass (*)(ObjcClass, const char*, std::size_t);
using ClassAddMethodFn = ObjcBool (*)(ObjcClass, Selector, Imp, const char*);
using ObjcRegisterClassPairFn = void (*)(ObjcClass);
using ObjcDisposeClassPairFn = void (*)(ObjcClass);
}
struct RuntimeApi {
    ObjcGetClassFn objc_getClass{};
    SelRegisterNameFn sel_registerName{};
    ClassGetInstanceMethodFn class_getInstanceMethod{};
    ClassGetSuperclassFn class_getSuperclass{};
    MethodGetImplementationFn method_getImplementation{};
    MethodGetTypeEncodingFn method_getTypeEncoding{};
    MethodSetImplementationFn method_setImplementation{};
    ObjectGetClassFn object_getClass{};
    ClassGetInstanceVariableFn class_getInstanceVariable{};
    IvarGetOffsetFn ivar_getOffset{};
    IvarGetTypeEncodingFn ivar_getTypeEncoding{};
    ObjectGetIvarFn object_getIvar{};
    ClassGetInstanceSizeFn class_getInstanceSize{};
    ObjcMsgLookupFn objc_msg_lookup{};
    ObjcMsgLookupSuperFn objc_msg_lookup_super{};
    ObjcAllocateClassPairFn objc_allocateClassPair{};
    ClassAddMethodFn class_addMethod{};
    ObjcRegisterClassPairFn objc_registerClassPair{};
    ObjcDisposeClassPairFn objc_disposeClassPair{};

    bool resolve(HMODULE module) noexcept;
};

bool encoding_equals(const char* actual, std::string_view expected) noexcept;

class RuntimeBridge {
public:
    explicit RuntimeBridge(const RuntimeApi& api) noexcept : api_(api) {}

    Selector selector(const char* name) const noexcept;
    ObjcMethod instance_method(const char* class_name, Selector selector) const noexcept;
    ObjcMethod class_method(const char* class_name, Selector selector) const noexcept;
    ObjcClass superclass(ObjcClass cls) const noexcept;
    ObjcIvar validated_ivar(ObjcClass cls, const char* name) const noexcept;
    Imp lookup_imp(ObjcId receiver, Selector selector) const noexcept;

private:
    const RuntimeApi& api_;
};

struct HookRecord {
    ObjcMethod method;
    Imp original;
};

class OriginalImpSlot {
public:
    OriginalImpSlot() noexcept = default;

    OriginalImpSlot(const OriginalImpSlot&) = delete;
    OriginalImpSlot& operator=(const OriginalImpSlot&) = delete;

    Imp wait() noexcept;

private:
    friend class HookTransaction;
    void publish(Imp original) noexcept;

    SRWLOCK lock_ = SRWLOCK_INIT;
    CONDITION_VARIABLE ready_condition_ = CONDITION_VARIABLE_INIT;
    static constexpr std::uintptr_t unpublished = 1;
    std::atomic<std::uintptr_t> fast_imp_{unpublished};
};

class HookTransaction {
public:
    explicit HookTransaction(const RuntimeApi& api) noexcept : api_(api) {}
    ~HookTransaction();

    HookTransaction(const HookTransaction&) = delete;
    HookTransaction& operator=(const HookTransaction&) = delete;

    Imp stage(ObjcMethod method, std::string_view encoding, Imp replacement,
              OriginalImpSlot& original_slot) noexcept;
    Imp stage(ObjcMethod method, std::string_view encoding, Imp replacement,
              OriginalImpSlot& original_slot, Imp expected_original) noexcept;
    bool record_added(ObjcMethod method, std::string_view encoding, Imp rollback_imp,
                      OriginalImpSlot& original_slot) noexcept;
    std::size_t checkpoint() const noexcept { return records_.size(); }
    bool rollback_to(std::size_t checkpoint) noexcept;
    void commit() noexcept;
    bool rollback() noexcept;

private:
    const RuntimeApi& api_;
    std::vector<HookRecord> records_;
    bool committed_{};
};
}
