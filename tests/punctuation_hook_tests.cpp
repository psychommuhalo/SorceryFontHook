#include "sfh/punctuation_hook.h"
#include "sfh/ui_text_hook.h"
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
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace sfh {
extern std::array<std::uint32_t, 1249> test_report_random;
}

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
using AppendFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);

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
constexpr std::size_t append_method_index = 6;
constexpr std::size_t current_string_method_index = 7;
constexpr std::size_t set_string_method_index = 8;

struct FakeCombatGenerator {
    sfh::ObjcId dictionary{};
    int player_is_female{};
};

FakeCombatGenerator generator;
std::array<sfh::Imp, 9> method_imps{};
std::array<const char*, 9> method_encodings{};
int original_calls{};
int original_pronoun_calls{};
int utf8_calls{};
int string_calls{};
int setter_calls{};
bool target_class_present{true};
bool target_selector_present{true};
bool story_class_present{};
bool original_returned{};
bool fail_utf8{};
bool throw_utf8{};
bool fail_string{};
bool throw_string{};
bool reenter_original{};
bool reentering{};
std::size_t fail_set_index{};
bool pronoun_method_present{true};
bool player_ivar_present{true};
bool fail_pronoun_string{};
bool reenter_dictionary{};
const char* result_utf8{"Hero"};
const char* request_utf8{"he"};
const char* gender_utf8{};
const char* battle_word{};
const char* battle_translation{};
const char* fragment_utf8{};
std::string requested_utf8;
std::string story_text;
sfh::ObjcId inner_result{};

sfh::ObjcClass combat_class() { return pointer_at<sfh::ObjcClass>(combat_class_value); }
sfh::ObjcClass string_class() { return pointer_at<sfh::ObjcClass>(string_class_value); }
sfh::ObjcClass string_meta() { return pointer_at<sfh::ObjcClass>(string_meta_value); }
sfh::Selector combat_selector() { return pointer_at<sfh::Selector>(combat_selector_value); }
sfh::Selector utf8_selector() { return pointer_at<sfh::Selector>(utf8_selector_value); }
sfh::Selector string_selector() { return pointer_at<sfh::Selector>(string_selector_value); }
sfh::Selector pronoun_selector() { return pointer_at<sfh::Selector>(pronoun_selector_value); }
sfh::Selector dictionary_selector() { return pointer_at<sfh::Selector>(dictionary_selector_value); }
sfh::Selector append_selector() { return pointer_at<sfh::Selector>(25); }
sfh::Selector current_string_selector() { return pointer_at<sfh::Selector>(26); }
sfh::Selector set_string_selector() { return pointer_at<sfh::Selector>(27); }
sfh::ObjcId source_string() { return pointer_at<sfh::ObjcId>(source_string_value); }
sfh::ObjcId replacement_string() { return pointer_at<sfh::ObjcId>(replacement_string_value); }
sfh::ObjcId original_pronoun_result() { return pointer_at<sfh::ObjcId>(original_result_value); }
sfh::ObjcId request_string() { return pointer_at<sfh::ObjcId>(33); }
sfh::ObjcId gender_string() { return pointer_at<sfh::ObjcId>(34); }
sfh::ObjcId gender_key() { return pointer_at<sfh::ObjcId>(35); }
sfh::ObjcId dictionary_object() { return pointer_at<sfh::ObjcId>(36); }
sfh::ObjcId battle_pronouns() { return pointer_at<sfh::ObjcId>(42); }
sfh::ObjcId battle_pronoun_key() { return pointer_at<sfh::ObjcId>(43); }
sfh::ObjcId battle_word_key() { return pointer_at<sfh::ObjcId>(44); }
sfh::ObjcId battle_result() { return pointer_at<sfh::ObjcId>(45); }
sfh::ObjcClass dictionary_class() { return pointer_at<sfh::ObjcClass>(13); }
sfh::ObjcClass story_class() { return pointer_at<sfh::ObjcClass>(14); }
sfh::ObjcId story_chunk() { return pointer_at<sfh::ObjcId>(37); }
sfh::ObjcId story_backing() { return pointer_at<sfh::ObjcId>(38); }
sfh::ObjcId story_fragment() { return pointer_at<sfh::ObjcId>(39); }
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
    if (object == battle_pronouns()) {
        return key == battle_word_key() ? battle_result() : nullptr;
    }
    SFH_REQUIRE(object == dictionary_object());
    if (key == battle_pronoun_key()) return battle_word ? battle_pronouns() : nullptr;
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
    if (object == battle_result()) return battle_translation;
    if (object == story_backing()) return story_text.c_str();
    if (object == story_fragment()) return fragment_utf8;
    if (!original_returned || fail_utf8 || object != source_string()) return nullptr;
    return result_utf8;
}

sfh::ObjcId string_with_utf8(sfh::ObjcId, sfh::Selector, const char* value) {
    ++string_calls;
    if (throw_string) throw std::runtime_error("stringWithUTF8String failed");
    if (fail_string || !value) return nullptr;
    if (std::string_view{value} == "gender") return gender_key();
    if (std::string_view{value} == "pronouns") return battle_pronoun_key();
    const std::string_view key{value};
    if (key == "he" || key == "his" || key == "he's" || key == "him" || key == "himself") {
        return battle_word && key == battle_word ? battle_word_key() : request_string();
    }
    if (fail_pronoun_string) return nullptr;
    requested_utf8 = value;
    return replacement_string();
}

void original_append(sfh::ObjcId chunk, sfh::Selector, sfh::ObjcId fragment) {
    SFH_REQUIRE(chunk == story_chunk() && fragment == story_fragment());
    story_text += fragment_utf8;
}

sfh::ObjcId current_story_string(sfh::ObjcId chunk, sfh::Selector) {
    SFH_REQUIRE(chunk == story_chunk());
    return story_backing();
}

void set_story_string(sfh::ObjcId backing, sfh::Selector, sfh::ObjcId value) {
    SFH_REQUIRE(backing == story_backing() && value == replacement_string());
    story_text = requested_utf8;
}

void append_story(const char* fragment) {
    fragment_utf8 = fragment;
    std::bit_cast<AppendFn>(method_imps[append_method_index])(
        story_chunk(), append_selector(), story_fragment());
}

sfh::ObjcClass fake_get_class(const char* name) {
    if (std::string_view{name} == "CombatTextGenerator" && target_class_present) return combat_class();
    if (std::string_view{name} == "NSString") return string_class();
    if (std::string_view{name} == "INKStoryChunk" && story_class_present) return story_class();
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
    if (std::string_view{name} == "appendString:") return append_selector();
    if (std::string_view{name} == "currentEvaluatedString") return current_string_selector();
    if (std::string_view{name} == "setString:") return set_string_selector();
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (object == reinterpret_cast<sfh::ObjcId>(string_class())) return string_meta();
    if (object == source_string() || object == replacement_string() || object == request_string() ||
        object == gender_string() || object == battle_result() || object == story_backing() ||
        object == story_fragment()) return string_class();
    if (object == dictionary_object() || object == battle_pronouns()) return dictionary_class();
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
    if (cls == story_class() && selector == append_selector()) return method_at(append_method_index);
    if (cls == story_class() && selector == current_string_selector()) return method_at(current_string_method_index);
    if (cls == string_class() && selector == set_string_selector()) return method_at(set_string_method_index);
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
    if (index == fail_set_index && replacement != method_imps[index]) return nullptr;
    const auto displaced = method_imps[index];
    method_imps[index] = replacement;
    return displaced;
}

sfh::Imp fake_lookup(sfh::ObjcId receiver, sfh::Selector selector) {
    if ((receiver == source_string() || receiver == request_string() || receiver == gender_string() ||
         receiver == story_backing() || receiver == story_fragment()) && selector == utf8_selector())
        return method_imps[2];
    if (receiver == story_backing() && selector == set_string_selector()) return method_imps[set_string_method_index];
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
    api.class_getSuperclass = [](sfh::ObjcClass) -> sfh::ObjcClass { return nullptr; };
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
                   as_imp(&string_with_utf8), as_imp(&original_pronoun), as_imp(&object_for_key),
                   as_imp(&original_append), as_imp(&current_story_string), as_imp(&set_story_string)};
    method_encodings = {nullptr, "@12@0:4@8", "r*8@0:4", "@12@0:4r*8", "@12@0:4@8", "@12@0:4@8",
                        "v12@0:4@8", "@8@0:4", "v12@0:4@8"};
    generator = {dictionary_object(), 0};
    original_calls = 0;
    original_pronoun_calls = 0;
    utf8_calls = 0;
    string_calls = 0;
    setter_calls = 0;
    target_class_present = true;
    target_selector_present = true;
    story_class_present = false;
    original_returned = false;
    fail_utf8 = false;
    throw_utf8 = false;
    fail_string = false;
    throw_string = false;
    reenter_original = false;
    reentering = false;
    fail_set_index = 0;
    pronoun_method_present = true;
    player_ivar_present = true;
    fail_pronoun_string = false;
    reenter_dictionary = false;
    result_utf8 = "Hero";
    request_utf8 = "he";
    gender_utf8 = nullptr;
    battle_word = nullptr;
    battle_translation = nullptr;
    fragment_utf8 = nullptr;
    requested_utf8.clear();
    story_text.clear();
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

SFH_TEST(punctuation_transform_removes_single_spaces_across_inline_styles_only) {
    const sfh::CompiledPunctuationRules rules(sfh::compiled_punctuation_rules());
    std::string output;
    for (const auto& [input, expected] : std::array{
             std::pair{"正如<i>你 </i>在改变，且<i>常常 </i>拒绝", "正如<i>你</i>在改变，且<i>常常</i>拒绝"},
             std::pair{"你 <i>在</i> 家，<i>你</i> 在这里", "你<i>在</i>家，<i>你</i>在这里"},
             std::pair{"<i>已非昔日之身 </i>。", "<i>已非昔日之身</i>。"},
             std::pair{"至关重要。 它能", "至关重要。它能"},
             std::pair{"“肮脏的高个子 ！”", "“肮脏的高个子！”"},
             std::pair{"<b>你</b> <i title='甲 乙 > 丙'>在</i>。", "<b>你</b><i title='甲 乙 > 丙'>在</i>。"},
         }) {
        SFH_REQUIRE(rules.repair(input, output));
        SFH_REQUIRE(output == expected);
        std::string unchanged;
        SFH_REQUIRE(!rules.repair(output, unchanged));
    }
    for (const auto text : {"<i>末  日  降  临</i>", "背  对  着  小  屋", "把   我   的   眼   睛",
                            "你 <i> 在</i>", "你 <br>在", "Hello world", "使用 Pray 按钮", "使用 <i>Pray</i> 按钮"})
        SFH_REQUIRE(!rules.repair(text, output));
}

SFH_TEST(punctuation_spacing_only_and_compiled_append_preserve_art_spacing_across_fragments) {
    const auto rules = sfh::compiled_punctuation_rules();
    const sfh::CompiledPunctuationRules compiled(rules);
    const auto check = [](const auto& settings) {
        sfh::InterwordAppendCursor cursor;
        std::string text, output;
        for (const auto part : {"末 ", " 日<i>  ", "降 </i>", " 临", "。<i title='甲 乙'>", "你 </i>", "在这里"}) {
            const auto boundary = text.size();
            text += part;
            if (sfh::repair_chinese_interword_append_utf8(text, boundary, cursor, output, settings))
                text = output;
        }
        SFH_REQUIRE(text == "末  日<i>  降 </i> 临。<i title='甲 乙'>你</i>在这里");
    };
    check(rules);
    check(compiled);
    std::string output;
    SFH_REQUIRE(sfh::repair_chinese_boundaries_utf8("末  日  降  临。 它能<i>改变 </i>你！！", output, rules, false));
    SFH_REQUIRE(output == "末  日  降  临。它能<i>改变</i>你！！");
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

SFH_TEST(punctuation_hook_static_english_and_missing_targets_leave_originals) {
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    story_class_present = true;
    sfh::PunctuationHookState static_english(api, true, false);
    SFH_REQUIRE(!static_english.prepare(bridge, gate));
    SFH_REQUIRE(invoke_pronoun() == original_pronoun_result());
    SFH_REQUIRE(setter_calls == 0);

    for (const auto failure : {0u, 1u, 2u, 3u}) {
        reset_fake();
        pronoun_method_present = false;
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

SFH_TEST(punctuation_hook_language_hooks_work_with_combat_cleanup_off) {
    if (!enter_isolated_punctuation_case(
            L"combat_cleanup_off", L"punctuation_hook_language_hooks_work_with_combat_cleanup_off")) return;
    reset_fake();
    story_class_present = true;
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState hooks(api, false, &locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == 2);
    transaction.commit();
    gate.enable();

    result_utf8 = "英雄，。";
    SFH_REQUIRE(method_imps[1] == as_imp(&original_combat));
    SFH_REQUIRE(invoke() == source_string());
    gender_utf8 = "male";
    SFH_REQUIRE(invoke_pronoun() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "他");
    append_story("刺客 DOP<i>.</i>");
    append_story(".");
    SFH_REQUIRE(story_text == "刺客 DOP<i>。</i>");
    append_story("正如<i>你 </i>");
    append_story("在改变。 ");
    append_story("它能");
    SFH_REQUIRE(story_text == "刺客 DOP<i>。</i>正如<i>你</i>在改变。它能");

    locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(invoke_pronoun() == original_pronoun_result());
    story_text.clear();
    append_story("刺客 DOP<i>.</i>");
    append_story(".");
    SFH_REQUIRE(story_text == "刺客 DOP<i>.</i>.");
    retire(hooks, transaction, gate);
    SFH_REQUIRE(method_imps[pronoun_method_index] == as_imp(&original_pronoun));
    SFH_REQUIRE(method_imps[append_method_index] == as_imp(&original_append));
}

SFH_TEST(punctuation_hook_append_stages_without_combat_class) {
    if (!enter_isolated_punctuation_case(
            L"append_only", L"punctuation_hook_append_stages_without_combat_class")) return;
    reset_fake();
    target_class_present = false;
    story_class_present = true;
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PunctuationHookState hooks(api, false, true);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == 1);
    gate.enable();
    append_story("刺客 DOP<i>.</i>");
    append_story(".");
    SFH_REQUIRE(story_text == "刺客 DOP<i>。</i>");
    retire(hooks, transaction, gate);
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
    pronoun_method_present = false;
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState first(api, true, &locale);
    SFH_REQUIRE(first.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    fail_set_index = 1;
    SFH_REQUIRE(!first.stage(transaction));
    fail_set_index = 0;
    retire(first, transaction, gate);

    pronoun_method_present = true;
    story_class_present = true;
    sfh::PunctuationHookState retry(api, true, &locale);
    SFH_REQUIRE(retry.prepare(bridge, gate));
    sfh::HookTransaction retry_transaction(api);
    fail_set_index = 1;
    SFH_REQUIRE(retry.stage(retry_transaction));
    SFH_REQUIRE(retry_transaction.checkpoint() == 2);
    SFH_REQUIRE(method_imps[1] == as_imp(&original_combat));
    SFH_REQUIRE(method_imps[append_method_index] != as_imp(&original_append));
    SFH_REQUIRE(method_imps[pronoun_method_index] != as_imp(&original_pronoun));
    fail_set_index = 0;
    retire(retry, retry_transaction, gate);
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
    target_selector_present = false;
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PunctuationHookState hooks(api, true, &locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == 1);
    transaction.commit();
    gate.enable();

    struct Case {
        const char* gender;
        int player_is_female;
        const char* pronoun;
    };
    constexpr Case cases[]{
        {"male", 0, "他"},
        {"female", 0, "她"},
        {"plural", 0, "它们"},
        {"neuter", 0, "它"},
        {nullptr, 0, "它"},
        {"neuterReflectPlayer", 0, "他"},
        {"neuterReflectPlayer", 1, "她"},
        {"neuterReflectPlayer", 0x100, "她"},
    };
    constexpr std::array requests{"he", "He", "his", "His", "he's", "He's", "him", "Him", "himself", "Himself"};
    for (const auto& item : cases) {
        gender_utf8 = item.gender;
        generator.player_is_female = item.player_is_female;
        for (const auto* request : requests) {
            request_utf8 = request;
            SFH_REQUIRE(invoke_pronoun() == replacement_string());
            SFH_REQUIRE(requested_utf8 == item.pronoun);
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
    SFH_REQUIRE(original_pronoun_calls == static_cast<int>(requests.size()));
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
        request_utf8 = "unknown";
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
    SFH_REQUIRE(requested_utf8 == "它");
    retire(hooks, transaction, gate);
}

SFH_TEST(punctuation_pronoun_hook_prefers_battle_dictionary_and_owns_tsv_text) {
    if (!enter_isolated_punctuation_case(L"pronoun_dictionary", L"punctuation_pronoun_hook_prefers_battle")) return;
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    std::string tsv = "gender\tword\ttranslation\r\n"
                      "male\this\t这位剑客的\r\n"
                      "female\their\t忽略\n"
                      "male\thimself\t自己";
    sfh::PunctuationRules rules;
    rules.combat_pronouns_tsv = tsv;
    sfh::PunctuationHookState hooks(api, false, true, nullptr, rules);
    tsv.assign(tsv.size(), 'x');
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    gender_utf8 = "male";
    battle_word = "his";
    battle_translation = "鳄鱼的";
    request_utf8 = "His";
    SFH_REQUIRE(invoke_pronoun() == battle_result());
    battle_translation = "守卫的";
    SFH_REQUIRE(invoke_pronoun() == battle_result());
    battle_translation = "";
    SFH_REQUIRE(invoke_pronoun() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "这位剑客的");
    request_utf8 = "Himself";
    SFH_REQUIRE(invoke_pronoun() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "自己");
    request_utf8 = "him";
    SFH_REQUIRE(invoke_pronoun() == replacement_string());
    SFH_REQUIRE(requested_utf8 == "他");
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

namespace {

using GeneratorInitFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId);
using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);

struct CombatReloadFixture {
    enum Class { root = 1, combat, generator, string, dictionary, array, string_meta, dictionary_meta, array_meta,
                 content, combat_state, generator_meta, state_meta, label };
    enum Method { dealloc = 1, init, init_generator, load, make_array, rebuild, lookup, make_string,
                  utf8, pronoun, retain, release, boolean, alloc, snapshot, report, get_random, path, count,
                  at_index, set_text, combat_dealloc, generator_dealloc, init_state, content_array };
    struct Outcome { int winner, attack, defence; };
    using Report = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, Outcome, sfh::ObjcId);
    using Getter = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector);
    struct Object {
        Class cls;
        int owners{};
        std::string_view text{};
    };
    struct Generator {
        Object object{generator, 1};
        sfh::ObjcId dictionary{};
        sfh::ObjcId modifiers{};
        sfh::ObjcId player{};
        sfh::ObjcId monster{};
        int female{};
    } generator_data, shadow;
    struct Battle {
        Object object{combat, 1};
        sfh::ObjcId ref{};
        sfh::ObjcId generator{};
        sfh::ObjcId name{};
        int proper{};
    } battle;

    static inline CombatReloadFixture* active{};
    sfh::LocaleState locale{{.initial_mode = sfh::LocaleMode::en}};
    Object english{dictionary}, chinese{dictionary}, pronouns{dictionary}, modifier_set{dictionary};
    Object player_mods{dictionary}, monster_mods{dictionary};
    std::array<Object, 4> arrays{{{array}, {array}, {array}, {array}}};
    std::map<std::string, Object, std::less<>> strings;
    std::array<sfh::Imp, content_array + 1> imps{};
    Object state{combat_state, 1}, copy{combat_state}, data{dictionary};
    Object choices{content}, first{content, 0, "line.0.12"}, second{content, 0, "line.1.0"};
    bool reports{}, has_gender{true}, fail_snapshot{}, throw_shadow{}, extra_choice{};
    Method bad_encoding{};
    unsigned choice_count{3};
    std::uint32_t branch{};
    int cycles{4}, copied_cycles{}, primary_calls{}, shadow_calls{}, draws{}, shadow_inits{}, shadow_releases{};
    std::vector<int> replayed;
    int loads{};
    int rebuilt{};
    int arrays_created{};
    int destroyed{};
    bool fail_load{};

    static sfh::ObjcId id(Object& value) { return reinterpret_cast<sfh::ObjcId>(&value); }
    static Object& object(sfh::ObjcId value) { return *reinterpret_cast<Object*>(value); }
    static sfh::Selector sel(Method value) { return pointer_at<sfh::Selector>(value); }
    static sfh::ObjcClass cls(Class value) { return pointer_at<sfh::ObjcClass>(value); }
    sfh::ObjcId text(std::string_view value) {
        const auto [entry, added] = strings.try_emplace(std::string{value}, Object{string});
        if (added) entry->second.text = entry->first;
        return id(entry->second);
    }
    static void replace(sfh::ObjcId& field, sfh::ObjcId value) {
        if (value) ++object(value).owners;
        if (field) --object(field).owners;
        field = value;
    }

    CombatReloadFixture() {
        active = this;
        shadow.object.owners = 0;
        imps[dealloc] = as_imp(+[](sfh::ObjcId self, sfh::Selector) {
            ++active->destroyed;
            if (self == id(active->battle.object)) {
                replace(active->battle.name, nullptr);
                replace(active->battle.ref, nullptr);
                const auto generator = active->battle.generator;
                active->battle.generator = nullptr;
                if (generator) active->destroy(generator);
            } else if (object(self).cls == generator) {
                auto& value = self == id(active->generator_data.object) ? active->generator_data : active->shadow;
                if (&value == &active->shadow) ++active->shadow_releases;
                replace(value.dictionary, nullptr);
                replace(value.modifiers, nullptr);
                replace(value.player, nullptr);
                replace(value.monster, nullptr);
            }
        });
        imps[init] = as_imp(+[](sfh::ObjcId self, sfh::Selector, sfh::ObjcId) {
            auto& fixture = *active;
            const auto dictionary = id(fixture.english);
            fixture.battle.generator = std::bit_cast<GeneratorInitFn>(fixture.imps[init_generator])(
                id(fixture.generator_data.object), sel(init_generator), dictionary, id(fixture.modifier_set));
            replace(fixture.battle.ref, fixture.text("goblin"));
            replace(fixture.battle.name, fixture.text("Goblin"));
            return self;
        });
        imps[init_generator] = as_imp(+[](sfh::ObjcId self, sfh::Selector, sfh::ObjcId dictionary, sfh::ObjcId mods) {
            auto& fixture = *active;
            SFH_REQUIRE(mods == id(fixture.modifier_set));
            if (self == id(fixture.shadow.object)) {
                ++fixture.shadow_inits;
                replace(fixture.shadow.dictionary, dictionary);
                return self;
            }
            replace(fixture.generator_data.dictionary, dictionary);
            replace(fixture.generator_data.modifiers, id(fixture.arrays[0]));
            replace(fixture.generator_data.player, fixture.text("Previous player line"));
            replace(fixture.generator_data.monster, fixture.text("Previous monster line"));
            return self;
        });
        imps[load] = as_imp(+[](sfh::ObjcId, sfh::Selector, sfh::ObjcId path, sfh::ObjcId type) -> sfh::ObjcId {
            SFH_REQUIRE(object(path).text == "FightScenes/goblin.json" && !type);
            ++active->loads;
            if (active->fail_load) return nullptr;
            return active->locale.mode() == sfh::LocaleMode::zh ? id(active->chinese) : id(active->english);
        });
        imps[make_array] = as_imp(+[](sfh::ObjcId, sfh::Selector) {
            return id(active->arrays.at(++active->arrays_created));
        });
        imps[rebuild] = as_imp(+[](sfh::ObjcId self, sfh::Selector, sfh::ObjcId set) {
            SFH_REQUIRE(self == id(active->generator_data.object));
            SFH_REQUIRE(set == id(active->player_mods) || set == id(active->monster_mods));
            SFH_REQUIRE(active->generator_data.modifiers == id(active->arrays[active->arrays_created]));
            ++active->rebuilt;
        });
        imps[lookup] = as_imp(+[](sfh::ObjcId dictionary, sfh::Selector, sfh::ObjcId key) -> sfh::ObjcId {
            const auto name = object(key).text;
            if (dictionary == id(active->modifier_set)) {
                if (name == "player") return id(active->player_mods);
                if (name == "monster") return id(active->monster_mods);
            } else if (dictionary == id(active->pronouns)) {
                if (name == "he") return active->text("这只地精");
            } else if (dictionary == id(active->english) || dictionary == id(active->chinese)) {
                const auto chinese = dictionary == id(active->chinese);
                if (name == "name") return active->text(chinese ? "地精" : "Goblin");
                if (name == "line") return active->text(chinese ? "地精挥剑。" : "The goblin swings.");
                if (chinese && name == "proper") return active->text("true");
                if (chinese && name == "pronouns") return id(active->pronouns);
            }
            return nullptr;
        });
        imps[make_string] = as_imp(+[](sfh::ObjcId, sfh::Selector, const char* value) { return active->text(value); });
        imps[utf8] = as_imp(+[](sfh::ObjcId value, sfh::Selector) { return object(value).text.data(); });
        imps[pronoun] = as_imp(+[](sfh::ObjcId self, sfh::Selector, sfh::ObjcId) {
            SFH_REQUIRE(self == id(active->generator_data.object));
            SFH_REQUIRE(active->generator_data.dictionary == id(active->english));
            return active->text("it");
        });
        imps[retain] = as_imp(+[](sfh::ObjcId value, sfh::Selector) { ++object(value).owners; return value; });
        imps[release] = as_imp(+[](sfh::ObjcId value, sfh::Selector) {
            if (--object(value).owners == 0 && value == id(active->shadow.object)) active->destroy(value);
        });
        imps[boolean] = as_imp(+[](sfh::ObjcId value, sfh::Selector) -> int { return object(value).text == "true"; });
        imps[alloc] = as_imp(+[](sfh::ObjcId receiver, sfh::Selector) {
            auto& value = receiver == pointer_at<sfh::ObjcId>(generator) ? active->shadow.object : active->copy;
            SFH_REQUIRE(value.owners == 0);
            ++value.owners;
            return id(value);
        });
        imps[snapshot] = as_imp(+[](sfh::ObjcId self, sfh::Selector) -> sfh::ObjcId {
            SFH_REQUIRE(self == id(active->state));
            if (active->fail_snapshot) throw std::runtime_error("snapshot");
            return id(active->data);
        });
        imps[init_state] = as_imp(+[](sfh::ObjcId self, sfh::Selector, sfh::ObjcId source) {
            SFH_REQUIRE(self == id(active->copy) && source == id(active->data));
            // The dictionary still aliases the live cycle counters until initWithDictionary:.
            active->copied_cycles = active->cycles;
            return self;
        });
        imps[get_random] = as_imp(+[](sfh::ObjcId self, sfh::Selector) {
            SFH_REQUIRE(self == id(active->choices));
            return id(active->draws++ % 2 == 0 ? active->first : active->second);
        });
        imps[path] = as_imp(+[](sfh::ObjcId self, sfh::Selector) { return active->text(object(self).text); });
        imps[content_array] = as_imp(+[](sfh::ObjcId, sfh::Selector) { return id(active->arrays[0]); });
        imps[count] = as_imp(+[](sfh::ObjcId self, sfh::Selector) {
            SFH_REQUIRE(self == id(active->arrays[0]));
            return active->choice_count;
        });
        imps[at_index] = as_imp(+[](sfh::ObjcId self, sfh::Selector, int index) {
            SFH_REQUIRE(self == id(active->choices));
            active->replayed.push_back(index);
            return id(index == 0 ? active->second : active->first);
        });
        imps[set_text] = as_imp(+[](sfh::ObjcId, sfh::Selector, sfh::ObjcId) {});
        imps[report] = as_imp(+[](sfh::ObjcId self, sfh::Selector command, Outcome outcome, sfh::ObjcId input) {
            SFH_REQUIRE(command == sel(report));
            SFH_REQUIRE(outcome.winner == -1 && outcome.attack == 17 && outcome.defence == 3);
            auto& fixture = *active;
            const bool replay = self == id(fixture.shadow.object);
            auto& random = sfh::test_report_random;
            const auto draw_branch = ++random.front();
            random.back() += replay ? 2u : 1u;
            if (replay) SFH_REQUIRE(fixture.branch == draw_branch);
            else fixture.branch = draw_branch;
            const auto& current = replay ? fixture.shadow : fixture.generator_data;
            const bool chinese = fixture.locale.mode() == sfh::LocaleMode::zh;
            SFH_REQUIRE(current.dictionary == id(chinese ? fixture.chinese : fixture.english));
            if (replay) {
                ++fixture.shadow_calls;
                SFH_REQUIRE(input == id(fixture.copy) && fixture.copy.owners == 1);
                SFH_REQUIRE(fixture.copied_cycles == fixture.cycles - 1);
                SFH_REQUIRE(current.female == (fixture.has_gender ? fixture.generator_data.female : 0));
                if (fixture.throw_shadow) throw std::runtime_error("shadow report");
            } else {
                SFH_REQUIRE(self == id(fixture.generator_data.object) && input == id(fixture.state));
                ++fixture.primary_calls;
            }
            const int cycle = replay ? fixture.copied_cycles++ : fixture.cycles++;
            const auto draw = std::bit_cast<Getter>(fixture.imps[get_random]);
            const auto one = draw(id(fixture.choices), sel(get_random));
            const auto two = draw(id(fixture.choices), sel(get_random));
            if (replay && fixture.extra_choice) draw(id(fixture.choices), sel(get_random));
            if (!replay || fixture.choice_count) {
                SFH_REQUIRE(one == id(fixture.first) && two == id(fixture.second));
            }
            return fixture.text((chinese ? "战报" : "Report ") + std::to_string(cycle));
        });
    }

    static sfh::ObjcClass object_class(sfh::ObjcId value) {
        if (value == pointer_at<sfh::ObjcId>(generator)) return cls(generator_meta);
        if (value == pointer_at<sfh::ObjcId>(combat_state)) return cls(state_meta);
        if (value == pointer_at<sfh::ObjcId>(string)) return cls(string_meta);
        if (value == pointer_at<sfh::ObjcId>(dictionary)) return cls(dictionary_meta);
        if (value == pointer_at<sfh::ObjcId>(array)) return cls(array_meta);
        return cls(object(value).cls);
    }

    static sfh::ObjcMethod instance_method(sfh::ObjcClass type, sfh::Selector selector) {
        const auto method = reinterpret_cast<std::uintptr_t>(selector);
        switch (method) {
        case dealloc:
            if (type == cls(combat) && active->imps[combat_dealloc])
                return method_at(combat_dealloc);
            if (type == cls(generator) && active->imps[generator_dealloc])
                return method_at(generator_dealloc);
            return method_at(dealloc);
        case retain: case release: return method_at(method);
        case init: return type == cls(combat_state) ? method_at(init_state) :
                          type == cls(combat) ? method_at(method) : nullptr;
        case alloc: return type == cls(generator_meta) || type == cls(state_meta) ? method_at(method) : nullptr;
        case snapshot: return type == cls(combat_state) ? method_at(method) : nullptr;
        case get_random: case path: case at_index: return type == cls(content) ? method_at(method) : nullptr;
        case count: return type == cls(array) ? method_at(method) : nullptr;
        case set_text: return type == cls(label) ? method_at(method) : nullptr;
        case init_generator: case rebuild: case pronoun: case report:
            return type == cls(generator) ? method_at(method) : nullptr;
        case load: return type == cls(dictionary_meta) ? method_at(method) : nullptr;
        case make_array: return type == cls(content) ? method_at(content_array) :
                                type == cls(array_meta) ? method_at(method) : nullptr;
        case lookup: return type == cls(dictionary) ? method_at(method) : nullptr;
        case make_string: return type == cls(string_meta) ? method_at(method) : nullptr;
        case utf8: case boolean: return type == cls(string) ? method_at(method) : nullptr;
        default: return nullptr;
        }
    }

    sfh::RuntimeApi api() {
        sfh::RuntimeApi api{};
        api.objc_getClass = +[](const char* name) -> sfh::ObjcClass {
            const std::string_view value{name};
            if (value == "Combat") return cls(combat);
            if (value == "CombatTextGenerator") return cls(generator);
            if (value == "TextGenContent" && active->reports) return cls(content);
            if (value == "CombatState") return cls(combat_state);
            if (value == "AP_Label") return cls(label);
            if (value == "NSString") return cls(string);
            if (value == "NSDictionary") return cls(dictionary);
            if (value == "NSMutableArray") return cls(array);
            return nullptr;
        };
        api.sel_registerName = +[](const char* name) -> sfh::Selector {
            constexpr std::array<std::string_view, set_text + 1> names{
                "", "dealloc", "initWithDictionary:", "initWithEnemyDictionary:modifierSet:",
                "dictionaryWithResource:ofType:", "array", "getAttackDefendModsFromDictionary:",
                "objectForKey:", "stringWithUTF8String:", "UTF8String", "genderedPronoun:",
                "retain", "release", "boolValue", "alloc", "dictionaryOfData", "reportTextFromOutcome:state:",
                "getRandom", "path", "count", "contentAtIndex:", "setText:"};
            for (std::size_t i = 1; i < names.size(); ++i)
                if (names[i] == name) return pointer_at<sfh::Selector>(i);
            return nullptr;
        };
        api.class_getInstanceMethod = &instance_method;
        api.class_getSuperclass = +[](sfh::ObjcClass child) { return child == cls(root) ? nullptr : cls(root); };
        api.method_getTypeEncoding = +[](sfh::ObjcMethod method) {
            constexpr std::array encodings{"", "v8@0:4", "@12@0:4@8", "@16@0:4@8@12", "@16@0:4@8@12",
                "@8@0:4", "v12@0:4@8", "@12@0:4@8", "@12@0:4r*8", "r*8@0:4", "@12@0:4@8",
                "@8@0:4", "Vv8@0:4", "i8@0:4", "@8@0:4", "@8@0:4", "@24@0:4{?=iii}8@20",
                "@8@0:4", "@8@0:4", "I8@0:4", "@12@0:4i8", "v12@0:4@8", "v8@0:4", "v8@0:4",
                "@12@0:4@8", "@8@0:4"};
            const auto index = method_index(method);
            return static_cast<std::size_t>(active->bad_encoding) == index ? "invalid" : encodings.at(index);
        };
        api.method_getImplementation = +[](sfh::ObjcMethod method) { return active->imps.at(method_index(method)); };
        api.method_setImplementation = +[](sfh::ObjcMethod method, sfh::Imp replacement) {
            return std::exchange(active->imps.at(method_index(method)), replacement);
        };
        api.class_addMethod = +[](sfh::ObjcClass child, sfh::Selector selector, sfh::Imp replacement,
                                 const char*) -> sfh::ObjcBool {
            SFH_REQUIRE(selector == sel(dealloc));
            SFH_REQUIRE(child == cls(combat) || child == cls(generator));
            active->imps[child == cls(combat) ? combat_dealloc : generator_dealloc] = replacement;
            return true;
        };
        api.objc_msg_lookup_super = +[](sfh::ObjcSuper* super, sfh::Selector selector) {
            SFH_REQUIRE(super->super_class == cls(root) && selector == sel(dealloc));
            return active->imps[dealloc];
        };
        api.object_getClass = &object_class;
        api.class_getInstanceVariable = +[](sfh::ObjcClass type, const char* name) -> sfh::ObjcIvar {
            const std::string_view value{name};
            if (type == cls(combat)) {
                if (value == "_enemyRef") return pointer_at<sfh::ObjcIvar>(offsetof(Battle, ref));
                if (value == "_textGenerator") return pointer_at<sfh::ObjcIvar>(offsetof(Battle, generator));
                if (value == "_enemyName") return pointer_at<sfh::ObjcIvar>(offsetof(Battle, name));
                if (value == "_enemyNameIsProperNoun") return pointer_at<sfh::ObjcIvar>(UINTPTR_MAX);
            } else if (type == cls(generator)) {
                if (value == "_enemyDictionary") return pointer_at<sfh::ObjcIvar>(offsetof(Generator, dictionary));
                if (value == "_encounterModifierSet") return pointer_at<sfh::ObjcIvar>(offsetof(Generator, modifiers));
                if (value == "_playerContent") return pointer_at<sfh::ObjcIvar>(offsetof(Generator, player));
                if (value == "_monsterContent") return pointer_at<sfh::ObjcIvar>(offsetof(Generator, monster));
                if (value == "_playerIsFemale" && active->has_gender)
                    return pointer_at<sfh::ObjcIvar>(offsetof(Generator, female));
            }
            return nullptr;
        };
        api.ivar_getTypeEncoding = +[](sfh::ObjcIvar ivar) {
            return ivar == pointer_at<sfh::ObjcIvar>(UINTPTR_MAX) ||
                   ivar == pointer_at<sfh::ObjcIvar>(offsetof(Generator, female)) ? "i" : "@";
        };
        api.ivar_getOffset = +[](sfh::ObjcIvar ivar) -> std::ptrdiff_t {
            return ivar == pointer_at<sfh::ObjcIvar>(UINTPTR_MAX) ? offsetof(Battle, proper) : reinterpret_cast<std::ptrdiff_t>(ivar);
        };
        api.class_getInstanceSize = +[](sfh::ObjcClass type) { return type == cls(combat) ? sizeof(Battle) : sizeof(Generator); };
        api.object_getIvar = +[](sfh::ObjcId value, sfh::ObjcIvar ivar) {
            return *reinterpret_cast<sfh::ObjcId*>(reinterpret_cast<unsigned char*>(value) +
                                                   reinterpret_cast<std::ptrdiff_t>(ivar));
        };
        api.objc_msg_lookup = +[](sfh::ObjcId receiver, sfh::Selector selector) -> sfh::Imp {
            const auto method = instance_method(object_class(receiver), selector);
            return method ? active->imps.at(method_index(method)) : nullptr;
        };
        return api;
    }

    void destroy(sfh::ObjcId value) {
        const auto method = instance_method(cls(object(value).cls), sel(dealloc));
        std::bit_cast<DeallocFn>(imps[method_index(method)])(value, sel(dealloc));
    }

    void switch_to(sfh::LocaleMode mode) {
        locale.set_mode(mode);
        locale.poll_refresh_on_main_thread();
    }

    void start_battle() {
        auto self = id(battle.object);
        SFH_REQUIRE(std::bit_cast<CombatFn>(imps[init])(self, sel(init), nullptr) == self);
        generator_data.female = 1;
    }

    void require_report(bool paired) {
        const auto mode = locale.mode();
        const auto generation = locale.generation();
        const int before = cycles;
        const auto random_before = sfh::test_report_random;
        const auto english_line = text("Report " + std::to_string(before));
        const auto chinese_line = text("战报" + std::to_string(before));
        const auto result = std::bit_cast<Report>(imps[report])(
            id(generator_data.object), sel(report), {-1, 17, 3}, id(state));
        SFH_REQUIRE(result == (mode == sfh::LocaleMode::en ? english_line : chinese_line));
        SFH_REQUIRE(cycles == before + 1 && primary_calls == cycles - 4 && draws == 2 * primary_calls);
        SFH_REQUIRE(sfh::test_report_random.front() == random_before.front() + 1);
        SFH_REQUIRE(sfh::test_report_random.back() == random_before.back() + 1);
        SFH_REQUIRE(state.owners == 1 && copy.owners == 0 && generator_data.female == 1);
        SFH_REQUIRE(locale.mode() == mode && locale.generation() == generation);
        SFH_REQUIRE(sfh::localized_ui_title(english_line, sfh::LocaleMode::zh) == (paired ? chinese_line : english_line));
        SFH_REQUIRE(sfh::localized_ui_title(chinese_line, sfh::LocaleMode::en) == (paired ? english_line : chinese_line));
    }

    void require_text(std::string_view name, std::string_view line, std::string_view expected_pronoun) {
        SFH_REQUIRE(object(battle.name).text == name);
        const auto phrase = std::bit_cast<CombatFn>(imps[lookup])(generator_data.dictionary, sel(lookup), text("line"));
        SFH_REQUIRE(object(phrase).text == line);
        const auto word = std::bit_cast<CombatFn>(imps[pronoun])(id(generator_data.object), sel(pronoun), text("he"));
        SFH_REQUIRE(object(word).text == expected_pronoun);
    }
};

}

SFH_TEST(punctuation_combat_thread_mode_nests_and_defers_pending_refresh) {
    using sfh::LocaleMode;
    sfh::LocaleState locale({.initial_mode = LocaleMode::en});
    struct Listener {
        int calls{};
        LocaleMode mode{LocaleMode::en};
    } listener;
    SFH_REQUIRE(locale.register_refresh_listener(&listener, [](void* context, LocaleMode mode) noexcept {
        auto& observed = *static_cast<Listener*>(context);
        ++observed.calls;
        observed.mode = mode;
    }));
    locale.set_mode(LocaleMode::zh);
    const auto generation = locale.generation();
    {
        sfh::LocaleState::ScopedThreadMode other(LocaleMode::en);
        SFH_REQUIRE(locale.mode() == LocaleMode::en);
        LocaleMode observed{};
        std::thread reader([&] { observed = locale.mode(); });
        reader.join();
        SFH_REQUIRE(observed == LocaleMode::zh);
        {
            sfh::LocaleState::ScopedThreadMode nested(LocaleMode::zh);
            SFH_REQUIRE(locale.mode() == LocaleMode::zh);
            locale.poll_refresh_on_main_thread();
            SFH_REQUIRE(listener.calls == 0);
        }
        SFH_REQUIRE(locale.mode() == LocaleMode::en && locale.generation() == generation);
        locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(listener.calls == 0);
    }
    SFH_REQUIRE(locale.mode() == LocaleMode::zh && locale.generation() == generation);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(listener.calls == 1 && listener.mode == LocaleMode::zh);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(listener.calls == 1);
    locale.unregister_refresh_listener(&listener);
}

SFH_TEST(punctuation_combat_reload_switches_existing_battle_and_releases_tracking) {
    if (!enter_isolated_punctuation_case(L"combat_reload", L"punctuation_combat_reload")) return;
    using Fixture = CombatReloadFixture;
    Fixture fixture;
    const auto api = fixture.api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PunctuationHookState hooks(api, false, &fixture.locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == 5);
    transaction.commit();
    gate.enable();

    const auto battle = Fixture::id(fixture.battle.object);
    const auto init = [&] {
        return std::bit_cast<CombatFn>(fixture.imps[Fixture::init])(battle, Fixture::sel(Fixture::init), nullptr);
    };
    SFH_REQUIRE(init() == battle);
    SFH_REQUIRE(fixture.modifier_set.owners == 1);
    fixture.require_text("Goblin", "The goblin swings.", "it");
    fixture.switch_to(sfh::LocaleMode::zh);
    fixture.require_text("地精", "地精挥剑。", "这只地精");
    SFH_REQUIRE(fixture.battle.proper == 1);
    SFH_REQUIRE(!fixture.generator_data.player && !fixture.generator_data.monster);
    SFH_REQUIRE(Fixture::object(fixture.text("Previous player line")).owners == 0);
    SFH_REQUIRE(Fixture::object(fixture.text("Previous monster line")).owners == 0);
    SFH_REQUIRE(fixture.english.owners == 0 && fixture.chinese.owners == 1);
    SFH_REQUIRE(fixture.arrays[0].owners == 0 && fixture.arrays[1].owners == 1);
    SFH_REQUIRE(fixture.rebuilt == 2);

    fixture.fail_load = true;
    fixture.switch_to(sfh::LocaleMode::en);
    fixture.require_text("地精", "地精挥剑。", "这只地精");
    SFH_REQUIRE(fixture.battle.proper == 1 && fixture.rebuilt == 2);
    fixture.fail_load = false;
    fixture.switch_to(sfh::LocaleMode::zh);
    fixture.switch_to(sfh::LocaleMode::en);
    fixture.require_text("Goblin", "The goblin swings.", "it");
    SFH_REQUIRE(fixture.battle.proper == 0 && fixture.rebuilt == 4);
    SFH_REQUIRE(fixture.english.owners == 1 && fixture.chinese.owners == 0);
    SFH_REQUIRE(fixture.arrays[1].owners == 0 && fixture.arrays[2].owners == 1);

    fixture.destroy(battle);
    SFH_REQUIRE(fixture.destroyed == 2 && fixture.modifier_set.owners == 0);
    SFH_REQUIRE(fixture.english.owners == 0 && fixture.arrays[2].owners == 0);
    fixture.switch_to(sfh::LocaleMode::zh);
    SFH_REQUIRE(fixture.loads == 3);
    fixture.switch_to(sfh::LocaleMode::en);
    SFH_REQUIRE(init() == battle && fixture.modifier_set.owners == 1);
    retire(hooks, transaction, gate);
    SFH_REQUIRE(fixture.modifier_set.owners == 0);
    SFH_REQUIRE(fixture.imps[Fixture::combat_dealloc] == fixture.imps[Fixture::dealloc]);
    SFH_REQUIRE(fixture.imps[Fixture::generator_dealloc] == fixture.imps[Fixture::dealloc]);
    fixture.switch_to(sfh::LocaleMode::zh);
    SFH_REQUIRE(fixture.loads == 3);
    fixture.destroy(battle);
    SFH_REQUIRE(fixture.destroyed == 4 && fixture.english.owners == 0);
}

SFH_TEST(punctuation_combat_report_replays_on_a_copy_and_releases_cached_generators) {
    if (!enter_isolated_punctuation_case(L"combat_pairs", L"punctuation_combat_report_replays")) return;
    using Fixture = CombatReloadFixture;
    Fixture fixture;
    fixture.reports = true;
    const auto api = fixture.api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PunctuationHookState hooks(api, false, &fixture.locale);
    TempDirectory directory;
    sfh::UiTextHookState ui(api, directory.path(), true, nullptr);
    SFH_REQUIRE(hooks.prepare(bridge, gate) && ui.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction) && ui.stage(transaction));
    transaction.commit();
    gate.enable();

    fixture.start_battle();
    SFH_REQUIRE(fixture.loads == 0 && fixture.shadow_inits == 0);
    fixture.fail_snapshot = true;
    fixture.require_report(false);
    fixture.fail_snapshot = false;
    fixture.first.text = "bad.12x";
    fixture.require_report(false);
    fixture.first.text = "line.0.12";
    SFH_REQUIRE(fixture.loads == 0 && fixture.shadow_calls == 0);
    fixture.fail_load = true;
    fixture.require_report(false);
    fixture.fail_load = false;
    fixture.require_report(true);
    fixture.require_report(true);
    SFH_REQUIRE((fixture.replayed == std::vector<int>{2, 0, 2, 0}));
    SFH_REQUIRE(fixture.shadow_inits == 1 && fixture.shadow_calls == 2 && fixture.loads == 2);
    SFH_REQUIRE(fixture.shadow.object.owners == 1 && fixture.modifier_set.owners == 1);
    fixture.choice_count = 0;
    fixture.require_report(false);
    fixture.choice_count = 3;
    fixture.extra_choice = true;
    fixture.require_report(false);
    fixture.extra_choice = false;
    fixture.throw_shadow = true;
    fixture.require_report(false);
    fixture.throw_shadow = false;
    fixture.switch_to(sfh::LocaleMode::zh);
    SFH_REQUIRE(fixture.shadow_releases == 1 && fixture.shadow.object.owners == 0);
    fixture.require_report(true);
    SFH_REQUIRE(fixture.shadow_inits == 2 && fixture.shadow.dictionary == Fixture::id(fixture.english));

    const auto battle = Fixture::id(fixture.battle.object);
    const auto generator_id = Fixture::id(fixture.generator_data.object);
    fixture.battle.generator = nullptr;
    fixture.destroy(battle);
    SFH_REQUIRE(fixture.shadow_releases == 2 && fixture.modifier_set.owners == 1);
    fixture.destroy(generator_id);
    SFH_REQUIRE(fixture.modifier_set.owners == 0);
    fixture.switch_to(sfh::LocaleMode::en);
    fixture.start_battle();
    fixture.require_report(true);
    fixture.destroy(generator_id);
    SFH_REQUIRE(fixture.shadow_releases == 3 && fixture.modifier_set.owners == 0);
    fixture.battle.generator = nullptr;
    fixture.destroy(battle);

    fixture.start_battle();
    fixture.require_report(true);
    retire(hooks, transaction, gate);
    ui.retire_after_rollback();
    SFH_REQUIRE(fixture.shadow_releases == 4 && fixture.modifier_set.owners == 0);
    fixture.destroy(battle);
    SFH_REQUIRE(fixture.english.owners == 0 && fixture.chinese.owners == 0);
}

SFH_TEST(punctuation_combat_report_optional_abi_and_missing_gender) {
    if (!enter_isolated_punctuation_case(L"combat_abi", L"punctuation_combat_report_optional")) return;
    using Fixture = CombatReloadFixture;
    for (const auto bad : {Fixture::report, Fixture::get_random, Fixture::at_index, Fixture::Method{}}) {
        Fixture fixture;
        fixture.reports = true;
        fixture.has_gender = false;
        fixture.bad_encoding = bad;
        const auto api = fixture.api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::PunctuationHookState hooks(api, false, &fixture.locale);
        TempDirectory directory;
        sfh::UiTextHookState ui(api, directory.path(), true, nullptr);
        SFH_REQUIRE(hooks.prepare(bridge, gate) && ui.prepare(bridge, gate));
        sfh::HookTransaction transaction(api);
        SFH_REQUIRE(hooks.stage(transaction));
        SFH_REQUIRE(transaction.checkpoint() == (bad ? 5u : 7u));
        SFH_REQUIRE(ui.stage(transaction));
        transaction.commit();
        gate.enable();
        fixture.start_battle();
        fixture.require_report(!bad);
        SFH_REQUIRE(fixture.shadow_calls == (bad ? 0 : 1));
        fixture.destroy(Fixture::id(fixture.battle.object));
        retire(hooks, transaction, gate);
        ui.retire_after_rollback();
    }
}
