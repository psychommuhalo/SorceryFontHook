#include "spirit_hook.h"

#include "sfh/objc_objects.h"

#include <atomic>
#include <bit>
#include <cstdint>
#include <mutex>
#include <vector>

namespace sfh {

struct SpiritHookState::State {
    State(const RuntimeApi& api_value, const Config& config, Logger* logger_value)
        : api(api_value), mappings(config.spirit_names().begin(), config.spirit_names().end()),
          logger(logger_value) {}

    RuntimeApi api;
    std::vector<SpiritNameMapping> mappings;
    Logger* logger{};
    ObjcMethod method{};
    OriginalImpSlot original;
    HookGate* gate{};
    std::atomic_flag mapping_logged = ATOMIC_FLAG_INIT;
    bool prepared{};
    bool stage_started{};
    bool retired{};
};

namespace {

constexpr std::string_view spirit_encoding =
    "@44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32i36i40";

using SpiritFn = ObjcId (*)(ObjcId, Selector, SpiritFrame, ObjcId, ObjcId,
                            std::int32_t, std::int32_t, std::int32_t);

std::atomic<std::shared_ptr<SpiritHookState::State>> hook_state;
std::mutex hook_install_mutex;

template <typename Function>
Function typed_imp(Imp implementation) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Function>(implementation);
}

template <typename Function>
Imp callback_imp(Function callback) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Imp>(callback);
}

const SpiritNameMapping* mapping_for(const SpiritHookState::State& state,
                                     std::string_view original) noexcept {
    for (const auto& mapping : state.mappings) {
        if (mapping.original_name == original) return &mapping;
    }
    return nullptr;
}

ObjcId spirit_hook(ObjcId self, Selector command, SpiritFrame frame,
                   ObjcId name, ObjcId description, std::int32_t is_spirit,
                   std::int32_t no_spirit, std::int32_t is_female) noexcept {
    const auto state = hook_state.load(std::memory_order_acquire);
    if (!state || !state->gate) return nullptr;
    auto call = state->gate->enter();
    const auto original = state->original.wait();
    if (!original) return nullptr;
    const auto delegate = [&](ObjcId selected_name) noexcept -> ObjcId {
        try {
            return typed_imp<SpiritFn>(original)(self, command, frame, selected_name,
                                                  description, is_spirit, no_spirit, is_female);
        } catch (...) {
            return nullptr;
        }
    };
    if (!call.extension_enabled() || !name) return delegate(name);

    try {
        const ObjcObjects objects(state->api);
        const auto* original_utf8 = objects.utf8_string(name);
        if (!original_utf8) return delegate(name);
        const auto* mapping = mapping_for(*state, original_utf8);
        if (!mapping) return delegate(name);
        const auto replacement = objects.string_with_utf8(mapping->display_name.c_str());
        if (!replacement) return delegate(name);
        if (state->logger && !state->mapping_logged.test_and_set(std::memory_order_relaxed)) {
            state->logger->write(LogSeverity::info, "spirit name mapped %s -> %s",
                                 mapping->original_name.c_str(), mapping->display_name.c_str());
        }
        return delegate(replacement);
    } catch (...) {
        return delegate(name);
    }
}

}

SpiritHookState::SpiritHookState(const RuntimeApi& api, const Config& config,
                                 Logger* logger) noexcept {
    try {
        if (!config.spirit_names().empty()) state_ = std::make_shared<State>(api, config, logger);
    } catch (...) {
    }
}

bool SpiritHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->prepared || state_->stage_started || state_->retired) return false;
        const auto& api = state_->api;
        if (!api.objc_getClass || !api.sel_registerName || !api.class_getInstanceMethod ||
            !api.method_getImplementation || !api.method_getTypeEncoding ||
            !api.method_setImplementation || !api.object_getClass || !api.objc_msg_lookup) {
            return false;
        }

        const auto spirit_class = api.objc_getClass("SpiritView");
        const auto string_class = api.objc_getClass("NSString");
        const auto spirit_selector = bridge.selector(
            "initWithFrame:spiritName:description:isSpirit:noSpirit:isFemale:");
        const auto utf8_selector = bridge.selector("UTF8String");
        const auto string_selector = bridge.selector("stringWithUTF8String:");
        const auto spirit_method = spirit_class
            ? api.class_getInstanceMethod(spirit_class, spirit_selector) : nullptr;
        const auto utf8_method = string_class
            ? api.class_getInstanceMethod(string_class, utf8_selector) : nullptr;
        const auto string_method = bridge.class_method("NSString", string_selector);
        if (!spirit_class || !string_class || !spirit_method || !utf8_method || !string_method ||
            !encoding_equals(api.method_getTypeEncoding(spirit_method), spirit_encoding) ||
            !encoding_equals(api.method_getTypeEncoding(utf8_method), "r*8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(string_method), "@12@0:4r*8")) {
            return false;
        }

        state_->method = spirit_method;
        state_->gate = &gate;
        gate.disable();
        std::shared_ptr<State> expected;
        if (!hook_state.compare_exchange_strong(expected, state_, std::memory_order_acq_rel)) {
            return false;
        }
        state_->prepared = true;
        return true;
    } catch (...) {
        auto installed = state_;
        hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
        return false;
    }
}

bool SpiritHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->stage_started || state_->retired) return false;
        state_->stage_started = true;
        const bool staged = transaction.stage(state_->method, spirit_encoding,
                                                callback_imp(&spirit_hook),
                                                state_->original) != nullptr;
        if (staged && state_->logger) {
            state_->logger->write(LogSeverity::info, "spirit name hook staged mappings=%u",
                                 static_cast<unsigned>(state_->mappings.size()));
        }
        return staged;
    } catch (...) {
        return false;
    }
}

void SpiritHookState::retire_after_rollback() noexcept {
    if (!state_) return;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->retired) return;
        state_->retired = true;
        state_->prepared = false;
        if (state_->stage_started) return;
        auto installed = state_;
        hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
    } catch (...) {
    }
}

}
