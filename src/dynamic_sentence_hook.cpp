#include "sfh/dynamic_sentence_hook.h"

#include "sfh/native_json.h"
#include "sfh/objc_objects.h"
#include "sfh/story_runtime_abi.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfh {

namespace {

constexpr std::string_view construct_encoding{"@12@0:4@8"};
constexpr std::string_view path_encoding{"@8@0:4"};
constexpr std::string_view utf8_encoding{"r*8@0:4"};
constexpr std::string_view string_factory_encoding{"@12@0:4r*8"};
constexpr std::string_view tidy_encoding{"@12@0:4@8"};
constexpr std::size_t maximum_hook_depth = 64;
constexpr std::size_t maximum_output_bytes = 1024U * 1024U;

using ConstructFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using ObjectFn = ObjcId (*)(ObjcId, Selector);
using TidyFn = ObjcId (*)(ObjcId, Selector, ObjcId);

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

enum class FailureReason : std::uint32_t {
    probe_contract = 1U << 0,
    runtime_path = 1U << 1,
    tls_depth = 1U << 2,
    tls_balance = 1U << 3,
    original_missing = 1U << 4,
    invalid_utf8 = 1U << 5,
    missing_capture = 1U << 6,
    duplicate_capture = 1U << 7,
    invalid_layout = 1U << 8,
    output_limit = 1U << 9,
    string_factory = 1U << 10,
    tidy = 1U << 11,
    mutable_commit = 1U << 12,
    exception = 1U << 13,
    stage = 1U << 14,
    already_installed = 1U << 15,
    original_result = 1U << 16,
};

const char* failure_name(FailureReason reason) noexcept {
    switch (reason) {
    case FailureReason::probe_contract: return "probe_contract";
    case FailureReason::runtime_path: return "runtime_path";
    case FailureReason::tls_depth: return "tls_depth";
    case FailureReason::tls_balance: return "tls_balance";
    case FailureReason::original_missing: return "original_missing";
    case FailureReason::invalid_utf8: return "invalid_utf8";
    case FailureReason::missing_capture: return "missing_capture";
    case FailureReason::duplicate_capture: return "duplicate_capture";
    case FailureReason::invalid_layout: return "invalid_layout";
    case FailureReason::output_limit: return "output_limit";
    case FailureReason::string_factory: return "string_factory";
    case FailureReason::tidy: return "tidy";
    case FailureReason::mutable_commit: return "mutable_commit";
    case FailureReason::exception: return "exception";
    case FailureReason::stage: return "stage";
    case FailureReason::already_installed: return "already_installed";
    case FailureReason::original_result: return "original_result";
    }
    return "unknown";
}

struct Frame {
    std::string runtime_path;
    const CompiledLayout* layout{};
    std::vector<std::string> slots;
    std::vector<bool> captured;
    std::optional<std::string> wrapper_effective;
};

struct ThreadTrace {
    std::vector<Frame> frames;
    bool failed{};

    void clear() noexcept {
        frames.clear();
        failed = false;
    }
};

thread_local ThreadTrace thread_trace;
thread_local bool finalizing_root{};

struct FinalizingGuard {
    FinalizingGuard() noexcept : previous(finalizing_root) { finalizing_root = true; }
    ~FinalizingGuard() { finalizing_root = previous; }
    bool previous{};
};

HookStateSlot<DynamicSentenceHookState::State> hook_state;
std::mutex hook_install_mutex;

ObjcId dynamic_sentence_hook(ObjcId self, Selector command, ObjcId value) noexcept;

}

struct DynamicSentenceHookState::State {
    State(const RuntimeApi& api_value, std::shared_ptr<const RuntimeLayouts> layouts_value,
          bool static_zh_value, Logger* logger_value, const LocaleState* locale_value,
          bool cleanup_enabled, PunctuationRules rules)
        : api(api_value), layouts(std::move(layouts_value)), static_zh(static_zh_value),
          logger(logger_value), locale(locale_value) {
        if (cleanup_enabled) {
            if (rules.replacements.empty()) rules = compiled_punctuation_rules();
            punctuation.emplace(std::move(rules));
        }
    }

    bool is_zh() const noexcept {
        return locale ? locale->mode() == LocaleMode::zh : static_zh;
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    std::shared_ptr<const RuntimeLayouts> layouts;
    bool static_zh{};
    Logger* logger{};
    const LocaleState* locale{};
    std::optional<CompiledPunctuationRules> punctuation;
    ObjcMethod method{};
    ObjcMethod path_method{};
    ObjcClass content_class{};
    std::array<std::atomic<ObjcClass>, 4> pathless_classes{};
    Imp target_implementation{};
    Selector path_selector{};
    Imp path_implementation{};
    Selector tidy_selector{};
    Selector set_string_selector{};
    OriginalImpSlot original;
    HookGate* gate{};
    std::atomic_uint32_t logged_failures{};
    bool prepared{};
    bool stage_started{};
    bool retired{};
};

namespace {

void log_failure(DynamicSentenceHookState::State& state, FailureReason reason) noexcept {
    const auto bit = static_cast<std::uint32_t>(reason);
    if (state.logger && (state.logged_failures.fetch_or(bit, std::memory_order_relaxed) & bit) == 0) {
        state.logger->write(LogSeverity::warning,
                            "dynamic sentence layout fallback reason=%s", failure_name(reason));
    }
}

bool read_string(DynamicSentenceHookState::State& state, ObjcId value,
                 std::string& output, FailureReason reason) noexcept {
    const auto& objects = state.objects;
    const auto* utf8 = objects.utf8_string(value);
    if (!utf8) {
        log_failure(state, reason);
        return false;
    }
    try {
        const std::string_view view{utf8};
        if (!utf8::valid_utf8(view)) {
            log_failure(state, FailureReason::invalid_utf8);
            return false;
        }
        output.assign(view);
        return true;
    } catch (...) {
        log_failure(state, FailureReason::exception);
        return false;
    }
}

bool runtime_path(DynamicSentenceHookState::State& state, ObjcId value,
                  std::string& output) noexcept {
    if (!value || !state.path_selector || !state.path_implementation) {
        log_failure(state, FailureReason::runtime_path);
        return false;
    }
    try {
        // constructOutputFrom: also receives literal NSStrings during combat.
        // A cached TextGenContent IMP would read its ivars from the wrong object.
        const auto cls = state.api.object_getClass(value);
        auto implementation = state.path_implementation;
        if (cls != state.content_class) {
            if (!cls) {
                log_failure(state, FailureReason::runtime_path);
                return false;
            }
            std::atomic<ObjcClass>* vacant{};
            for (auto& slot : state.pathless_classes) {
                const auto cached = slot.load(std::memory_order_relaxed);
                if (cached == cls) {
                    log_failure(state, FailureReason::runtime_path);
                    return false;
                }
                if (!cached && !vacant) vacant = &slot;
            }
            const auto method = state.api.class_getInstanceMethod(cls, state.path_selector);
            if (!method || !encoding_equals(state.api.method_getTypeEncoding(method), path_encoding)) {
                if (vacant) {
                    ObjcClass empty{};
                    vacant->compare_exchange_strong(empty, cls, std::memory_order_relaxed);
                }
                log_failure(state, FailureReason::runtime_path);
                return false;
            }
            implementation = state.api.objc_msg_lookup(value, state.path_selector);
        }
        if (!implementation) {
            log_failure(state, FailureReason::runtime_path);
            return false;
        }
        const auto path = typed_imp<ObjectFn>(implementation)(value, state.path_selector);
        return read_string(state, path, output, FailureReason::runtime_path) && !output.empty();
    } catch (...) {
        log_failure(state, FailureReason::runtime_path);
        return false;
    }
}

std::optional<std::size_t> parent_capture_index(const Frame& parent,
                                                std::string_view path) noexcept {
    if (!parent.layout) return std::nullopt;
    for (std::size_t index = 0; index < parent.layout->captures.size(); ++index) {
        if (parent.layout->captures[index].runtime_path == path) return index;
    }
    return std::nullopt;
}

bool compose_frame(DynamicSentenceHookState::State& state, const Frame& frame,
                   std::string& output) noexcept {
    if (!frame.layout) return false;
    if (std::ranges::any_of(frame.captured, [](bool captured) { return !captured; })) {
        log_failure(state, FailureReason::missing_capture);
        return false;
    }
    try {
        std::vector<std::string_view> slots;
        slots.reserve(frame.slots.size());
        for (const auto& slot : frame.slots) slots.push_back(slot);
        auto composed = compose_layout(*frame.layout, slots, maximum_output_bytes);
        if (!composed.ok()) {
            log_failure(state, composed.error == LayoutApplyError::output_too_large
                ? FailureReason::output_limit : FailureReason::invalid_layout);
            return false;
        }
        if (composed.output.find('\0') != std::string::npos) {
            log_failure(state, FailureReason::invalid_utf8);
            return false;
        }
        output = std::move(composed.output);
        return true;
    } catch (...) {
        log_failure(state, FailureReason::exception);
        return false;
    }
}

ObjcId finalize_root(DynamicSentenceHookState::State& state, ObjcId self,
                     ObjcId original_result, const std::string& effective) noexcept {
    if (!state.is_zh()) return original_result;
    const auto* original_text = state.objects.utf8_string(original_result);
    if (!original_text || !utf8::valid_utf8(original_text)) {
        log_failure(state, FailureReason::invalid_utf8);
        return original_result;
    }
    try {
        const auto& objects = state.objects;
        const auto temporary = objects.string_with_utf8(effective.c_str());
        if (!temporary) {
            log_failure(state, FailureReason::string_factory);
            return original_result;
        }
        const auto tidy_implementation = state.api.objc_msg_lookup
            ? state.api.objc_msg_lookup(self, state.tidy_selector) : nullptr;
        if (!tidy_implementation) {
            log_failure(state, FailureReason::tidy);
            return original_result;
        }
        FinalizingGuard guard;
        auto tidied = typed_imp<TidyFn>(tidy_implementation)(
            self, state.tidy_selector, temporary);
        const auto* tidied_text = tidied ? objects.utf8_string(tidied) : nullptr;
        if (!tidied_text || !utf8::valid_utf8(tidied_text)) {
            log_failure(state, FailureReason::tidy);
            return original_result;
        }
        std::string cleaned;
        if (state.punctuation && state.punctuation->repair(tidied_text, cleaned, true)) {
            if (const auto replacement = objects.string_with_utf8(cleaned.c_str()))
                tidied = replacement;
        }

        if (objects.set_string(original_result, tidied)) return original_result;
        const auto cls = state.api.object_getClass
            ? state.api.object_getClass(original_result) : nullptr;
        const auto setter_method = cls && state.api.class_getInstanceMethod
            ? state.api.class_getInstanceMethod(cls, state.set_string_selector) : nullptr;
        if (!setter_method) return tidied;
        log_failure(state, FailureReason::mutable_commit);
        return original_result;
    } catch (...) {
        log_failure(state, FailureReason::exception);
        return original_result;
    }
}

ObjcId dynamic_sentence_hook(ObjcId self, Selector command, ObjcId value) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->gate) return nullptr;
    auto call = state->gate->enter();
    const auto original = state->original.wait();
    if (!original) {
        log_failure(*state, FailureReason::original_missing);
        return nullptr;
    }
    bool original_called{};
    ObjcId original_result{};
    const auto call_original_once = [&]() noexcept -> ObjcId {
        if (original_called) return original_result;
        original_called = true;
        try {
            original_result = typed_imp<ConstructFn>(original)(self, command, value);
        } catch (...) {
            original_result = nullptr;
        }
        return original_result;
    };
    if (!call.extension_enabled() || !state->is_zh() || finalizing_root) {
        return call_original_once();
    }

    const auto entry_depth = thread_trace.frames.size();
    const bool root = entry_depth == 0;
    // A root can fail before a frame is pushed (for example, when its path is
    // unavailable).  Keep that failure marker while calling the vanilla
    // implementation so recursive child hooks cannot start a fresh root
    // session and partially translate a result that must fall back atomically.
    if (root && !thread_trace.failed) thread_trace.clear();
    if (thread_trace.failed) return call_original_once();
    bool pushed{};
    try {
        std::string path;
        if (!runtime_path(*state, value, path)) {
            thread_trace.failed = true;
            const auto result = call_original_once();
            if (root) thread_trace.clear();
            return result;
        }
        if (entry_depth >= maximum_hook_depth) {
            log_failure(*state, FailureReason::tls_depth);
            thread_trace.failed = true;
            const auto result = call_original_once();
            if (root) thread_trace.clear();
            return result;
        }
        Frame frame;
        frame.runtime_path = std::move(path);
        frame.layout = state->layouts->find_by_runtime_path(frame.runtime_path);
        if (frame.layout) {
            frame.slots.resize(frame.layout->captures.size());
            frame.captured.resize(frame.layout->captures.size());
        }
        thread_trace.frames.push_back(std::move(frame));
        pushed = true;
        call_original_once();
        if (!original_result) {
            log_failure(*state, FailureReason::original_result);
            thread_trace.failed = true;
        }
        if (thread_trace.frames.size() != entry_depth + 1) {
            log_failure(*state, FailureReason::tls_balance);
            thread_trace.failed = true;
            if (thread_trace.frames.size() > entry_depth) thread_trace.frames.resize(entry_depth);
            if (root) thread_trace.clear();
            return original_result;
        }

        auto completed = std::move(thread_trace.frames.back());
        thread_trace.frames.pop_back();
        pushed = false;
        std::string effective;
        bool has_effective{};
        if (completed.layout && !thread_trace.failed) {
            has_effective = compose_frame(*state, completed, effective);
            if (!has_effective) thread_trace.failed = true;
        } else if (completed.wrapper_effective && !thread_trace.failed) {
            effective = std::move(*completed.wrapper_effective);
            has_effective = true;
        }

        std::optional<std::size_t> capture;
        if (entry_depth != 0) {
            capture = parent_capture_index(thread_trace.frames.back(), completed.runtime_path);
        }
        if (capture && !thread_trace.failed) {
            if (!has_effective) {
                has_effective = read_string(*state, original_result, effective,
                                            FailureReason::invalid_utf8);
                if (!has_effective) thread_trace.failed = true;
            }
            auto& parent = thread_trace.frames.back();
            if (!thread_trace.failed && parent.captured[*capture]) {
                log_failure(*state, FailureReason::duplicate_capture);
                thread_trace.failed = true;
            } else if (!thread_trace.failed) {
                parent.slots[*capture] = std::move(effective);
                parent.captured[*capture] = true;
            }
        } else if (entry_depth != 0 && has_effective && !thread_trace.failed) {
            auto& parent = thread_trace.frames.back();
            if (!parent.layout && parent.wrapper_effective) {
                log_failure(*state, FailureReason::duplicate_capture);
                thread_trace.failed = true;
            } else if (!parent.layout) {
                parent.wrapper_effective = std::move(effective);
            }
        }

        if (!root) return original_result;
        ObjcId result = original_result;
        if (!thread_trace.failed && completed.layout && has_effective && original_result) {
            result = finalize_root(*state, self, original_result, effective);
        }
        thread_trace.clear();
        return result;
    } catch (...) {
        log_failure(*state, FailureReason::exception);
        thread_trace.failed = true;
        if (pushed && thread_trace.frames.size() > entry_depth) {
            thread_trace.frames.resize(entry_depth);
        }
        call_original_once();
        if (root) thread_trace.clear();
        return original_result;
    }
}

}

DynamicSentenceHookState::DynamicSentenceHookState(
    const RuntimeApi& api, std::shared_ptr<const RuntimeLayouts> layouts,
    bool static_zh, Logger* logger, const LocaleState* locale, bool cleanup_enabled,
    PunctuationRules rules) noexcept {
    try {
        if ((static_zh || locale) && layouts && layouts->layout_count() != 0) {
            state_ = std::make_shared<State>(api, std::move(layouts), static_zh, logger, locale,
                                             cleanup_enabled, std::move(rules));
            if (logger) logger->write(LogSeverity::info,
                                      "dynamic sentence layouts loaded count=%u",
                                      static_cast<unsigned>(state_->layouts->layout_count()));
        }
    } catch (...) {
    }
}

bool DynamicSentenceHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->prepared || state_->stage_started || state_->retired) return false;
        const auto& api = state_->api;
        if (!api.objc_getClass || !api.sel_registerName || !api.class_getInstanceMethod ||
            !api.method_getImplementation || !api.method_getTypeEncoding ||
            !api.method_setImplementation || !api.object_getClass || !api.objc_msg_lookup) {
            log_failure(*state_, FailureReason::probe_contract);
            return false;
        }
        const auto probe = inspect_dynamic_sentence_runtime(api);
        if (!probe.construct_output || !probe.direct_children || !probe.path) {
            log_failure(*state_, FailureReason::probe_contract);
            return false;
        }

        const auto combat_class = api.objc_getClass("CombatTextGenerator");
        const auto content_class = api.objc_getClass("TextGenContent");
        const auto string_class = api.objc_getClass("NSString");
        const auto construct_selector = bridge.selector("constructOutputFrom:");
        const auto path_selector = bridge.selector("path");
        const auto utf8_selector = bridge.selector("UTF8String");
        const auto factory_selector = bridge.selector("stringWithUTF8String:");
        const auto tidy_selector = bridge.selector("tidyPunctuationAndCasing:");
        const auto set_string_selector = bridge.selector("setString:");
        const auto construct_method = combat_class
            ? api.class_getInstanceMethod(combat_class, construct_selector) : nullptr;
        const auto path_method = content_class
            ? api.class_getInstanceMethod(content_class, path_selector) : nullptr;
        const auto utf8_method = string_class
            ? api.class_getInstanceMethod(string_class, utf8_selector) : nullptr;
        const auto string_meta = string_class ? api.object_getClass(
            reinterpret_cast<ObjcId>(string_class)) : nullptr;
        const auto factory_method = string_meta
            ? api.class_getInstanceMethod(string_meta, factory_selector) : nullptr;
        const auto tidy_method = combat_class
            ? api.class_getInstanceMethod(combat_class, tidy_selector) : nullptr;
        if (!construct_method || !path_method || !utf8_method || !factory_method ||
            !tidy_method || !set_string_selector ||
            !encoding_equals(api.method_getTypeEncoding(construct_method), construct_encoding) ||
            !encoding_equals(api.method_getTypeEncoding(path_method), path_encoding) ||
            !encoding_equals(api.method_getTypeEncoding(utf8_method), utf8_encoding) ||
            !encoding_equals(api.method_getTypeEncoding(factory_method), string_factory_encoding) ||
            !encoding_equals(api.method_getTypeEncoding(tidy_method), tidy_encoding) ||
            !api.method_getImplementation(path_method) ||
            !api.method_getImplementation(factory_method) ||
            !api.method_getImplementation(tidy_method) ||
            api.method_getImplementation(construct_method) != probe.construct_output ||
            api.method_getImplementation(path_method) != probe.path) {
            log_failure(*state_, FailureReason::probe_contract);
            return false;
        }

        state_->method = construct_method;
        state_->path_method = path_method;
        state_->content_class = content_class;
        state_->target_implementation = probe.construct_output;
        state_->path_selector = path_selector;
        state_->path_implementation = probe.path;
        state_->tidy_selector = tidy_selector;
        state_->set_string_selector = set_string_selector;
        state_->gate = &gate;
        if (!hook_state.install(state_)) {
            log_failure(*state_, FailureReason::already_installed);
            return false;
        }
        gate.disable();
        state_->prepared = true;
        return true;
    } catch (...) {
        hook_state.clear(state_.get());
        log_failure(*state_, FailureReason::exception);
        return false;
    }
}

bool DynamicSentenceHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->stage_started || state_->retired) return false;
        state_->stage_started = true;
        if (!state_->api.method_getImplementation ||
            state_->api.method_getImplementation(state_->method) !=
                state_->target_implementation ||
            state_->api.method_getImplementation(state_->path_method) !=
                state_->path_implementation) {
            state_->prepared = false;
            state_->retired = true;
            hook_state.clear(state_.get());
            log_failure(*state_, FailureReason::probe_contract);
            return false;
        }
        const bool staged = transaction.stage(state_->method, construct_encoding,
                                               callback_imp(&dynamic_sentence_hook),
                                               state_->original,
                                               state_->target_implementation) != nullptr;
        if (!staged) {
            state_->stage_started = false;
            state_->prepared = false;
            state_->retired = true;
            hook_state.clear(state_.get());
            log_failure(*state_, FailureReason::stage);
        } else if (state_->logger) {
            state_->logger->write(LogSeverity::info,
                                  "dynamic sentence hook staged layouts=%u",
                                  static_cast<unsigned>(state_->layouts->layout_count()));
        }
        return staged;
    } catch (...) {
        state_->prepared = false;
        state_->retired = true;
        hook_state.clear(state_.get());
        log_failure(*state_, FailureReason::stage);
        return false;
    }
}

void DynamicSentenceHookState::retire_after_rollback() noexcept {
    if (!state_) return;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->retired) return;
        state_->retired = true;
        state_->prepared = false;
        hook_state.clear(state_.get());
    } catch (...) {
    }
}

}
