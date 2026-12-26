#include "sfh/runtime_bridge.h"
#include "sfh/hook_control.h"
#include "sfh/locale.h"
#include "test_framework.h"
#include "native_test_paths.h"
#include <Windows.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {
using namespace sfh;

ObjcMethod method_at(std::uintptr_t value) {
    return reinterpret_cast<ObjcMethod>(value);
}

ObjcIvar ivar_at(std::uintptr_t value) {
    return reinterpret_cast<ObjcIvar>(value);
}

ObjcClass class_at(std::uintptr_t value) {
    return reinterpret_cast<ObjcClass>(value);
}

Selector selector_at(std::uintptr_t value) {
    return reinterpret_cast<Selector>(value);
}

ObjcId imp_one(ObjcId, Selector, ...) { return reinterpret_cast<ObjcId>(1u); }
ObjcId imp_two(ObjcId, Selector, ...) { return reinterpret_cast<ObjcId>(2u); }
ObjcId imp_three(ObjcId, Selector, ...) { return reinterpret_cast<ObjcId>(3u); }
ObjcId replacement(ObjcId, Selector, ...) { return reinterpret_cast<ObjcId>(4u); }

ObjcClass fake_objc_get_class(const char*) {
    return class_at(1u);
}

std::array<Imp, 3> current_imps{};
std::vector<ObjcMethod> set_order;

struct SlotWaitCall {
    OriginalImpSlot* slot;
    HANDLE started;
    Imp result;
};

SlotWaitCall* racing_wait_call = nullptr;
HANDLE racing_wait_thread = nullptr;
DWORD racing_wait_started_result = WAIT_FAILED;
int retrying_set_calls = 0;
std::array<int, 3> restore_failures_remaining{};

std::size_t method_index(ObjcMethod method) {
    return static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(method) - 1u);
}

const char* fake_method_get_type_encoding(ObjcMethod method) {
    return method ? "v8@0:4" : nullptr;
}

Imp fake_method_get_implementation(ObjcMethod method) {
    return current_imps[method_index(method)];
}

Imp fake_stale_method_get_implementation(ObjcMethod) {
    return &imp_one;
}

Imp fake_method_set_implementation(ObjcMethod method, Imp value) {
    set_order.push_back(method);
    auto& current = current_imps[method_index(method)];
    const auto previous = current;
    current = value;
    return previous;
}

Imp fake_failed_method_set_implementation(ObjcMethod method, Imp value) {
    set_order.push_back(method);
    auto& current = current_imps[method_index(method)];
    const auto previous = current;
    current = value;
    return value == &replacement ? nullptr : previous;
}

Imp fake_retrying_method_set_implementation(ObjcMethod method, Imp value) {
    set_order.push_back(method);
    auto& current = current_imps[method_index(method)];
    ++retrying_set_calls;
    if (retrying_set_calls == 1) {
        current = value;
        return nullptr;
    }
    if (retrying_set_calls == 2) return nullptr;
    const auto previous = current;
    current = value;
    return previous;
}

Imp fake_selectively_failing_method_set_implementation(ObjcMethod method, Imp value) {
    set_order.push_back(method);
    const auto index = method_index(method);
    if (value != &replacement && restore_failures_remaining[index] > 0) {
        --restore_failures_remaining[index];
        return nullptr;
    }
    auto& current = current_imps[index];
    const auto previous = current;
    current = value;
    return previous;
}

DWORD WINAPI wait_for_original(void* context) {
    const auto call = static_cast<SlotWaitCall*>(context);
    SetEvent(call->started);
    call->result = call->slot->wait();
    return 0;
}

Imp fake_racing_method_set_implementation(ObjcMethod method, Imp value) {
    auto& current = current_imps[method_index(method)];
    const auto previous = current;
    current = value;
    if (value == &replacement && !racing_wait_thread && racing_wait_call) {
        racing_wait_thread = CreateThread(nullptr, 0, &wait_for_original,
                                          racing_wait_call, 0, nullptr);
        if (racing_wait_thread) {
            racing_wait_started_result = WaitForSingleObject(racing_wait_call->started, 1000);
        }
    }
    return previous;
}

ObjcIvar expected_ivar = ivar_at(1u);
std::ptrdiff_t fake_ivar_offset = 0;
std::size_t fake_instance_size = 0;

ObjcIvar fake_class_get_instance_variable(ObjcClass, const char*) {
    return expected_ivar;
}

std::ptrdiff_t fake_ivar_get_offset(ObjcIvar) {
    return fake_ivar_offset;
}

std::size_t fake_class_get_instance_size(ObjcClass) {
    return fake_instance_size;
}

ObjcClass looked_up_class = nullptr;
Selector looked_up_selector = nullptr;
std::vector<ObjcClass> method_lookup_classes;

Selector fake_sel_register_name(const char* name) {
    return std::strcmp(name, "method:") == 0 ? selector_at(1u) : nullptr;
}

ObjcClass fake_object_get_class(ObjcId object) {
    return object == reinterpret_cast<ObjcId>(class_at(1u)) ? class_at(2u) : nullptr;
}

ObjcClass fake_class_get_superclass(ObjcClass cls) {
    return cls == class_at(1u) ? class_at(3u) : nullptr;
}

ObjcMethod fake_class_get_instance_method(ObjcClass cls, Selector selector) {
    looked_up_class = cls;
    looked_up_selector = selector;
    method_lookup_classes.push_back(cls);
    return method_at(1u);
}

Imp fake_objc_msg_lookup(ObjcId receiver, Selector selector) {
    return receiver == reinterpret_cast<ObjcId>(1u) && selector == selector_at(1u)
        ? &imp_one
        : nullptr;
}
}

SFH_TEST(runtime_bridge_resolves_all_bundled_runtime_exports) {
    const auto path = sfh::test::game_directory() / L"objc2.dll";
    const auto msvcr100 = LoadLibraryExW(L"MSVCR100.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto msvcr = LoadLibraryExW(L"MSVCR120.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto msvcp = LoadLibraryExW(L"MSVCP120.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    SFH_REQUIRE(msvcr100 != nullptr);
    SFH_REQUIRE(msvcr != nullptr);
    SFH_REQUIRE(msvcp != nullptr);
    const auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    SFH_REQUIRE(module != nullptr);

    {
        sfh::RuntimeApi api{};
        SFH_REQUIRE(api.resolve(module));
        SFH_REQUIRE(api.objc_getClass != nullptr);
        SFH_REQUIRE(api.sel_registerName != nullptr);
        SFH_REQUIRE(api.class_getInstanceMethod != nullptr);
        SFH_REQUIRE(api.class_getSuperclass != nullptr);
        SFH_REQUIRE(api.method_getImplementation != nullptr);
        SFH_REQUIRE(api.method_getTypeEncoding != nullptr);
        SFH_REQUIRE(api.method_setImplementation != nullptr);
        SFH_REQUIRE(api.object_getClass != nullptr);
        SFH_REQUIRE(api.class_getInstanceVariable != nullptr);
        SFH_REQUIRE(api.ivar_getOffset != nullptr);
        SFH_REQUIRE(api.object_getIvar != nullptr);
        SFH_REQUIRE(api.class_getInstanceSize != nullptr);
        SFH_REQUIRE(api.objc_msg_lookup != nullptr);
        SFH_REQUIRE(api.objc_msg_lookup_super != nullptr);
        SFH_REQUIRE(api.objc_allocateClassPair != nullptr);
        SFH_REQUIRE(api.class_addMethod != nullptr);
        SFH_REQUIRE(api.objc_registerClassPair != nullptr);
        SFH_REQUIRE(api.objc_disposeClassPair != nullptr);
        sfh::RuntimeBridge bridge{api};
        SFH_REQUIRE(bridge.selector("alloc") != nullptr);

        // Regression test against real GNUstep objc2.dll: staging LocaleDeallocHook
        // on an already-initialized subclass inheriting dealloc must create a
        // subclass dtable slot, forward to parent, roll back cleanly, and re-stage.
        static int real_parent_deallocs = 0;
        static int real_child_deallocs = 0;
        static sfh::LocaleDeallocHook real_cleanup;
        struct RealObjcObject { sfh::ObjcClass isa; };
        const auto parent_dealloc = +[](sfh::ObjcId, sfh::Selector) noexcept {
            ++real_parent_deallocs;
        };
        const auto child_dealloc = +[](sfh::ObjcId self, sfh::Selector cmd) noexcept {
            ++real_child_deallocs;
            real_cleanup.forward(self, cmd);
        };
        real_parent_deallocs = 0;
        real_child_deallocs = 0;
        const auto dealloc_sel = api.sel_registerName("dealloc");
        const auto parent_cls = api.objc_allocateClassPair(nullptr, "SFHRealDeallocParent", 0);
        SFH_REQUIRE(parent_cls != nullptr);
        SFH_REQUIRE(api.class_addMethod(parent_cls, dealloc_sel,
                                        reinterpret_cast<sfh::Imp>(parent_dealloc), "v8@0:4") != 0);
        api.objc_registerClassPair(parent_cls);
        const auto child_cls = api.objc_allocateClassPair(parent_cls, "SFHRealDeallocChild", 0);
        SFH_REQUIRE(child_cls != nullptr);
        api.objc_registerClassPair(child_cls);

        RealObjcObject parent_obj{parent_cls};
        RealObjcObject child_obj{child_cls};
        // Force objc2.dll to install dtables for both classes before staging.
        const auto pre_imp = api.objc_msg_lookup(reinterpret_cast<sfh::ObjcId>(&child_obj), dealloc_sel);
        SFH_REQUIRE(pre_imp == reinterpret_cast<sfh::Imp>(parent_dealloc));
        SFH_REQUIRE(api.class_getInstanceMethod(child_cls, dealloc_sel) ==
                    api.class_getInstanceMethod(parent_cls, dealloc_sel));

        {
            sfh::HookTransaction tx(api);
            SFH_REQUIRE(real_cleanup.stage(api, tx, child_cls, reinterpret_cast<sfh::Imp>(child_dealloc)));
            SFH_REQUIRE(api.class_getInstanceMethod(child_cls, dealloc_sel) !=
                        api.class_getInstanceMethod(parent_cls, dealloc_sel));
            const auto child_imp = api.objc_msg_lookup(reinterpret_cast<sfh::ObjcId>(&child_obj), dealloc_sel);
            SFH_REQUIRE(child_imp == reinterpret_cast<sfh::Imp>(child_dealloc));
            reinterpret_cast<void (*)(sfh::ObjcId, sfh::Selector)>(child_imp)(
                reinterpret_cast<sfh::ObjcId>(&child_obj), dealloc_sel);
            SFH_REQUIRE(real_child_deallocs == 1 && real_parent_deallocs == 1);

            const auto parent_imp = api.objc_msg_lookup(reinterpret_cast<sfh::ObjcId>(&parent_obj), dealloc_sel);
            SFH_REQUIRE(parent_imp == reinterpret_cast<sfh::Imp>(parent_dealloc));
            reinterpret_cast<void (*)(sfh::ObjcId, sfh::Selector)>(parent_imp)(
                reinterpret_cast<sfh::ObjcId>(&parent_obj), dealloc_sel);
            SFH_REQUIRE(real_child_deallocs == 1 && real_parent_deallocs == 2);

            SFH_REQUIRE(tx.rollback());
            const auto restored = api.objc_msg_lookup(reinterpret_cast<sfh::ObjcId>(&child_obj), dealloc_sel);
            SFH_REQUIRE(restored == reinterpret_cast<sfh::Imp>(parent_dealloc));
            reinterpret_cast<void (*)(sfh::ObjcId, sfh::Selector)>(restored)(
                reinterpret_cast<sfh::ObjcId>(&child_obj), dealloc_sel);
            SFH_REQUIRE(real_child_deallocs == 1 && real_parent_deallocs == 3);
        }
        {
            sfh::HookTransaction retry_tx(api);
            SFH_REQUIRE(real_cleanup.stage(api, retry_tx, child_cls, reinterpret_cast<sfh::Imp>(child_dealloc)));
            const auto child_imp = api.objc_msg_lookup(reinterpret_cast<sfh::ObjcId>(&child_obj), dealloc_sel);
            SFH_REQUIRE(child_imp == reinterpret_cast<sfh::Imp>(child_dealloc));
            reinterpret_cast<void (*)(sfh::ObjcId, sfh::Selector)>(child_imp)(
                reinterpret_cast<sfh::ObjcId>(&child_obj), dealloc_sel);
            SFH_REQUIRE(real_child_deallocs == 2 && real_parent_deallocs == 4);
            SFH_REQUIRE(retry_tx.rollback());
        }
    }

    SFH_REQUIRE(FreeLibrary(module) != FALSE);
    SFH_REQUIRE(FreeLibrary(msvcp) != FALSE);
    SFH_REQUIRE(FreeLibrary(msvcr) != FALSE);
    SFH_REQUIRE(FreeLibrary(msvcr100) != FALSE);
}

SFH_TEST(runtime_bridge_compares_method_encodings_exactly) {
    SFH_REQUIRE(sfh::encoding_equals("v8@0:4", "v8@0:4"));
    SFH_REQUIRE(!sfh::encoding_equals("v8@0:4", "v8@0:4i8"));
    SFH_REQUIRE(!sfh::encoding_equals("v8@0:4i8", "v8@0:4"));
    SFH_REQUIRE(!sfh::encoding_equals(nullptr, ""));
}

SFH_TEST(runtime_bridge_gate_and_original_slot_timing) {
    RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_method_set_implementation;
    current_imps[0] = &imp_one;
    OriginalImpSlot slot;
    HookTransaction transaction(api);
    SFH_REQUIRE(transaction.stage(method_at(1), "v8@0:4", &replacement, slot) == &imp_one);

    HookGate gate;
    gate.enable();
    constexpr unsigned iterations = 1'000'000;
    unsigned matches = 0;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < iterations; ++i) {
        const auto token = gate.enter();
        const auto original = slot.wait();
        matches += token.extension_enabled() && original == &imp_one;
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    std::printf("HookGate and OriginalImpSlot: %u calls in %.3f ms\n", iterations, elapsed);
    SFH_REQUIRE(matches == iterations);
}

SFH_TEST(runtime_bridge_failed_resolution_does_not_publish_partial_api) {
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_objc_get_class;

    SFH_REQUIRE(!api.resolve(GetModuleHandleW(nullptr)));
    SFH_REQUIRE(api.objc_getClass == &fake_objc_get_class);
}

SFH_TEST(runtime_bridge_looks_up_instance_and_class_methods_on_correct_classes) {
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_objc_get_class;
    api.object_getClass = &fake_object_get_class;
    api.class_getInstanceMethod = &fake_class_get_instance_method;
    sfh::RuntimeBridge bridge{api};
    const auto selector = selector_at(1u);

    looked_up_class = nullptr;
    method_lookup_classes.clear();
    SFH_REQUIRE(bridge.instance_method("Class", selector) == method_at(1u));
    SFH_REQUIRE(method_lookup_classes.size() == 1u);
    SFH_REQUIRE(looked_up_class == class_at(1u));
    SFH_REQUIRE(looked_up_selector == selector);

    looked_up_class = nullptr;
    method_lookup_classes.clear();
    SFH_REQUIRE(bridge.class_method("Class", selector) == method_at(1u));
    SFH_REQUIRE(method_lookup_classes.size() == 1u);
    SFH_REQUIRE(looked_up_class == class_at(2u));
    SFH_REQUIRE(looked_up_selector == selector);
}

SFH_TEST(runtime_bridge_returns_only_a_runtime_reported_superclass) {
    sfh::RuntimeApi api{};
    api.class_getSuperclass = &fake_class_get_superclass;
    sfh::RuntimeBridge bridge{api};

    SFH_REQUIRE(bridge.superclass(class_at(1u)) == class_at(3u));
    SFH_REQUIRE(bridge.superclass(class_at(3u)) == nullptr);
    SFH_REQUIRE(bridge.superclass(nullptr) == nullptr);
}

SFH_TEST(runtime_bridge_registers_selectors_and_looks_up_imps) {
    sfh::RuntimeApi api{};
    api.sel_registerName = &fake_sel_register_name;
    api.objc_msg_lookup = &fake_objc_msg_lookup;
    sfh::RuntimeBridge bridge{api};

    const auto selector = bridge.selector("method:");
    SFH_REQUIRE(selector == selector_at(1u));
    SFH_REQUIRE(bridge.lookup_imp(reinterpret_cast<sfh::ObjcId>(1u), selector) == &imp_one);
}

SFH_TEST(runtime_bridge_validates_ivar_storage_bounds) {
    sfh::RuntimeApi api{};
    api.class_getInstanceVariable = &fake_class_get_instance_variable;
    api.ivar_getOffset = &fake_ivar_get_offset;
    api.class_getInstanceSize = &fake_class_get_instance_size;
    sfh::RuntimeBridge bridge{api};
    const auto cls = class_at(1u);

    fake_ivar_offset = 4;
    fake_instance_size = 8;
    SFH_REQUIRE(bridge.validated_ivar(cls, "_value") == expected_ivar);

    fake_ivar_offset = -1;
    SFH_REQUIRE(bridge.validated_ivar(cls, "_value") == nullptr);

    fake_ivar_offset = 5;
    SFH_REQUIRE(bridge.validated_ivar(cls, "_value") == nullptr);
}

SFH_TEST(runtime_bridge_rolls_back_three_methods_in_reverse_order) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();

    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot slot_one;
    sfh::OriginalImpSlot slot_two;
    sfh::OriginalImpSlot slot_three;
    SFH_REQUIRE(transaction.stage(method_at(1u), "v8@0:4", &replacement, slot_one));
    SFH_REQUIRE(transaction.stage(method_at(2u), "v8@0:4", &replacement, slot_two));
    SFH_REQUIRE(transaction.stage(method_at(3u), "v8@0:4", &replacement, slot_three));
    transaction.commit();
    set_order.clear();

    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(transaction.rollback());

    SFH_REQUIRE(set_order.size() == 3u);
    SFH_REQUIRE(set_order[0] == method_at(3u));
    SFH_REQUIRE(set_order[1] == method_at(2u));
    SFH_REQUIRE(set_order[2] == method_at(1u));
    SFH_REQUIRE(current_imps[0] == &imp_one);
    SFH_REQUIRE(current_imps[1] == &imp_two);
    SFH_REQUIRE(current_imps[2] == &imp_three);
}

SFH_TEST(runtime_bridge_rolls_back_only_the_optional_batch_after_checkpoint) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();

    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot required;
    sfh::OriginalImpSlot optional_one;
    sfh::OriginalImpSlot optional_two;
    SFH_REQUIRE(transaction.stage(method_at(1u), "v8@0:4", &replacement, required));
    const auto checkpoint = transaction.checkpoint();
    SFH_REQUIRE(transaction.stage(method_at(2u), "v8@0:4", &replacement, optional_one));
    SFH_REQUIRE(transaction.stage(method_at(3u), "v8@0:4", &replacement, optional_two));

    set_order.clear();
    SFH_REQUIRE(transaction.rollback_to(checkpoint));
    const std::vector<sfh::ObjcMethod> optional_rollback_order{
        method_at(3u), method_at(2u)};
    SFH_REQUIRE(set_order == optional_rollback_order);
    SFH_REQUIRE(current_imps[0] == &replacement);
    SFH_REQUIRE(current_imps[1] == &imp_two);
    SFH_REQUIRE(current_imps[2] == &imp_three);

    set_order.clear();
    SFH_REQUIRE(transaction.rollback());
    const std::vector<sfh::ObjcMethod> required_rollback_order{method_at(1u)};
    SFH_REQUIRE(set_order == required_rollback_order);
    SFH_REQUIRE(current_imps[0] == &imp_one);
}

SFH_TEST(runtime_bridge_reports_partial_rollback_and_retries_only_remaining_methods) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_selectively_failing_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();
    restore_failures_remaining = {};

    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot slot_one;
    sfh::OriginalImpSlot slot_two;
    sfh::OriginalImpSlot slot_three;
    SFH_REQUIRE(transaction.stage(method_at(1u), "v8@0:4", &replacement, slot_one));
    SFH_REQUIRE(transaction.stage(method_at(2u), "v8@0:4", &replacement, slot_two));
    SFH_REQUIRE(transaction.stage(method_at(3u), "v8@0:4", &replacement, slot_three));
    transaction.commit();
    set_order.clear();
    restore_failures_remaining = {1, 0, 1};

    SFH_REQUIRE(!transaction.rollback());
    SFH_REQUIRE(set_order.size() == 3u);
    SFH_REQUIRE(set_order[0] == method_at(3u));
    SFH_REQUIRE(set_order[1] == method_at(2u));
    SFH_REQUIRE(set_order[2] == method_at(1u));
    SFH_REQUIRE(current_imps[0] == &replacement);
    SFH_REQUIRE(current_imps[1] == &imp_two);
    SFH_REQUIRE(current_imps[2] == &replacement);
    set_order.clear();

    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(set_order.size() == 2u);
    SFH_REQUIRE(set_order[0] == method_at(3u));
    SFH_REQUIRE(set_order[1] == method_at(1u));
    SFH_REQUIRE(current_imps[0] == &imp_one);
    SFH_REQUIRE(current_imps[1] == &imp_two);
    SFH_REQUIRE(current_imps[2] == &imp_three);
    set_order.clear();

    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(set_order.empty());
}

SFH_TEST(runtime_bridge_rolls_back_the_implementation_displaced_by_the_setter) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_stale_method_get_implementation;
    api.method_setImplementation = &fake_method_set_implementation;
    current_imps = {&imp_two, &imp_two, &imp_three};
    set_order.clear();

    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot slot;
    SlotWaitCall call{&slot, CreateEventW(nullptr, TRUE, FALSE, nullptr), nullptr};
    SFH_REQUIRE(call.started != nullptr);
    const auto wait_thread = CreateThread(nullptr, 0, &wait_for_original, &call, 0, nullptr);
    SFH_REQUIRE(wait_thread != nullptr);
    SFH_REQUIRE(WaitForSingleObject(call.started, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(WaitForSingleObject(wait_thread, 10) == WAIT_TIMEOUT);

    const auto original = transaction.stage(method_at(1u), "v8@0:4", &replacement, slot);

    SFH_REQUIRE(original == &imp_two);
    SFH_REQUIRE(WaitForSingleObject(wait_thread, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(call.result == &imp_two);
    SFH_REQUIRE(CloseHandle(wait_thread) != FALSE);
    SFH_REQUIRE(CloseHandle(call.started) != FALSE);
    transaction.rollback();

    SFH_REQUIRE(current_imps[0] == &imp_two);
}

SFH_TEST(runtime_bridge_original_slot_waits_through_the_activation_window) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_stale_method_get_implementation;
    api.method_setImplementation = &fake_racing_method_set_implementation;
    current_imps = {&imp_two, &imp_two, &imp_three};

    sfh::OriginalImpSlot slot;
    SlotWaitCall call{&slot, CreateEventW(nullptr, TRUE, FALSE, nullptr), nullptr};
    SFH_REQUIRE(call.started != nullptr);
    racing_wait_call = &call;
    racing_wait_thread = nullptr;
    racing_wait_started_result = WAIT_FAILED;

    {
        sfh::HookTransaction transaction{api};
        SFH_REQUIRE(transaction.stage(method_at(1u), "v8@0:4", &replacement, slot) == &imp_two);
        SFH_REQUIRE(racing_wait_thread != nullptr);
        SFH_REQUIRE(racing_wait_started_result == WAIT_OBJECT_0);
        SFH_REQUIRE(WaitForSingleObject(racing_wait_thread, 1000) == WAIT_OBJECT_0);
        SFH_REQUIRE(call.result == &imp_two);
    }

    SFH_REQUIRE(CloseHandle(racing_wait_thread) != FALSE);
    SFH_REQUIRE(CloseHandle(call.started) != FALSE);
    racing_wait_thread = nullptr;
    racing_wait_call = nullptr;
}

SFH_TEST(runtime_bridge_removes_provisional_record_when_setter_fails) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_failed_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();

    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot slot;
    SlotWaitCall call{&slot, CreateEventW(nullptr, TRUE, FALSE, nullptr), nullptr};
    SFH_REQUIRE(call.started != nullptr);
    const auto wait_thread = CreateThread(nullptr, 0, &wait_for_original, &call, 0, nullptr);
    SFH_REQUIRE(wait_thread != nullptr);
    SFH_REQUIRE(WaitForSingleObject(call.started, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(WaitForSingleObject(wait_thread, 10) == WAIT_TIMEOUT);

    SFH_REQUIRE(!transaction.stage(method_at(1u), "v8@0:4", &replacement, slot));
    SFH_REQUIRE(WaitForSingleObject(wait_thread, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(call.result == nullptr);
    SFH_REQUIRE(set_order.size() == 2u);
    SFH_REQUIRE(current_imps[0] == &imp_one);
    SFH_REQUIRE(CloseHandle(wait_thread) != FALSE);
    SFH_REQUIRE(CloseHandle(call.started) != FALSE);
    set_order.clear();
    transaction.rollback();

    SFH_REQUIRE(set_order.empty());
    SFH_REQUIRE(current_imps[0] == &imp_one);
}

SFH_TEST(runtime_bridge_retains_record_when_emergency_restore_fails) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_retrying_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();
    retrying_set_calls = 0;

    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot slot;
    SlotWaitCall call{&slot, CreateEventW(nullptr, TRUE, FALSE, nullptr), nullptr};
    SFH_REQUIRE(call.started != nullptr);
    const auto wait_thread = CreateThread(nullptr, 0, &wait_for_original, &call, 0, nullptr);
    SFH_REQUIRE(wait_thread != nullptr);
    SFH_REQUIRE(WaitForSingleObject(call.started, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(WaitForSingleObject(wait_thread, 10) == WAIT_TIMEOUT);

    SFH_REQUIRE(!transaction.stage(method_at(1u), "v8@0:4", &replacement, slot));
    SFH_REQUIRE(WaitForSingleObject(wait_thread, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(call.result == nullptr);
    SFH_REQUIRE(retrying_set_calls == 2);
    SFH_REQUIRE(current_imps[0] == &replacement);

    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(retrying_set_calls == 3);
    SFH_REQUIRE(current_imps[0] == &imp_one);
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(retrying_set_calls == 3);

    SFH_REQUIRE(CloseHandle(wait_thread) != FALSE);
    SFH_REQUIRE(CloseHandle(call.started) != FALSE);
}

SFH_TEST(runtime_bridge_rejects_mismatched_hook_encoding) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();

    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot slot;
    SFH_REQUIRE(!transaction.stage(method_at(1u), "i8@0:4", &replacement, slot));
    SFH_REQUIRE(set_order.empty());
}

SFH_TEST(runtime_bridge_transaction_destructor_rolls_back_uncommitted_hook) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();

    {
        sfh::HookTransaction transaction{api};
        sfh::OriginalImpSlot slot;
        SFH_REQUIRE(transaction.stage(method_at(1u), "v8@0:4", &replacement, slot));
        set_order.clear();
    }

    SFH_REQUIRE(set_order.size() == 1u);
    SFH_REQUIRE(set_order[0] == method_at(1u));
    SFH_REQUIRE(current_imps[0] == &imp_one);
}

SFH_TEST(runtime_bridge_transaction_commit_keeps_staged_hook) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();

    {
        sfh::HookTransaction transaction{api};
        sfh::OriginalImpSlot slot;
        SFH_REQUIRE(transaction.stage(method_at(1u), "v8@0:4", &replacement, slot));
        transaction.commit();
        set_order.clear();
    }

    SFH_REQUIRE(set_order.empty());
    SFH_REQUIRE(current_imps[0] == &replacement);
}

SFH_TEST(runtime_bridge_transaction_rejects_stage_after_commit) {
    sfh::RuntimeApi api{};
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.method_getImplementation = &fake_method_get_implementation;
    api.method_setImplementation = &fake_method_set_implementation;
    current_imps = {&imp_one, &imp_two, &imp_three};
    set_order.clear();

    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot slot_one;
    sfh::OriginalImpSlot slot_two;
    SFH_REQUIRE(transaction.stage(method_at(1u), "v8@0:4", &replacement, slot_one));
    transaction.commit();
    set_order.clear();

    SFH_REQUIRE(!transaction.stage(method_at(2u), "v8@0:4", &replacement, slot_two));
    SFH_REQUIRE(set_order.empty());
    SFH_REQUIRE(current_imps[1] == &imp_two);
}
