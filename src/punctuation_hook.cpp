#include "sfh/punctuation_hook.h"

#include "sfh/native_json.h"
#include "sfh/objc_objects.h"

#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace sfh {

struct PunctuationHookState::State {
    State(const RuntimeApi& api_value, const LocaleState* locale_state_value,
          bool static_zh_value, Logger* logger_value, PunctuationRules rules_value) noexcept
        : api(api_value), locale_state(locale_state_value), static_zh(static_zh_value),
          logger(logger_value), rules(rules_value) {}

    bool is_zh() const noexcept {
        return locale_state ? locale_state->mode() == LocaleMode::zh : static_zh;
    }

    RuntimeApi api;
    const LocaleState* locale_state{};
    bool static_zh{};
    Logger* logger{};
    const PunctuationRules rules;
    ObjcMethod method{};
    OriginalImpSlot original;
    ObjcMethod pronoun_method{};
    OriginalImpSlot pronoun_original;
    ObjcIvar enemy_dictionary{};
    Selector object_for_key{};
    std::ptrdiff_t player_is_female_offset{-1};
    std::size_t player_is_female_size{};
    HookGate* gate{};
    std::atomic_uint32_t repairs{};
    std::atomic_flag unavailable_logged = ATOMIC_FLAG_INIT;
    std::atomic_flag fallback_logged = ATOMIC_FLAG_INIT;
    std::atomic_flag repair_summary_logged = ATOMIC_FLAG_INIT;
    bool prepared{};
    bool stage_started{};
    bool retired{};
};

PunctuationRules compiled_punctuation_rules() {
    PunctuationRules rules;
    const auto add = [&rules](char16_t first, char16_t second, char16_t replacement) {
        rules.replacements.push_back({std::u16string{first, second}, std::u16string{replacement}});
    };
    constexpr char16_t commas[]{u',', u'\u3001', u'\uff0c'};
    constexpr char16_t terminals[]{u'.', u'!', u'?', u'\u3002', u'\uff01', u'\uff1f'};
    for (const auto terminal : terminals) {
        for (const auto comma : commas) add(terminal, comma, u'\uff0c');
    }
    for (const auto comma : commas) {
        for (const auto terminal : terminals) {
            const auto replacement = terminal == u'.' || terminal == u'\u3002' ? u'\u3002' :
                terminal == u'!' || terminal == u'\uff01' ? u'\uff01' : u'\uff1f';
            add(comma, terminal, replacement);
        }
    }
    for (const auto first : {u',', u'\uff0c'}) {
        for (const auto second : {u',', u'\uff0c'}) add(first, second, u'\uff0c');
    }
    add(u'\u3001', u'\u3001', u'\uff0c');
    for (const auto first : {u'.', u'\u3002'}) {
        for (const auto second : {u'.', u'\u3002'}) add(first, second, u'\u3002');
    }
    for (const auto first : {u'!', u'\uff01'}) {
        for (const auto second : {u'!', u'\uff01'}) add(first, second, u'\uff01');
    }
    for (const auto first : {u'?', u'\uff1f'}) {
        for (const auto second : {u'?', u'\uff1f'}) add(first, second, u'\uff1f');
    }
    for (const auto first : {u':', u'\uff1a'}) {
        for (const auto second : {u':', u'\uff1a'}) add(first, second,
            first == u':' && second == u':' ? u':' : u'\uff1a');
    }
    for (const auto first : {u';', u'\uff1b'}) {
        for (const auto second : {u';', u'\uff1b'}) add(first, second,
            first == u';' && second == u';' ? u';' : u'\uff1b');
    }
    return rules;
}

namespace {

constexpr std::string_view combat_encoding{"@12@0:4@8"};

using CombatFn = ObjcId (*)(ObjcId, Selector, ObjcId);

std::atomic<std::shared_ptr<PunctuationHookState::State>> hook_state;
// A captured replacement IMP can be invoked after rollback.  Retain its
// original delegate independently of the gate so this path remains valid
// after the gate's stack owner and the active state have gone away.
std::atomic<std::shared_ptr<PunctuationHookState::State>> retired_hook_state;
std::mutex hook_install_mutex;
thread_local bool punctuation_hook_active{};
thread_local bool pronoun_hook_active{};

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

struct ReentrancyGuard {
    explicit ReentrancyGuard(bool& value) noexcept : slot(value), previous(value) { slot = true; }
    ~ReentrancyGuard() { slot = previous; }

    bool& slot;
    bool previous;
};

void log_unavailable(PunctuationHookState::State& state, const char* reason) noexcept {
    if (state.logger && !state.unavailable_logged.test_and_set(std::memory_order_relaxed)) {
        state.logger->write(LogSeverity::warning,
                            "combat zh punctuation hook unavailable reason=%s", reason);
    }
}

void log_fallback(PunctuationHookState::State& state, const char* reason) noexcept {
    if (state.logger && !state.fallback_logged.test_and_set(std::memory_order_relaxed)) {
        state.logger->write(LogSeverity::warning,
                            "combat zh punctuation hook fallback reason=%s", reason);
    }
}

bool valid_bmp_rule_string(std::u16string_view value, std::size_t minimum_size) noexcept {
    if (value.size() < minimum_size || value.size() > 8) return false;
    for (const auto codepoint : value) {
        if (codepoint == 0 || (codepoint >= 0xd800 && codepoint <= 0xdfff)) return false;
    }
    return true;
}

bool is_cjk_ideograph(std::uint32_t value) noexcept {
    return (value >= 0x3400 && value <= 0x4dbf) ||
        (value >= 0x4e00 && value <= 0x9fff) ||
        (value >= 0xf900 && value <= 0xfaff);
}

bool repair_plain_boundaries(std::string_view input, std::string& output,
                                    const PunctuationRules& rules,
                                    bool apply_punctuation_rules) {
    if (!utf8::valid_utf8(input) || input.find('\0') != std::string_view::npos || !rules.enabled ||
        rules.max_passes == 0 || rules.max_passes > 64 ||
        (!rules.remove_cjk_interword_spaces &&
         (!apply_punctuation_rules || rules.replacements.empty()))) return false;
    if (apply_punctuation_rules) {
        for (const auto& rule : rules.replacements) {
            if (!valid_bmp_rule_string(rule.from, 2) ||
                !valid_bmp_rule_string(rule.to, 1) || rule.to.size() > rule.from.size()) {
                return false;
            }
        }
    }

    std::vector<std::uint32_t> characters;
    characters.reserve(input.size());
    std::wstring error;
    if (!utf8::decode_utf8(input, characters, false, error)) return false;
    const auto has_cjk_context = [&]() noexcept {
        for (const auto value : characters) {
            if ((value >= 0x2e80 && value <= 0x9fff) ||
                (value >= 0xf900 && value <= 0xfaff) ||
                (value >= 0xff00 && value <= 0xffef)) return true;
        }
        return false;
    };
    if (rules.cjk_only && !has_cjk_context()) return false;

    const auto matches = [&rules](const std::vector<std::uint32_t>& value, std::size_t index,
                                  const std::u16string& from, std::size_t& end) noexcept {
        for (std::size_t part{}; part < from.size(); ++part) {
            if (rules.ignore_spaces_between && part != 0) {
                while (index < value.size() && (value[index] == ' ' || value[index] == '\t')) ++index;
            }
            if (index == value.size() || value[index] != from[part]) return false;
            ++index;
        }
        end = index;
        return true;
    };

    bool changed_any{};
    if (rules.remove_cjk_interword_spaces && characters.size() >= 3) {
        std::vector<std::uint32_t> compacted;
        compacted.reserve(characters.size());
        for (std::size_t index{}; index < characters.size();) {
            if ((characters[index] == ' ' || characters[index] == '\t') &&
                !compacted.empty() && is_cjk_ideograph(compacted.back())) {
                auto end = index;
                while (end < characters.size() &&
                       (characters[end] == ' ' || characters[end] == '\t')) ++end;
                if (end < characters.size() && is_cjk_ideograph(characters[end])) {
                    index = end;
                    changed_any = true;
                    continue;
                }
            }
            compacted.push_back(characters[index++]);
        }
        characters.swap(compacted);
    }

    std::vector<std::vector<std::uint32_t>> seen;
    seen.push_back(characters);
    for (std::uint32_t pass{}; apply_punctuation_rules && pass < rules.max_passes; ++pass) {
        std::vector<std::uint32_t> repaired;
        repaired.reserve(characters.size());
        bool changed{};
        for (std::size_t index{}; index < characters.size();) {
            bool replaced{};
            for (const auto& rule : rules.replacements) {
                std::size_t end{};
                if (!matches(characters, index, rule.from, end)) continue;
                for (const auto value : rule.to) repaired.push_back(value);
                index = end;
                changed = true;
                replaced = true;
                break;
            }
            if (!replaced) repaired.push_back(characters[index++]);
        }
        if (!changed) break;
        changed_any = true;
        if (!rules.repeat_until_stable) {
            characters.swap(repaired);
            break;
        }
        if (repaired == characters) return false;
        for (const auto& previous : seen) {
            if (previous == repaired) return false;
        }
        characters.swap(repaired);
        seen.push_back(characters);
        if (pass + 1 == rules.max_passes) return false;
    }

    if (!changed_any) return false;
    output.clear();
    for (const auto value : characters) {
        if (!utf8::append_utf8(value, output)) return false;
    }
    return true;
}

bool repair_chinese_boundaries_impl(std::string_view input, std::string& output,
                                    const PunctuationRules& rules,
                                    bool apply_punctuation_rules) {
    if (!utf8::valid_utf8(input) || input.find('\0') != std::string_view::npos) return false;
    if (input.find('<') == std::string_view::npos)
        return repair_plain_boundaries(input, output, rules, apply_punctuation_rules);
    std::string result;
    bool changed = false;
    const auto append_text = [&](std::string_view text) {
        std::string repaired;
        if (repair_plain_boundaries(text, repaired, rules, apply_punctuation_rules)) {
            result += repaired;
            changed = true;
        } else result += text;
    };
    std::size_t start = 0;
    for (std::size_t index = 0; index < input.size(); ++index) {
        if (input[index] != '<' || index + 1 == input.size()) continue;
        const char next = input[index + 1];
        if (!((next >= 'A' && next <= 'Z') || (next >= 'a' && next <= 'z') || next == '/')) continue;
        auto end = index + 1;
        char quote = 0;
        for (; end < input.size(); ++end) {
            const char value = input[end];
            if (quote) { if (value == quote) quote = 0; }
            else if (value == '\'' || value == '"') quote = value;
            else if (value == '>') break;
        }
        // An unfinished tag is not safe to rewrite, even its apparent text.
        if (end == input.size()) return false;
        append_text(input.substr(start, index - start));
        result += input.substr(index, end + 1 - index);
        index = end;
        start = end + 1;
    }
    append_text(input.substr(start));
    if (changed) output = std::move(result);
    return changed;
}

ObjcId punctuation_hook(ObjcId self, Selector command, ObjcId value) noexcept {
    const auto active_state = hook_state.load(std::memory_order_acquire);
    const auto state = active_state
        ? active_state : retired_hook_state.load(std::memory_order_acquire);
    if (!state) return nullptr;
    if (!active_state) {
        const auto original = state->original.wait();
        if (!original) return nullptr;
        try {
            return typed_imp<CombatFn>(original)(self, command, value);
        } catch (...) {
            return nullptr;
        }
    }
    if (!state->gate) return nullptr;
    auto call = state->gate->enter();
    const auto original = state->original.wait();
    if (!original) {
        log_fallback(*state, "original_missing");
        return nullptr;
    }
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<CombatFn>(original)(self, command, value);
        } catch (...) {
            return nullptr;
        }
    };
    if (punctuation_hook_active) return delegate();
    ReentrancyGuard guard{punctuation_hook_active};
    const auto original_result = delegate();
    if (!call.extension_enabled() || !original_result || !state->is_zh()) {
        return original_result;
    }

    try {
        const ObjcObjects objects(state->api);
        const auto* utf8 = objects.utf8_string(original_result);
        if (!utf8) {
            log_fallback(*state, "utf8_unavailable");
            return original_result;
        }
        if (!utf8::valid_utf8(std::string_view{utf8}) ||
            std::string_view{utf8}.find('\0') != std::string_view::npos) {
            log_fallback(*state, "invalid_utf8");
            return original_result;
        }
        std::string repaired;
        if (!repair_chinese_boundaries_impl(utf8, repaired, state->rules, true)) {
            return original_result;
        }
        const auto replacement = objects.string_with_utf8(repaired.c_str());
        if (!replacement) {
            log_fallback(*state, "replacement_unavailable");
            return original_result;
        }
        state->repairs.fetch_add(1, std::memory_order_relaxed);
        return replacement;
    } catch (...) {
        log_fallback(*state, "exception");
        return original_result;
    }
}

ObjcId chinese_pronoun(const PunctuationHookState::State& state, ObjcId self, ObjcId value) {
    const ObjcObjects objects(state.api);
    const auto* request_text = objects.utf8_string(value);
    if (!request_text) return nullptr;
    const std::string_view request{request_text};
    const bool possessive = request == "his" || request == "His";
    if (!possessive && request != "he" && request != "He") return nullptr;

    std::string_view gender;
    if (const auto dictionary = state.api.object_getIvar(self, state.enemy_dictionary)) {
        const auto cls = state.api.object_getClass(dictionary);
        const auto method = cls ? state.api.class_getInstanceMethod(cls, state.object_for_key) : nullptr;
        if (!method || !encoding_equals(state.api.method_getTypeEncoding(method), combat_encoding)) {
            return nullptr;
        }
        const auto lookup = state.api.objc_msg_lookup(dictionary, state.object_for_key);
        const auto key = objects.string_with_utf8("gender");
        if (!lookup || !key) return nullptr;
        const auto gender_value = typed_imp<CombatFn>(lookup)(dictionary, state.object_for_key, key);
        if (const auto* text = objects.utf8_string(gender_value)) gender = text;
    }

    const char* pronoun = "它";
    if (gender == "male") pronoun = "他";
    else if (gender == "female") pronoun = "她";
    else if (gender == "plural") pronoun = "它们";
    else if (gender == "neuterReflectPlayer" && state.player_is_female_offset >= 0 &&
             state.player_is_female_size != 0) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(self);
        bool is_female{};
        if (state.player_is_female_size == sizeof(int)) {
            int flag{};
            std::memcpy(&flag, bytes + state.player_is_female_offset, sizeof(flag));
            is_female = flag != 0;
        } else {
            is_female = bytes[state.player_is_female_offset] != 0;
        }
        pronoun = is_female ? "她" : "他";
    }

    std::string replacement{pronoun};
    if (possessive) replacement += "的";
    return objects.string_with_utf8(replacement.c_str());
}

ObjcId pronoun_hook(ObjcId self, Selector command, ObjcId value) noexcept {
    const auto active_state = hook_state.load(std::memory_order_acquire);
    const bool active = active_state && active_state->pronoun_method;
    const auto state = active ? active_state : retired_hook_state.load(std::memory_order_acquire);
    if (!state || !state->pronoun_method) return nullptr;
    const auto delegate = [&]() noexcept -> ObjcId {
        const auto original = state->pronoun_original.wait();
        if (!original) return nullptr;
        try {
            return typed_imp<CombatFn>(original)(self, command, value);
        } catch (...) {
            return nullptr;
        }
    };
    if (!active) return delegate();

    auto call = state->gate->enter();
    if (!call.extension_enabled() || !state->is_zh() || !self || !value || pronoun_hook_active) {
        return delegate();
    }
    ReentrancyGuard guard{pronoun_hook_active};
    try {
        if (const auto replacement = chinese_pronoun(*state, self, value)) return replacement;
    } catch (...) {
    }
    return delegate();
}

void prepare_pronoun(PunctuationHookState::State& state, RuntimeBridge& bridge, ObjcClass cls) noexcept {
    const auto& api = state.api;
    const auto selector = bridge.selector("genderedPronoun:");
    const auto method = selector ? api.class_getInstanceMethod(cls, selector) : nullptr;
    const auto original = method ? api.method_getImplementation(method) : nullptr;
    if (method && original && original != callback_imp(&pronoun_hook) &&
        encoding_equals(api.method_getTypeEncoding(method), combat_encoding) &&
        api.object_getIvar && api.ivar_getTypeEncoding) {
        const auto dictionary = bridge.validated_ivar(cls, "_enemyDictionary");
        const auto* type = dictionary ? api.ivar_getTypeEncoding(dictionary) : nullptr;
        const auto lookup = bridge.selector("objectForKey:");
        if (lookup && type && (std::string_view{type} == "@" || std::string_view{type}.starts_with("@\""))) {
            state.pronoun_method = method;
            state.enemy_dictionary = dictionary;
            state.object_for_key = lookup;

            if (api.class_getInstanceVariable && api.ivar_getOffset && api.class_getInstanceSize) {
                const auto player = api.class_getInstanceVariable(cls, "_playerIsFemale");
                const auto* player_type = player ? api.ivar_getTypeEncoding(player) : nullptr;
                if (player_type) {
                    const std::string_view encoding{player_type};
                    const std::size_t size = (encoding == "i" || encoding == "I") ? sizeof(int)
                        : (encoding == "C" || encoding == "c" || encoding == "B") ? 1u : 0u;
                    if (size != 0) {
                        const auto offset = api.ivar_getOffset(player);
                        const auto instance_size = api.class_getInstanceSize(cls);
                        if (offset >= 0 && static_cast<std::size_t>(offset) + size <= instance_size) {
                            state.player_is_female_offset = offset;
                            state.player_is_female_size = size;
                        }
                    }
                }
            }
            return;
        }
    }
    if (state.logger) {
        state.logger->write(LogSeverity::warning,
                            "combat zh pronoun hook unavailable reason=target_validation");
    }
}

}

bool repair_chinese_boundaries_utf8(
    std::string_view input, std::string& output, const PunctuationRules& rules,
    bool apply_punctuation_rules) {
    return repair_chinese_boundaries_impl(
        input, output, rules, apply_punctuation_rules);
}

PunctuationHookState::PunctuationHookState(const RuntimeApi& api, bool enabled,
                                           const LocaleState* locale_state, Logger* logger,
                                           PunctuationRules rules) noexcept {
    if (!enabled) return;
    try {
        if (rules.replacements.empty()) rules = compiled_punctuation_rules();
        state_ = std::make_shared<State>(api, locale_state, false, logger, rules);
    } catch (...) {
    }
}

PunctuationHookState::PunctuationHookState(const RuntimeApi& api, bool enabled, bool static_zh,
                                           Logger* logger, PunctuationRules rules) noexcept {
    if (!enabled || !static_zh) return;
    try {
        if (rules.replacements.empty()) rules = compiled_punctuation_rules();
        state_ = std::make_shared<State>(api, nullptr, true, logger, rules);
    } catch (...) {
    }
}

bool PunctuationHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->prepared || state_->stage_started || state_->retired) return false;
        const auto& api = state_->api;
        if ((!state_->locale_state && !state_->static_zh) || !api.objc_getClass || !api.sel_registerName ||
            !api.class_getInstanceMethod || !api.method_getImplementation ||
            !api.method_getTypeEncoding || !api.method_setImplementation ||
            !api.object_getClass || !api.objc_msg_lookup) {
            log_unavailable(*state_, "runtime_or_locale");
            return false;
        }
        const auto target_class = api.objc_getClass("CombatTextGenerator");
        const auto target_selector = bridge.selector("tidyPunctuationAndCasing:");
        const auto target_method = target_class
            ? api.class_getInstanceMethod(target_class, target_selector) : nullptr;
        const auto target_implementation = target_method
            ? api.method_getImplementation(target_method) : nullptr;
        if (!target_class || !target_selector || !target_method ||
            !encoding_equals(api.method_getTypeEncoding(target_method), combat_encoding) ||
            !target_implementation || target_implementation == callback_imp(&punctuation_hook)) {
            log_unavailable(*state_, "target_validation");
            return false;
        }

        state_->method = target_method;
        state_->gate = &gate;
        prepare_pronoun(*state_, bridge, target_class);
        std::shared_ptr<State> expected;
        if (!hook_state.compare_exchange_strong(expected, state_, std::memory_order_acq_rel)) {
            log_unavailable(*state_, "already_installed");
            return false;
        }
        gate.disable();
        state_->prepared = true;
        return true;
    } catch (...) {
        auto installed = state_;
        hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
        log_unavailable(*state_, "exception");
        return false;
    }
}

bool PunctuationHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->stage_started || state_->retired) return false;
        state_->stage_started = true;
        const bool staged = transaction.stage(state_->method, combat_encoding,
                                               callback_imp(&punctuation_hook),
                                               state_->original) != nullptr;
        if (!staged) {
            state_->stage_started = false;
            log_unavailable(*state_, "stage_failed");
            return false;
        }
        if (state_->pronoun_method &&
            !transaction.stage(state_->pronoun_method, combat_encoding, callback_imp(&pronoun_hook),
                               state_->pronoun_original) && state_->logger) {
            state_->logger->write(LogSeverity::warning,
                                  "combat zh pronoun hook unavailable reason=stage_failed");
        }
        if (state_->logger) {
            state_->logger->write(LogSeverity::info,
                                  "combat zh punctuation hook staged");
        }
        return true;
    } catch (...) {
        state_->stage_started = false;
        log_unavailable(*state_, "stage_exception");
        return false;
    }
}

void PunctuationHookState::retire_after_rollback() noexcept {
    if (!state_) return;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->retired) return;
        state_->retired = true;
        state_->prepared = false;
        state_->stage_started = false;
        retired_hook_state.store(state_, std::memory_order_release);
        const auto repairs = state_->repairs.load(std::memory_order_relaxed);
        if (repairs != 0 && state_->logger &&
            !state_->repair_summary_logged.test_and_set(std::memory_order_relaxed)) {
            state_->logger->write(LogSeverity::info,
                                  "combat zh punctuation cleanup repairs=%u",
                                  static_cast<unsigned>(repairs));
        }
        auto installed = state_;
        hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
    } catch (...) {
    }
}

}
