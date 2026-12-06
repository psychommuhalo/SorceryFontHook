#include "sfh/punctuation_hook.h"
#include "test_framework.h"

#include <Windows.h>

#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

template <typename Pointer>
Pointer pointer_at(uintptr_t value) {
    return reinterpret_cast<Pointer>(value);
}

template <typename Function>
sfh::Imp as_imp(Function function) {
    static_assert(sizeof(Function) == sizeof(sfh::Imp));
    return std::bit_cast<sfh::Imp>(function);
}

using CombatFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);

constexpr uintptr_t combat_class_value = 10;
constexpr uintptr_t string_class_value = 11;
constexpr uintptr_t string_meta_value = 12;
constexpr uintptr_t combat_selector_value = 20;
constexpr uintptr_t utf8_selector_value = 21;
constexpr uintptr_t string_selector_value = 22;
constexpr uintptr_t source_string_value = 30;
constexpr uintptr_t replacement_string_value = 31;
constexpr uintptr_t original_result_value = 32;
constexpr uintptr_t method_base_value = 100;

std::array<sfh::Imp, 4> method_imps{};
std::array<const char*, 4> method_encodings{};
int original_calls{};
int utf8_calls{};
int string_calls{};
int setter_calls{};
bool target_class_present{true};
bool target_selector_present{true};
bool original_returned{};
bool fail_utf8{};
bool throw_utf8{};
bool fail_string{};
bool throw_string{};
bool reenter_original{};
bool reentering{};
bool fail_set{};
const char* result_utf8{"Hero"};
std::string requested_utf8;
sfh::ObjcId inner_result{};

sfh::ObjcClass combat_class() { return pointer_at<sfh::ObjcClass>(combat_class_value); }
sfh::ObjcClass string_class() { return pointer_at<sfh::ObjcClass>(string_class_value); }
sfh::ObjcClass string_meta() { return pointer_at<sfh::ObjcClass>(string_meta_value); }
sfh::Selector combat_selector() { return pointer_at<sfh::Selector>(combat_selector_value); }
sfh::Selector utf8_selector() { return pointer_at<sfh::Selector>(utf8_selector_value); }
sfh::Selector string_selector() { return pointer_at<sfh::Selector>(string_selector_value); }
sfh::ObjcId source_string() { return pointer_at<sfh::ObjcId>(source_string_value); }
sfh::ObjcId replacement_string() { return pointer_at<sfh::ObjcId>(replacement_string_value); }
sfh::ObjcMethod method_at(std::size_t index) {
    return pointer_at<sfh::ObjcMethod>(method_base_value + index);
}
std::size_t method_index(sfh::ObjcMethod method) {
    return reinterpret_cast<uintptr_t>(method) - method_base_value;
}

sfh::ObjcId original_combat(sfh::ObjcId self, sfh::Selector command, sfh::ObjcId value) {
    ++original_calls;
    original_returned = true;
    if (reenter_original && !reentering) {
        reentering = true;
        inner_result = std::bit_cast<CombatFn>(method_imps[1])(self, command, value);
        reentering = false;
    }
    return source_string();
}

const char* utf8_string(sfh::ObjcId object, sfh::Selector) {
    ++utf8_calls;
    if (throw_utf8) throw std::runtime_error("UTF8String failed");
    if (!original_returned || fail_utf8 || object != source_string()) return nullptr;
    return result_utf8;
}

sfh::ObjcId string_with_utf8(sfh::ObjcId, sfh::Selector, const char* value) {
    ++string_calls;
    if (throw_string) throw std::runtime_error("stringWithUTF8String failed");
    if (fail_string || !value) return nullptr;
    requested_utf8 = value;
    return replacement_string();
}

sfh::ObjcClass fake_get_class(const char* name) {
    if (std::string_view{name} == "CombatTextGenerator" && target_class_present) return combat_class();
    if (std::string_view{name} == "NSString") return string_class();
    return nullptr;
}

sfh::Selector fake_selector(const char* name) {
    if (std::string_view{name} == "tidyPunctuationAndCasing:" && target_selector_present) {
        return combat_selector();
    }
    if (std::string_view{name} == "UTF8String") return utf8_selector();
    if (std::string_view{name} == "stringWithUTF8String:") return string_selector();
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (object == reinterpret_cast<sfh::ObjcId>(string_class())) return string_meta();
    if (object == source_string() || object == replacement_string()) return string_class();
    return nullptr;
}

sfh::ObjcMethod fake_get_instance_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (cls == combat_class() && selector == combat_selector()) return method_at(1);
    if (cls == string_class() && selector == utf8_selector()) return method_at(2);
    if (cls == string_meta() && selector == string_selector()) return method_at(3);
    return nullptr;
}

const char* fake_get_encoding(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    return index < method_encodings.size() ? method_encodings[index] : nullptr;
}

sfh::Imp fake_get_implementation(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    return index < method_imps.size() ? method_imps[index] : nullptr;
}

sfh::Imp fake_set_implementation(sfh::ObjcMethod method, sfh::Imp replacement) {
    ++setter_calls;
    const auto index = method_index(method);
    if (index >= method_imps.size()) return nullptr;
    if (fail_set && index == 1) return nullptr;
    const auto displaced = method_imps[index];
    method_imps[index] = replacement;
    return displaced;
}

sfh::Imp fake_lookup(sfh::ObjcId receiver, sfh::Selector selector) {
    if (receiver == source_string() && selector == utf8_selector()) return method_imps[2];
    if (receiver == reinterpret_cast<sfh::ObjcId>(string_class()) && selector == string_selector()) {
        return method_imps[3];
    }
    return nullptr;
}

sfh::RuntimeApi fake_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_get_class;
    api.sel_registerName = &fake_selector;
    api.class_getInstanceMethod = &fake_get_instance_method;
    api.method_getImplementation = &fake_get_implementation;
    api.method_getTypeEncoding = &fake_get_encoding;
    api.method_setImplementation = &fake_set_implementation;
    api.object_getClass = &fake_object_get_class;
    api.objc_msg_lookup = &fake_lookup;
    return api;
}

void reset_fake() {
    method_imps = {nullptr, as_imp(&original_combat), as_imp(&utf8_string),
                   as_imp(&string_with_utf8)};
    method_encodings = {nullptr, "@12@0:4@8", "r*8@0:4", "@12@0:4r*8"};
    original_calls = 0;
    utf8_calls = 0;
    string_calls = 0;
    setter_calls = 0;
    target_class_present = true;
    target_selector_present = true;
    original_returned = false;
    fail_utf8 = false;
    throw_utf8 = false;
    fail_string = false;
    throw_string = false;
    reenter_original = false;
    reentering = false;
    fail_set = false;
    result_utf8 = "Hero";
    requested_utf8.clear();
    inner_result = nullptr;
}

sfh::ObjcId invoke() {
    return std::bit_cast<CombatFn>(method_imps[1])(
        pointer_at<sfh::ObjcId>(original_result_value), combat_selector(), source_string());
}

void retire(sfh::PunctuationHookState& hooks, sfh::HookTransaction& transaction,
            sfh::HookGate& gate) {
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
}

bool enter_isolated_punctuation_case(const wchar_t* case_name, const wchar_t* filter) {
    std::array<wchar_t, 128> selected{};
    const auto selected_length = GetEnvironmentVariableW(
        L"SFH_PUNCTUATION_HOOK_CASE", selected.data(), static_cast<DWORD>(selected.size()));
    if (selected_length != 0) {
        SFH_REQUIRE(selected_length < selected.size());
        return std::wstring_view{selected.data(), selected_length} == case_name;
    }

    std::array<wchar_t, MAX_PATH> executable{};
    const auto executable_length = GetModuleFileNameW(
        nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    SFH_REQUIRE(executable_length != 0 && executable_length < executable.size());
    std::wstring command = L"\"" + std::wstring(executable.data(), executable_length) +
        L"\" --filter " + filter;
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PUNCTUATION_HOOK_CASE", case_name) != 0);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"SFH_PUNCTUATION_HOOK_CASE", nullptr);
    SFH_REQUIRE(created != 0);
    SFH_REQUIRE(WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0);
    DWORD exit_code = 1;
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code) != 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    SFH_REQUIRE(exit_code == 0);
    return false;
}

class TempDirectory {
public:
    TempDirectory() {
        std::array<wchar_t, MAX_PATH> temporary_path{};
        std::array<wchar_t, MAX_PATH> temporary_name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(temporary_path.size()), temporary_path.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(temporary_path.data(), L"sfh", 0, temporary_name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(temporary_name.data(), error));
        SFH_REQUIRE(!error);
        SFH_REQUIRE(std::filesystem::create_directory(temporary_name.data(), error));
        SFH_REQUIRE(!error);
        path_ = temporary_name.data();
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

std::size_t occurrences(std::string_view text, std::string_view needle) {
    std::size_t count{};
    std::size_t position{};
    while ((position = text.find(needle, position)) != std::string_view::npos) {
        ++count;
        position += needle.size();
    }
    return count;
}

}

SFH_TEST(punctuation_transform_contract_repairs_only_final_composed_text_and_is_idempotent) {
    const auto rules = sfh::compiled_punctuation_rules();
    std::string output{"unchanged"};

    // A fan-in owner supplies the fully composed result, not individual slots.
    const std::string composed{"\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xEF\xBC\x8C\xE3\x80\x82"};
    SFH_REQUIRE(sfh::repair_chinese_boundaries_utf8(composed, output, rules));
    SFH_REQUIRE(output == "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82");

    // A second owner in the chain sees the already-normalized final result.
    output = "unchanged";
    SFH_REQUIRE(!sfh::repair_chinese_boundaries_utf8(
        "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82", output, rules));
    SFH_REQUIRE(output == "unchanged");

    // Legal Chinese slot punctuation, quotes, and brackets are not boundaries
    // to clean merely because the final composed text contains Han characters.
    output = "unchanged";
    const std::string legal_slots{
        "\xE4\xBB\x96\xE8\xAF\xB4\xEF\xBC\x9A\xE2\x80\x9C\xE5\xBF\xAB\xE8\xB5\xB0\xEF\xBC\x81\xEF\xBC\x9F\xE2\x80\xA6\xE2\x80\xA6\xEF\xBC\x88\xE7\x8E\xB0\xE5\x9C\xA8\xEF\xBC\x89\xE2\x80\x9D"};
    SFH_REQUIRE(!sfh::repair_chinese_boundaries_utf8(legal_slots, output, rules));
    SFH_REQUIRE(output == "unchanged");

    // Invalid input fails closed without exposing a partial replacement.
    output = "unchanged";
    SFH_REQUIRE(!sfh::repair_chinese_boundaries_utf8("\xE4\xBD", output, rules));
    SFH_REQUIRE(output == "unchanged");
}

SFH_TEST(punctuation_transform_preserves_markup_attributes_and_paragraph_breaks) {
    const auto rules = sfh::compiled_punctuation_rules();
    const std::string text = "\xE4\xBD\xA0\xEF\xBC\x8C\xE3\x80\x82";
    const std::string tag = "<a title='" + text + " > test'>";
    std::string output;
    SFH_REQUIRE(sfh::repair_chinese_boundaries_utf8(tag + text + "</a><br><br>" + text, output, rules));
    const std::string cleaned = "\xE4\xBD\xA0\xE3\x80\x82";
    SFH_REQUIRE(output == tag + cleaned + "</a><br><br>" + cleaned);
    std::string unchanged = "sentinel";
    SFH_REQUIRE(!sfh::repair_chinese_boundaries_utf8(output, unchanged, rules));
    SFH_REQUIRE(unchanged == "sentinel");
}

SFH_TEST(punctuation_hook_feature_flag_off_and_target_validation_fail_closed) {
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState disabled(api, false, &locale);
    SFH_REQUIRE(!disabled.prepare(bridge, gate));
    SFH_REQUIRE(setter_calls == 0);

    for (const auto failure : {0u, 1u, 2u, 3u}) {
        reset_fake();
        if (failure == 0) target_class_present = false;
        if (failure == 1) target_selector_present = false;
        if (failure == 2) method_encodings[1] = "invalid";
        if (failure == 3) method_imps[1] = nullptr;
        api = fake_api();
        sfh::RuntimeBridge invalid_bridge(api);
        sfh::PunctuationHookState hooks(api, true, &locale);
        SFH_REQUIRE(!hooks.prepare(invalid_bridge, gate));
        SFH_REQUIRE(setter_calls == 0);
    }
}

SFH_TEST(punctuation_hook_static_zh_profile_allows_cleanup_without_locale_poller) {
    if (!enter_isolated_punctuation_case(
            L"static_profile", L"punctuation_hook_static_zh_profile_allows_cleanup")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PunctuationHookState hooks(api, true, true);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82";
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82");
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_hook_duplicate_prepare_leaves_shared_gate_enabled) {
    if (!enter_isolated_punctuation_case(
            L"duplicate", L"punctuation_hook_duplicate_prepare_leaves_shared_gate_enabled")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState primary(api, true, &locale);
    SFH_REQUIRE(primary.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(primary.stage(transaction));
    transaction.commit();
    gate.enable();

    TempDirectory temporary;
    const auto log_path = temporary.path() / L"duplicate.log";
    sfh::Logger logger;
    SFH_REQUIRE(logger.open(log_path.c_str()));
    sfh::PunctuationHookState duplicate(api, true, &locale, &logger);
    SFH_REQUIRE(!duplicate.prepare(bridge, gate));
    {
        auto call = gate.enter();
        SFH_REQUIRE(call.extension_enabled());
    }
    logger.close();
    std::ifstream input(log_path, std::ios::binary);
    const std::string log{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    SFH_REQUIRE(log.find("reason=target_validation") != std::string::npos);
    retire(primary, transaction, gate);
}

SFH_TEST(punctuation_hook_repeats_only_boundary_rules_until_stable) {
    if (!enter_isolated_punctuation_case(
            L"chains", L"punctuation_hook_repeats_only_boundary_rules_until_stable")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState hooks(api, true, &locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xEF\xBC\x8C\xE3\x80\x82";
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82");
    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82\xEF\xBC\x8C";
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C");
    std::string long_chain{"\xE8\x8B\xB1\xE9\x9B\x84"};
    for (int index = 0; index < 64; ++index) long_chain += "\xEF\xBC\x8C";
    long_chain += "\xE3\x80\x82";
    result_utf8 = long_chain.c_str();
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82");
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_hook_applies_ordered_rules_through_spaces_and_chains) {
    if (!enter_isolated_punctuation_case(
            L"ordered_rules", L"punctuation_hook_applies_ordered_rules_through_spaces_and_chains")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationRules rules;
    rules.replacements = {
        {u".,", u"\uff0c"},
        {u"\uff0c\u3002", u"\u3002"},
        {u"\u2026\u2014", u"\u2026"},
    };
    sfh::PunctuationHookState hooks(api, true, &locale, nullptr, rules);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84. \t,\xE3\x80\x82";
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82");

    result_utf8 = "English. ,";
    const auto conversions_before = string_calls;
    SFH_REQUIRE(invoke() == source_string());
    SFH_REQUIRE(string_calls == conversions_before);

    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xE2\x80\xA6\xE2\x80\x94";
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "\xE8\x8B\xB1\xE9\x9B\x84\xE2\x80\xA6");
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_hook_returns_original_when_rules_cycle) {
    if (!enter_isolated_punctuation_case(
            L"rule_cycle", L"punctuation_hook_returns_original_when_rules_cycle")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationRules rules;
    rules.replacements = {
        {u"\uff0c\u3002", u"\u3002\uff0c"},
        {u"\u3002\uff0c", u"\uff0c\u3002"},
    };
    sfh::PunctuationHookState hooks(api, true, &locale, nullptr, rules);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82";
    const auto conversions_before = string_calls;
    SFH_REQUIRE(invoke() == source_string());
    SFH_REQUIRE(string_calls == conversions_before);
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_hook_rejects_one_character_rule_source) {
    if (!enter_isolated_punctuation_case(
            L"short_rule", L"punctuation_hook_rejects_one_character_rule_source")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationRules rules;
    rules.replacements = {{u"\uff0c", u"\u3002"}};
    sfh::PunctuationHookState hooks(api, true, &locale, nullptr, rules);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C";
    const auto conversions_before = string_calls;
    SFH_REQUIRE(invoke() == source_string());
    SFH_REQUIRE(string_calls == conversions_before);
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_hook_honors_developer_rule_settings) {
    if (!enter_isolated_punctuation_case(
            L"rule_settings", L"punctuation_hook_honors_developer_rule_settings")) return;
    sfh::PunctuationRules rules;
    rules.replacements = {
        {u".,", u"\uff0c"},
        {u"\uff0c\u3002", u"\u3002"},
    };

    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    rules.cjk_only = false;
    rules.ignore_spaces_between = false;
    rules.repeat_until_stable = false;
    sfh::PunctuationHookState english(api, true, &locale, nullptr, rules);
    SFH_REQUIRE(english.prepare(bridge, gate));
    sfh::HookTransaction english_transaction(api);
    SFH_REQUIRE(english.stage(english_transaction));
    english_transaction.commit();
    gate.enable();
    result_utf8 = "English.,";
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "English\xEF\xBC\x8C");

    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84. \t,";
    SFH_REQUIRE(invoke() == source_string());

    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84.,\xE3\x80\x82";
    const auto one_pass_conversions_before = string_calls;
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(string_calls == one_pass_conversions_before + 1);
    SFH_REQUIRE(requested_utf8 == "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82");
    retire(english, english_transaction, gate);
}

SFH_TEST(punctuation_hook_failed_stage_retires_state_for_later_attempt) {
    if (!enter_isolated_punctuation_case(
            L"stage_failure", L"punctuation_hook_failed_stage_retires_state_for_later_attempt")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState first(api, true, &locale);
    SFH_REQUIRE(first.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    fail_set = true;
    SFH_REQUIRE(!first.stage(transaction));
    fail_set = false;
    retire(first, transaction, gate);

    sfh::PunctuationHookState retry(api, true, &locale);
    SFH_REQUIRE(retry.prepare(bridge, gate));
}

SFH_TEST(punctuation_hook_repairs_four_zh_boundaries_after_original_and_preserves_other_text) {
    if (!enter_isolated_punctuation_case(
            L"boundaries", L"punctuation_hook_repairs_four_zh_boundaries")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState hooks(api, true, &locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    const std::array pairs{
        std::pair{"\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82", "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82"},
        std::pair{"\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82\xEF\xBC\x8C", "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C"},
        std::pair{"\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xEF\xBC\x8C", "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C"},
        std::pair{"\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82\xE3\x80\x82", "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82"},
        std::pair{"\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82\xEF\xBC\x8C\xE3\x80\x82", "\xE8\x8B\xB1\xE9\x9B\x84\xE3\x80\x82"},
        std::pair{"\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xEF\xBC\x8C\xEF\xBC\x8C", "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C"},
        // Runtime formatStrings can leave an ASCII sentence stop and spaces
        // immediately before a translated Chinese comma.
        std::pair{"The Skunkbear.\xEF\xBC\x8C\xE4\xBD\x86", "The Skunkbear\xEF\xBC\x8C\xE4\xBD\x86"},
        std::pair{"The Skunkbear. \xEF\xBC\x8C\xE4\xBD\x86", "The Skunkbear\xEF\xBC\x8C\xE4\xBD\x86"},
        std::pair{"The Skunkbear.  \xEF\xBC\x8C\xE4\xBD\x86", "The Skunkbear\xEF\xBC\x8C\xE4\xBD\x86"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94\xE3\x80\x82 \xEF\xBC\x8C\xE4\xBD\x86", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x8C\xE4\xBD\x86"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94\xE3\x80\x82 ,\xE4\xBD\x86", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x8C\xE4\xBD\x86"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x8C \xE3\x80\x82\xE4\xBD\x86", "\xE8\x87\xAD\xE6\xB0\x94\xE3\x80\x82\xE4\xBD\x86"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94!\t,\xE4\xBD\x86", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x8C\xE4\xBD\x86"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94, .\xE4\xBD\x86", "\xE8\x87\xAD\xE6\xB0\x94\xE3\x80\x82\xE4\xBD\x86"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x81\xEF\xBC\x81", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x81"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x9F \xEF\xBC\x9F", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x9F"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x9A\xEF\xBC\x9A", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x9A"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94!\xEF\xBC\x81", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x81"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94?\xEF\xBC\x9F", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x9F"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94:\xEF\xBC\x9A", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x9A"},
        std::pair{"\xE8\x87\xAD\xE6\xB0\x94;\xEF\xBC\x9B", "\xE8\x87\xAD\xE6\xB0\x94\xEF\xBC\x9B"},
    };
    for (const auto& [input, expected] : pairs) {
        result_utf8 = input;
        const auto original_before = original_calls;
        SFH_REQUIRE(invoke() == replacement_string());
        SFH_REQUIRE(original_calls == original_before + 1);
        SFH_REQUIRE(requested_utf8 == expected);
    }
    SFH_REQUIRE(original_returned);

    const std::array unchanged{
        "English, . ?!",
        "A. , B",
        "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x81\xEF\xBC\x9F",
        "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x9A\xEF\xBC\x9B",
        "\xE8\x8B\xB1\xE9\x9B\x84\xE2\x80\xA6\xE2\x80\xA6",
        "\"\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\"",
    };
    for (const auto input : unchanged) {
        result_utf8 = input;
        const auto conversion_before = string_calls;
        SFH_REQUIRE(invoke() == source_string());
        SFH_REQUIRE(string_calls == conversion_before);
    }

    locale.set_mode(sfh::LocaleMode::en);
    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82";
    const auto conversion_before = string_calls;
    SFH_REQUIRE(invoke() == source_string());
    SFH_REQUIRE(string_calls == conversion_before);
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_hook_delegates_conversion_failures_and_tls_recursion) {
    if (!enter_isolated_punctuation_case(
            L"fallbacks", L"punctuation_hook_delegates_conversion_failures")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState hooks(api, true, &locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();
    result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82";

    for (const auto failure : {0u, 1u, 2u, 3u, 4u}) {
        fail_utf8 = failure == 0;
        throw_utf8 = failure == 1;
        fail_string = failure == 2;
        throw_string = failure == 3;
        if (failure == 4) result_utf8 = "\xE4\xBD";
        const auto conversion_before = string_calls;
        SFH_REQUIRE(invoke() == source_string());
        SFH_REQUIRE(string_calls == conversion_before + (failure == 2 || failure == 3 ? 1 : 0));
        fail_utf8 = false;
        throw_utf8 = false;
        fail_string = false;
        throw_string = false;
        result_utf8 = "\xE8\x8B\xB1\xE9\x9B\x84\xEF\xBC\x8C\xE3\x80\x82";
    }

    reenter_original = true;
    const auto original_before = original_calls;
    const auto conversion_before = string_calls;
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(original_calls == original_before + 2);
    SFH_REQUIRE(inner_result == source_string());
    SFH_REQUIRE(string_calls == conversion_before + 1);
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_hook_logs_aggregate_and_stale_callback_delegates_after_rollback) {
    if (!enter_isolated_punctuation_case(
            L"retire", L"punctuation_hook_logs_aggregate_and_stale_callback")) return;
    reset_fake();
    TempDirectory temporary;
    const auto log_path = temporary.path() / L"punctuation.log";
    sfh::Logger logger;
    SFH_REQUIRE(logger.open(log_path.c_str()));
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState hooks(api, true, &locale, &logger);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    result_utf8 = "private-player-text\xEF\xBC\x8C\xE3\x80\x82";
    fail_utf8 = true;
    SFH_REQUIRE(invoke() == source_string());
    fail_utf8 = false;
    for (int index = 0; index < 4; ++index) {
        SFH_REQUIRE(invoke() == replacement_string());
    }
    const auto captured = std::bit_cast<CombatFn>(method_imps[1]);
    retire(hooks, transaction, gate);
    logger.close();

    std::ifstream input(log_path, std::ios::binary);
    const std::string log{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    SFH_REQUIRE(occurrences(log, "combat zh punctuation cleanup repairs=4") == 1);
    SFH_REQUIRE(occurrences(log, "combat zh punctuation hook fallback reason=utf8_unavailable") == 1);
    SFH_REQUIRE(log.find("private-player-text") == std::string::npos);

    const auto conversions_before = string_calls;
    SFH_REQUIRE(captured(pointer_at<sfh::ObjcId>(original_result_value), combat_selector(),
                         source_string()) == source_string());
    SFH_REQUIRE(string_calls == conversions_before);
}
