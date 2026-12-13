#include "sfh/punctuation_hook.h"
#include "test_framework.h"

#include <Windows.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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
constexpr uintptr_t pronoun_selector_value = 23;
constexpr uintptr_t dictionary_selector_value = 24;
constexpr uintptr_t source_string_value = 30;
constexpr uintptr_t replacement_string_value = 31;
constexpr uintptr_t original_result_value = 32;
constexpr uintptr_t method_base_value = 100;
constexpr std::size_t pronoun_method_index = 4;
constexpr std::size_t dictionary_method_index = 5;

struct FakeCombatGenerator {
    sfh::ObjcId dictionary{};
    int player_is_female{};
};

FakeCombatGenerator generator;
std::array<sfh::Imp, 6> method_imps{};
std::array<const char*, 6> method_encodings{};
int original_calls{};
int original_pronoun_calls{};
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
bool pronoun_method_present{true};
bool player_ivar_present{true};
bool fail_pronoun_string{};
bool reenter_dictionary{};
const char* result_utf8{"Hero"};
const char* request_utf8{"he"};
const char* gender_utf8{};
std::string requested_utf8;
sfh::ObjcId inner_result{};

sfh::ObjcClass combat_class() { return pointer_at<sfh::ObjcClass>(combat_class_value); }
sfh::ObjcClass string_class() { return pointer_at<sfh::ObjcClass>(string_class_value); }
sfh::ObjcClass string_meta() { return pointer_at<sfh::ObjcClass>(string_meta_value); }
sfh::Selector combat_selector() { return pointer_at<sfh::Selector>(combat_selector_value); }
sfh::Selector utf8_selector() { return pointer_at<sfh::Selector>(utf8_selector_value); }
sfh::Selector string_selector() { return pointer_at<sfh::Selector>(string_selector_value); }
sfh::Selector pronoun_selector() { return pointer_at<sfh::Selector>(pronoun_selector_value); }
sfh::Selector dictionary_selector() { return pointer_at<sfh::Selector>(dictionary_selector_value); }
sfh::ObjcId source_string() { return pointer_at<sfh::ObjcId>(source_string_value); }
sfh::ObjcId replacement_string() { return pointer_at<sfh::ObjcId>(replacement_string_value); }
sfh::ObjcId original_pronoun_result() { return pointer_at<sfh::ObjcId>(original_result_value); }
sfh::ObjcId request_string() { return pointer_at<sfh::ObjcId>(33); }
sfh::ObjcId gender_string() { return pointer_at<sfh::ObjcId>(34); }
sfh::ObjcId gender_key() { return pointer_at<sfh::ObjcId>(35); }
sfh::ObjcId dictionary_object() { return pointer_at<sfh::ObjcId>(36); }
sfh::ObjcClass dictionary_class() { return pointer_at<sfh::ObjcClass>(13); }
sfh::ObjcIvar dictionary_ivar() { return pointer_at<sfh::ObjcIvar>(40); }
sfh::ObjcIvar player_ivar() { return pointer_at<sfh::ObjcIvar>(41); }
sfh::ObjcId generator_object() { return reinterpret_cast<sfh::ObjcId>(&generator); }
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

sfh::ObjcId original_pronoun(sfh::ObjcId, sfh::Selector, sfh::ObjcId) {
    ++original_pronoun_calls;
    return original_pronoun_result();
}

sfh::ObjcId invoke_pronoun(sfh::ObjcId value = request_string()) {
    return std::bit_cast<CombatFn>(method_imps[pronoun_method_index])(
        generator_object(), pronoun_selector(), value);
}

sfh::ObjcId object_for_key(sfh::ObjcId object, sfh::Selector, sfh::ObjcId key) {
    SFH_REQUIRE(object == dictionary_object());
    SFH_REQUIRE(key == gender_key());
    if (reenter_dictionary && !reentering) {
        reentering = true;
        inner_result = invoke_pronoun();
        reentering = false;
    }
    return gender_utf8 ? gender_string() : nullptr;
}

const char* utf8_string(sfh::ObjcId object, sfh::Selector) {
    ++utf8_calls;
    if (throw_utf8) throw std::runtime_error("UTF8String failed");
    if (object == request_string()) return request_utf8;
    if (object == gender_string()) return gender_utf8;
    if (!original_returned || fail_utf8 || object != source_string()) return nullptr;
    return result_utf8;
}

sfh::ObjcId string_with_utf8(sfh::ObjcId, sfh::Selector, const char* value) {
    ++string_calls;
    if (throw_string) throw std::runtime_error("stringWithUTF8String failed");
    if (fail_string || !value) return nullptr;
    if (std::string_view{value} == "gender") return gender_key();
    if (fail_pronoun_string) return nullptr;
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
    if (std::string_view{name} == "genderedPronoun:") return pronoun_selector();
    if (std::string_view{name} == "objectForKey:") return dictionary_selector();
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (object == reinterpret_cast<sfh::ObjcId>(string_class())) return string_meta();
    if (object == source_string() || object == replacement_string() ||
        object == request_string() || object == gender_string()) return string_class();
    if (object == dictionary_object()) return dictionary_class();
    return nullptr;
}

sfh::ObjcMethod fake_get_instance_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (cls == combat_class() && selector == combat_selector()) return method_at(1);
    if (cls == combat_class() && selector == pronoun_selector() && pronoun_method_present) {
        return method_at(pronoun_method_index);
    }
    if (cls == string_class() && selector == utf8_selector()) return method_at(2);
    if (cls == string_meta() && selector == string_selector()) return method_at(3);
    if (cls == dictionary_class() && selector == dictionary_selector()) {
        return method_at(dictionary_method_index);
    }
    return nullptr;
}

sfh::ObjcIvar fake_get_ivar(sfh::ObjcClass cls, const char* name) {
    if (cls != combat_class()) return nullptr;
    if (std::string_view{name} == "_enemyDictionary") return dictionary_ivar();
    if (std::string_view{name} == "_playerIsFemale" && player_ivar_present) return player_ivar();
    return nullptr;
}

std::ptrdiff_t fake_ivar_offset(sfh::ObjcIvar ivar) {
    if (ivar == dictionary_ivar()) return offsetof(FakeCombatGenerator, dictionary);
    if (ivar == player_ivar()) return offsetof(FakeCombatGenerator, player_is_female);
    return -1;
}

const char* fake_ivar_encoding(sfh::ObjcIvar ivar) {
    if (ivar == dictionary_ivar()) return "@";
    if (ivar == player_ivar()) return "i";
    return nullptr;
}

std::size_t fake_instance_size(sfh::ObjcClass cls) {
    return cls == combat_class() ? sizeof(FakeCombatGenerator) : 0;
}

sfh::ObjcId fake_object_get_ivar(sfh::ObjcId object, sfh::ObjcIvar ivar) {
    SFH_REQUIRE(object == generator_object());
    SFH_REQUIRE(ivar == dictionary_ivar());
    return generator.dictionary;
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
    if ((receiver == source_string() || receiver == request_string() || receiver == gender_string()) &&
        selector == utf8_selector()) return method_imps[2];
    if (receiver == reinterpret_cast<sfh::ObjcId>(string_class()) && selector == string_selector()) {
        return method_imps[3];
    }
    if (receiver == dictionary_object() && selector == dictionary_selector()) {
        return method_imps[dictionary_method_index];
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
    api.class_getInstanceVariable = &fake_get_ivar;
    api.ivar_getOffset = &fake_ivar_offset;
    api.ivar_getTypeEncoding = &fake_ivar_encoding;
    api.object_getIvar = &fake_object_get_ivar;
    api.class_getInstanceSize = &fake_instance_size;
    api.objc_msg_lookup = &fake_lookup;
    return api;
}

void reset_fake() {
    method_imps = {nullptr, as_imp(&original_combat), as_imp(&utf8_string),
                   as_imp(&string_with_utf8), as_imp(&original_pronoun), as_imp(&object_for_key)};
    method_encodings = {nullptr, "@12@0:4@8", "r*8@0:4", "@12@0:4r*8", "@12@0:4@8", "@12@0:4@8"};
    generator = {dictionary_object(), 0};
    original_calls = 0;
    original_pronoun_calls = 0;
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
    pronoun_method_present = true;
    player_ivar_present = true;
    fail_pronoun_string = false;
    reenter_dictionary = false;
    result_utf8 = "Hero";
    request_utf8 = "he";
    gender_utf8 = nullptr;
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

SFH_TEST(punctuation_transform_matches_through_inline_tags_and_fullwidth_spaces) {
    const sfh::CompiledPunctuationRules rules(sfh::compiled_punctuation_rules());
    for (const auto& [input, expected] : std::array{
             std::pair{"<i>刺客</i>..", "<i>刺客</i>。"},
             std::pair{"<i>他</i>,.", "<i>他</i>。"},
             std::pair{"<i>……，</i>。", "<i>……。</i>"},
             std::pair{"<i>……。</i>。", "<i>……。</i>"},
             std::pair{"<i>他，</i><b>”。</b>", "<i>他。</i><b>”</b>"},
             std::pair{"他，　\xc2\xa0。", "他。"},
             std::pair{"他——。她？”，他说；。", "他——她？”他说。"},
             std::pair{"他，、她、，他说：。", "他，她，他说。"},
         }) {
        std::string output;
        SFH_REQUIRE(rules.repair(input, output));
        SFH_REQUIRE(output == expected);
        std::string unchanged;
        SFH_REQUIRE(!rules.repair(output, unchanged));
    }
    std::string output;
    for (const auto input : {"他！？她？！", "他。<br>。", "他。<t>。", "他。<p>。",
                             "<i title='刺客..'>English</i>.."})
        SFH_REQUIRE(!rules.repair(input, output));
}

SFH_TEST(punctuation_transform_append_keeps_context_after_ascii_tail) {
    const sfh::CompiledPunctuationRules rules(sfh::compiled_punctuation_rules());
    sfh::InterwordAppendCursor cursor;
    std::string output;
    std::string backing = "刺客 DOP";
    auto boundary = backing.size();
    backing += "<i>.</i>";
    SFH_REQUIRE(!sfh::repair_chinese_interword_append_utf8(backing, boundary, cursor, output, rules));
    boundary = backing.size();
    backing += ".";
    SFH_REQUIRE(sfh::repair_chinese_interword_append_utf8(backing, boundary, cursor, output, rules));
    SFH_REQUIRE(output == "刺客 DOP<i>。</i>");
}

SFH_TEST(punctuation_hook_perf_100k) {
    reset_fake();
    result_utf8 = "你 拔出长剑，!怪物退后。 ，你 再次进攻？？";
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PunctuationHookState hook(api, true, true, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    transaction.commit();
    gate.enable();
    SFH_REQUIRE(invoke() == replacement_string());
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < 100000; ++i) (void)invoke();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::printf("PERF punctuation 100k: %.3f ms\n",
                std::chrono::duration<double, std::milli>(elapsed).count());
    retire(hook, transaction, gate);
}

SFH_TEST(punctuation_hook_feature_flag_off_and_target_validation_fail_closed) {
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState disabled(api, false, &locale);
    SFH_REQUIRE(!disabled.prepare(bridge, gate));
    sfh::PunctuationHookState static_english(api, true, false);
    SFH_REQUIRE(!static_english.prepare(bridge, gate));
    SFH_REQUIRE(invoke_pronoun() == original_pronoun_result());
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
    logger.set_min_level(sfh::LogSeverity::info);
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

SFH_TEST(punctuation_pronoun_hook_translates_all_requests_in_chinese_and_delegates_in_english) {
    if (!enter_isolated_punctuation_case(
            L"pronoun_matrix", L"punctuation_pronoun_hook_translates_all_requests")) return;
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState hooks(api, true, &locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == 2);
    transaction.commit();
    gate.enable();

    struct Case {
        const char* gender;
        int player_is_female;
        const char* subject;
        const char* possessive;
    };
    constexpr Case cases[]{
        {"male", 0, "他", "他的"},
        {"female", 0, "她", "她的"},
        {"plural", 0, "它们", "它们的"},
        {"neuter", 0, "它", "它的"},
        {nullptr, 0, "它", "它的"},
        {"neuterReflectPlayer", 0, "他", "他的"},
        {"neuterReflectPlayer", 1, "她", "她的"},
        {"neuterReflectPlayer", 0x100, "她", "她的"},
    };
    constexpr std::array requests{"he", "He", "his", "His"};
    for (const auto& item : cases) {
        gender_utf8 = item.gender;
        generator.player_is_female = item.player_is_female;
        for (std::size_t index = 0; index < requests.size(); ++index) {
            request_utf8 = requests[index];
            SFH_REQUIRE(invoke_pronoun() == replacement_string());
            SFH_REQUIRE(requested_utf8 == (index < 2 ? item.subject : item.possessive));
        }
    }
    SFH_REQUIRE(original_pronoun_calls == 0);

    locale.set_mode(sfh::LocaleMode::en);
    const auto reads_before = utf8_calls;
    const auto writes_before = string_calls;
    for (const auto request : requests) {
        request_utf8 = request;
        SFH_REQUIRE(invoke_pronoun() == original_pronoun_result());
    }
    SFH_REQUIRE(original_pronoun_calls == 4);
    SFH_REQUIRE(utf8_calls == reads_before);
    SFH_REQUIRE(string_calls == writes_before);
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_pronoun_hook_delegates_disabled_nil_unknown_failures_recursion_and_retirement) {
    if (!enter_isolated_punctuation_case(
            L"pronoun_fallbacks", L"punctuation_pronoun_hook_delegates_disabled")) return;
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    CombatFn captured{};
    {
        sfh::HookGate gate;
        sfh::PunctuationHookState hooks(api, true, true);
        SFH_REQUIRE(hooks.prepare(bridge, gate));
        sfh::HookTransaction transaction(api);
        SFH_REQUIRE(hooks.stage(transaction));
        transaction.commit();

        SFH_REQUIRE(invoke_pronoun() == original_pronoun_result());
        SFH_REQUIRE(utf8_calls == 0);
        gate.enable();
        SFH_REQUIRE(invoke_pronoun(nullptr) == original_pronoun_result());
        SFH_REQUIRE(utf8_calls == 0);
        request_utf8 = "him";
        SFH_REQUIRE(invoke_pronoun() == original_pronoun_result());
        SFH_REQUIRE(string_calls == 0);

        request_utf8 = "He";
        gender_utf8 = "female";
        fail_pronoun_string = true;
        SFH_REQUIRE(invoke_pronoun() == original_pronoun_result());
        fail_pronoun_string = false;
        fail_string = true;
        SFH_REQUIRE(invoke_pronoun() == original_pronoun_result());
        fail_string = false;

        reenter_dictionary = true;
        const auto original_before = original_pronoun_calls;
        SFH_REQUIRE(invoke_pronoun() == replacement_string());
        SFH_REQUIRE(requested_utf8 == "她");
        SFH_REQUIRE(inner_result == original_pronoun_result());
        SFH_REQUIRE(original_pronoun_calls == original_before + 1);
        SFH_REQUIRE(original_calls == 0);

        captured = std::bit_cast<CombatFn>(method_imps[pronoun_method_index]);
        retire(hooks, transaction, gate);
        SFH_REQUIRE(method_imps[pronoun_method_index] == as_imp(&original_pronoun));
    }
    const auto reads_before = utf8_calls;
    SFH_REQUIRE(captured(generator_object(), pronoun_selector(), request_string()) == original_pronoun_result());
    SFH_REQUIRE(utf8_calls == reads_before);
}

SFH_TEST(punctuation_pronoun_hook_uses_neuter_when_player_ivar_is_missing) {
    if (!enter_isolated_punctuation_case(
            L"pronoun_no_player", L"punctuation_pronoun_hook_uses_neuter")) return;
    reset_fake();
    player_ivar_present = false;
    generator.player_is_female = 1;
    gender_utf8 = "neuterReflectPlayer";
    request_utf8 = "His";
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PunctuationHookState hooks(api, true, true);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();
    SFH_REQUIRE(invoke_pronoun() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "它的");
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_pronoun_hook_warns_once_when_method_is_missing_and_keeps_punctuation) {
    if (!enter_isolated_punctuation_case(
            L"pronoun_no_method", L"punctuation_pronoun_hook_warns_once")) return;
    reset_fake();
    pronoun_method_present = false;
    TempDirectory temporary;
    const auto log_path = temporary.path() / L"pronoun.log";
    sfh::Logger logger;
    SFH_REQUIRE(logger.open(log_path.c_str()));
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PunctuationHookState hooks(api, true, true, &logger);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == 1);
    transaction.commit();
    gate.enable();
    SFH_REQUIRE(method_imps[pronoun_method_index] == as_imp(&original_pronoun));
    result_utf8 = "英雄，。";
    SFH_REQUIRE(invoke() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "英雄。");
    retire(hooks, transaction, gate);
    logger.close();

    std::ifstream input(log_path, std::ios::binary);
    const std::string log{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    SFH_REQUIRE(occurrences(log, "combat zh pronoun hook unavailable reason=target_validation") == 1);
}
