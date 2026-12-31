#include "sfh/punctuation_hook.h"

#include "sfh/hook_slot.h"
#include "sfh/objc_objects.h"
#include "sfh/ui_text_hook.h"
#include "sfh/utf8.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfh {
#ifdef SFH_STATIC
// Stand-in for the game's two banks of 624 words plus the current cursor.
std::array<std::uint32_t, 1249> test_report_random{};
#endif
namespace {

bool valid_bmp_rule_string(std::u16string_view value, std::size_t minimum_size) noexcept {
    if (value.size() < minimum_size || value.size() > 8) return false;
    for (const auto codepoint : value) {
        if (codepoint == 0 || (codepoint >= 0xd800 && codepoint <= 0xdfff)) return false;
    }
    return true;
}

constexpr int punctuation_index(std::uint32_t value) noexcept {
    switch (value) {
    case ',': return 0;
    case 0x3001: return 1;
    case 0xff0c: return 2;
    case '.': return 3;
    case 0x3002: return 4;
    case '!': return 5;
    case 0xff01: return 6;
    case '?': return 7;
    case 0xff1f: return 8;
    case ':': return 9;
    case 0xff1a: return 10;
    case ';': return 11;
    case 0xff1b: return 12;
    case 0x201d: return 13;
    case 0x2014: return 14;
    case 0x2019: return 15;
    default: return -1;
    }
}

struct CompiledPunctuationTable {
    static constexpr int alphabet_size = 16;
    static constexpr std::size_t no_rule = static_cast<std::size_t>(-1);
    // A surrogate is unavailable as a replacement, so it can mark a prefix
    // that needs the ordered matcher. Column zero represents unindexed characters.
    static constexpr char16_t match_extension = u'\xd800';
    struct Pair {
        char16_t replacement{};
        std::size_t order{no_rule};
    };
    std::array<Pair, alphabet_size * alphabet_size> pairs{};
    std::array<char16_t, alphabet_size * (alphabet_size + 1)> plain_pairs{};
    std::array<std::vector<std::size_t>, alphabet_size> extensions;
    std::unordered_map<char16_t, std::vector<std::size_t>> buckets;
    bool valid{true};
    bool shrinking{true};
    bool only_punctuation{true};

    explicit CompiledPunctuationTable(const PunctuationRules& rules) {
        for (const auto& rule : rules.replacements) {
            if (!valid_bmp_rule_string(rule.from, 2) || !valid_bmp_rule_string(rule.to, 1) ||
                rule.to.size() > rule.from.size()) {
                valid = false;
                return;
            }
            shrinking &= rule.to.size() < rule.from.size();
            only_punctuation &= std::ranges::all_of(rule.from, [](const auto value) {
                return punctuation_index(value) >= 0 || value == 0x2026;
            });
        }
        for (std::size_t i = 0; i < rules.replacements.size(); ++i) {
            const auto& rule = rules.replacements[i];
            const auto first = punctuation_index(rule.from[0]);
            const auto second = punctuation_index(rule.from[1]);
            if (first >= 0 && second >= 0 && rule.from.size() == 2 && rule.to.size() == 1) {
                auto& value = pairs[first * alphabet_size + second];
                if (value.replacement == 0) value = {rule.to[0], i};
            } else if (first >= 0) {
                extensions[first].push_back(i);
            } else {
                buckets[rule.from[0]].push_back(i);
            }
        }
        for (int first = 0; first < alphabet_size; ++first) {
            for (int second = 0; second < alphabet_size; ++second) {
                plain_pairs[plain_index(first, second)] = pairs[first * alphabet_size + second].replacement;
            }
            for (const auto index : extensions[first]) {
                const auto second = punctuation_index(rules.replacements[index].from[1]);
                if (second < 0 || index < pairs[first * alphabet_size + second].order)
                    plain_pairs[plain_index(first, second)] = match_extension;
            }
        }
    }

    static constexpr int plain_index(int first, int second) noexcept {
        return first * (alphabet_size + 1) + (second + 1);
    }
};

constexpr std::array<std::string_view, 4> pronoun_genders{"neuter", "male", "female", "plural"};
constexpr std::array<std::string_view, 5> pronoun_words{"he", "his", "he's", "him", "himself"};
constexpr std::array pronoun_defaults{"它", "他", "她", "它们"};
constexpr std::array pronoun_keys{"he", "his", "he's", "him", "himself", "pronouns", "gender"};

struct PronounText {
    std::string text;
    mutable std::atomic<ObjcId> retained{};
};

using PronounTable = std::array<std::array<PronounText, pronoun_words.size()>, pronoun_genders.size()>;

void read_pronouns(PronounTable& table, std::string_view tsv) {
    const auto header_end = tsv.find('\n');
    if (header_end == tsv.npos) return;
    tsv.remove_prefix(header_end + 1);
    while (!tsv.empty()) {
        const auto end = tsv.find('\n');
        auto row = tsv.substr(0, end);
        tsv.remove_prefix(end == tsv.npos ? tsv.size() : end + 1);
        if (row.ends_with('\r')) row.remove_suffix(1);
        const auto gender_end = row.find('\t');
        if (gender_end == row.npos) continue;
        const auto word_end = row.find('\t', gender_end + 1);
        if (word_end == row.npos) continue;
        const auto gender = std::ranges::find(pronoun_genders, row.substr(0, gender_end));
        const auto word = std::ranges::find(pronoun_words, row.substr(gender_end + 1, word_end - gender_end - 1));
        const auto text = row.substr(word_end + 1);
        if (gender != pronoun_genders.end() && word != pronoun_words.end() && !text.empty() &&
            text.find('\t') == text.npos && text.find('\0') == text.npos && valid_utf8(text)) {
            table[gender - pronoun_genders.begin()][word - pronoun_words.begin()].text = text;
        }
    }
}

struct ReleaseCombatObject {
    const ObjcObjects* objects;
    void operator()(ObjcId object) const noexcept { objects->release(object); }
};

using OwnedCombatObject = std::unique_ptr<objc_object, ReleaseCombatObject>;

struct LiveCombatGenerator {
    OwnedCombatObject modifiers;
    LocaleMode mode;
    OwnedCombatObject shadow{};
};

struct LiveCombat {
    ObjcId generator;
    std::string resource;
};

}

struct CompiledPunctuationRules::State {
    explicit State(PunctuationRules value) : rules(std::move(value)), table(rules) {}
    const PunctuationRules rules;
    const CompiledPunctuationTable table;
};

struct PunctuationHookState::State {
    State(const RuntimeApi& api_value, const LocaleState* locale_state_value,
          bool combat_cleanup_enabled_value, Logger* logger_value, PunctuationRules rules_value,
          std::string_view pronoun_tsv)
        : api(api_value), locale_state(locale_state_value), combat_cleanup_enabled(combat_cleanup_enabled_value),
          logger(logger_value), punctuation(std::move(rules_value)) {
        read_pronouns(pronouns, pronoun_tsv);
    }

    bool is_zh() const noexcept {
        return locale_state ? locale_state->mode() == LocaleMode::zh : static_zh;
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    const LocaleState* locale_state{};
    bool static_zh{};
    const bool combat_cleanup_enabled;
    Logger* logger{};
    const CompiledPunctuationRules punctuation;
    ObjcMethod method{};
    OriginalImpSlot original;
    ObjcMethod append_method{};
    OriginalImpSlot append_original;
    Selector current_string_selector{};
    Imp current_string_imp{};
    ObjcMethod pronoun_method{};
    OriginalImpSlot pronoun_original;
    ObjcIvar enemy_dictionary{};
    Selector object_for_key{};
    PronounTable pronouns;
    mutable std::array<std::atomic<ObjcId>, pronoun_keys.size()> pronoun_key_objects{};
    mutable std::array<std::atomic<ObjcId>, pronoun_defaults.size()> pronoun_default_objects{};
    mutable std::atomic<ObjcMethod> dictionary_method{};
    mutable std::atomic<ObjcClass> dictionary_class{};
    std::ptrdiff_t player_is_female_offset{-1};
    std::size_t player_is_female_size{};
    ObjcClass combat_class{};
    ObjcClass generator_class{};
    ObjcMethod combat_init{};
    ObjcMethod generator_init{};
    OriginalImpSlot combat_init_original;
    OriginalImpSlot generator_init_original;
    ObjcMethod report_method{};
    ObjcMethod random_method{};
    OriginalImpSlot report_original;
    OriginalImpSlot random_original;
    Selector generator_init_selector{};
    Selector state_init_selector{};
    Selector snapshot_selector{};
    Selector path_selector{};
    Selector count_selector{};
    Selector index_selector{};
    ObjcIvar enemy_ref{};
    ObjcIvar text_generator{};
    std::ptrdiff_t enemy_name_offset{};
    std::ptrdiff_t proper_name_offset{};
    std::ptrdiff_t dictionary_offset{};
    std::ptrdiff_t encounter_modifiers_offset{};
    std::ptrdiff_t player_content_offset{};
    std::ptrdiff_t monster_content_offset{};
    ObjcId resource_receiver{};
    ObjcId array_receiver{};
    Selector resource_selector{};
    Selector array_selector{};
    Selector rebuild_selector{};
    Selector bool_value_selector{};
    std::atomic_bool tracking_combat{};
    std::recursive_mutex live_combat_mutex;
    std::unordered_map<ObjcId, LiveCombat> live_combat;
    std::unordered_map<ObjcId, LiveCombatGenerator> live_generators;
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
    for (const auto terminal : {u'\uff01', u'\uff1f', u'!', u'?'}) {
        const auto replacement = terminal == u'\uff01' || terminal == u'!' ? u'\uff01' : u'\uff1f';
        for (const auto stop : {u'\u3002', u'.'}) add(terminal, stop, replacement);
    }
    for (const auto stop : {u'\u3002', u'.'}) {
        for (const auto terminal : {u'\uff01', u'\uff1f', u'!', u'?'})
            add(stop, terminal, terminal == u'\uff01' || terminal == u'!' ? u'\uff01' : u'\uff1f');
    }
    for (const auto comma : {u'\uff0c', u','}) {
        add(comma, u'\u3001', u'\uff0c');
        add(u'\u3001', comma, u'\uff0c');
    }
    for (const auto mark : {u'\uff1b', u'\uff1a'}) {
        add(mark, u'\u3002', u'\u3002');
        add(mark, u'.', u'\u3002');
        add(mark == u'\uff1b' ? u';' : u':', u'\u3002', u'\u3002');
        add(mark, u'\uff0c', u'\uff0c');
        add(u'\uff0c', mark, u'\uff0c');
    }
    for (const auto& rule : {
        PunctuationReplacement{u"，”。", u"。”"}, {u"，”.", u"。”"},
        {u"。”。", u"。”"}, {u"。”.", u"。”"}, {u"！”。", u"！”"}, {u"！”.", u"！”"},
        {u"？”。", u"？”"}, {u"？”.", u"？”"}, {u"？”，", u"？”"}, {u"！”，", u"！”"},
        {u"。”，", u"。”"}, {u"。””", u"。”"}, {u"””", u"”"},
        {u"——。", u"——"}, {u"—。", u"—"}}) {
        rules.replacements.push_back(rule);
    }
    return rules;
}

namespace {

constexpr std::string_view combat_encoding{"@12@0:4@8"};
constexpr std::string_view two_objects_encoding{"@16@0:4@8@12"};
constexpr std::string_view append_encoding{"v12@0:4@8"};
constexpr std::string_view report_encoding{"@24@0:4{?=iii}8@20"};
constexpr std::string_view index_encoding{"@12@0:4i8"};

struct CombatOutcome { int values[3]; };
using ReportFn = ObjcId (*)(ObjcId, Selector, CombatOutcome, ObjcId);

using CombatFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using TwoObjectsFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
using AppendFn = void (*)(ObjcId, Selector, ObjcId);
using CurrentStringFn = ObjcId (*)(ObjcId, Selector);

HookStateSlot<PunctuationHookState::State> hook_state;
HookSlot punctuation_fallback, append_fallback, pronoun_fallback;
HookSlot combat_init_fallback, generator_init_fallback;
HookSlot report_fallback, random_fallback;
LocaleDeallocHook combat_cleanup, generator_cleanup;
std::mutex hook_install_mutex;
thread_local bool punctuation_hook_active{};
thread_local bool pronoun_hook_active{};
thread_local bool append_hook_active{};
thread_local struct {
    const PunctuationHookState::State* state{};
    ObjcId chunk{};
    ObjcId backing{};
    InterwordAppendCursor cursor;
} append_tail;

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

bool is_cjk_ideograph(std::uint32_t value) noexcept {
    return (value >= 0x3400 && value <= 0x4dbf) ||
        (value >= 0x4e00 && value <= 0x9fff) ||
        (value >= 0xf900 && value <= 0xfaff);
}

bool is_cjk_space_neighbor(char32_t cp) noexcept {
    constexpr std::u32string_view marks = U"。！？，、；：“”‘’（）《》【】—…";
    return is_cjk_ideograph(cp) || marks.find(cp) != marks.npos;
}


constexpr std::uint32_t first_markup = 0x110000;

bool inline_token(std::uint32_t token) noexcept {
    return token >= first_markup && (token & 1u) == 0;
}

bool punctuation_space(std::uint32_t value) noexcept {
    return value == ' ' || value == '\t' || value == 0x3000 || value == 0x00a0;
}

bool starts_tag(char value) noexcept;
bool closes_tag(char value, char& quote) noexcept;

bool inline_tag(std::string_view tag) noexcept {
    tag.remove_prefix(tag.starts_with("</") ? 2 : 1);
    const auto name = tag.substr(0, tag.find_first_of(" \t\r\n/>"));
    return name == "i" || name == "b" || name == "u" || name == "em" ||
        name == "strong" || name == "font" || name == "span" || name == "color";
}

template <bool Markup>
bool repair_plain_boundaries(std::string_view input, std::string& output,
                             const PunctuationRules& rules, const CompiledPunctuationTable* replacements,
                             bool* invalid_utf8, bool has_cjk_context) {

    std::array<std::uint32_t, 512> stack_source;
    std::array<std::uint32_t, 512> stack_target;
    std::vector<std::uint32_t> heap;
    auto source = std::span<std::uint32_t>{stack_source};
    auto target = std::span<std::uint32_t>{stack_target};
    if (input.size() > source.size()) {
        heap.resize(input.size() * 2);
        source = {heap.data(), input.size()};
        target = {heap.data() + input.size(), input.size()};
    }
    std::size_t size{};
    bool changed_any{};
    bool has_space{};
    std::vector<std::string_view> tags;
    const auto invalid = [&] {
        if (invalid_utf8) *invalid_utf8 = true;
        return false;
    };
    for (std::size_t i{}; i < input.size();) {
        const auto first = static_cast<unsigned char>(input[i++]);
        if constexpr (Markup) {
            if (first == '<' && i < input.size() && starts_tag(input[i])) {
                auto end = i;
                char quote = 0;
                while (end < input.size() && !closes_tag(input[end], quote)) ++end;
                if (end == input.size()) return false;
                const auto tag = input.substr(i - 1, end + 2 - i);
                source[size++] = first_markup + 2 * static_cast<std::uint32_t>(tags.size()) +
                    (inline_tag(tag) ? 0u : 1u);
                tags.push_back(tag);
                i = end + 1;
                continue;
            }
        }
        if (first < 0x80) {
            if (first == 0) return invalid();
            has_space |= first == ' ' || first == '\t';
            source[size++] = first;
            continue;
        }
        const auto* bytes = reinterpret_cast<const unsigned char*>(input.data() + i);
        std::uint32_t value;
        if (first >= 0xe0 && first < 0xf0) {
            if (input.size() - i < 2 || ((bytes[0] ^ 0x80u) | (bytes[1] ^ 0x80u)) >= 0x40u)
                return invalid();
            value = ((first & 0x0fu) << 12) | ((bytes[0] & 0x3fu) << 6) | (bytes[1] & 0x3fu);
            if (value < 0x800 || (value >= 0xd800 && value <= 0xdfff)) return invalid();
            i += 2;
            if (!has_cjk_context)
                has_cjk_context = (value >= 0x2e80 && value <= 0x9fff) ||
                    (value >= 0xf900 && value <= 0xfaff) || (value >= 0xff00 && value <= 0xffef);
        } else if (first < 0xe0) {
            if (first < 0xc2 || i == input.size() || (bytes[0] & 0xc0) != 0x80) return invalid();
            value = ((first & 0x1fu) << 6) | (bytes[0] & 0x3fu);
            ++i;
        } else {
            if (first > 0xf4 || input.size() - i < 3 ||
                ((bytes[0] ^ 0x80u) | (bytes[1] ^ 0x80u) | (bytes[2] ^ 0x80u)) >= 0x40u)
                return invalid();
            value = ((first & 7u) << 18) | ((bytes[0] & 0x3fu) << 12) |
                ((bytes[1] & 0x3fu) << 6) | (bytes[2] & 0x3fu);
            if (value < 0x10000 || value > 0x10ffff) return invalid();
            i += 3;
        }
        source[size++] = value;
    }
    if (rules.cjk_only && !has_cjk_context) return false;

    const auto skip_between = [&rules](std::span<const std::uint32_t> value, std::size_t index,
                                       [[maybe_unused]] bool cross_tags) noexcept {
        while (index < value.size()) {
            if constexpr (Markup) {
                if (cross_tags && inline_token(value[index])) {
                    ++index;
                    continue;
                }
            }
            if (!rules.ignore_spaces_between || !punctuation_space(value[index])) break;
            ++index;
        }
        return index;
    };
    const auto matches = [&skip_between](std::span<const std::uint32_t> value, std::size_t index,
                                         const std::u16string& from, std::size_t& end) noexcept {
        bool cross_tags = false;
        if constexpr (Markup) {
            cross_tags = std::ranges::all_of(from, [](const auto value) {
                return punctuation_index(value) >= 0 || value == 0x2026;
            });
        }
        for (std::size_t part{}; part < from.size(); ++part) {
            if (part != 0) index = skip_between(value, index, cross_tags);
            if (index == value.size() || value[index] != from[part]) return false;
            ++index;
        }
        end = index;
        return true;
    };

    if (has_space && rules.remove_cjk_interword_spaces && size >= 3) {
        std::size_t written{};
        for (std::size_t index{}; index < size; ++index) {
            if (source[index] == ' ' || source[index] == '\t') {
                // Skip only style tokens. A second visible space preserves the whole gap.
                auto left = written;
                auto right = index + 1;
                // The spacing-only API also consumes tab-delimited separators.
                if (!replacements && source[index] == ' ' && right < size && source[right] == '\t')
                    ++right;
                const auto end = right;
                if constexpr (Markup) {
                    while (left && inline_token(source[left - 1])) --left;
                    while (right < size && inline_token(source[right])) ++right;
                }
                if (left && right < size && is_cjk_space_neighbor(source[left - 1]) &&
                    is_cjk_space_neighbor(source[right])) {
                    index = end - 1;
                    changed_any = true;
                    continue;
                }
            }
            source[written++] = source[index];
        }
        size = written;
    }

    const bool track_cycles = replacements && rules.repeat_until_stable && !replacements->shrinking;
    std::vector<std::vector<std::uint32_t>> seen;
    if (track_cycles) seen.emplace_back(source.begin(), source.begin() + size);
    for (std::uint32_t pass{}; replacements && pass < rules.max_passes; ++pass) {
        const auto& table = *replacements;
        const auto characters = source.first(size);
        std::size_t written{};
        bool changed{};
        for (std::size_t index{}; index < characters.size();) {
            const auto current = characters[index];
            const auto first = punctuation_index(current);
            CompiledPunctuationTable::Pair pair;
            const std::vector<std::size_t>* candidates = nullptr;
            auto end = index + 1;
            if (first >= 0) {
                const auto next = skip_between(characters, end, true);
                if (next == characters.size()) {
                    target[written++] = current;
                    ++index;
                    continue;
                }
                const auto second = punctuation_index(characters[next]);
                if constexpr (!Markup) {
                    const auto replacement = table.plain_pairs[
                        CompiledPunctuationTable::plain_index(first, second)];
                    if (replacement != CompiledPunctuationTable::match_extension) {
                        if (replacement) {
                            target[written++] = replacement;
                            index = next + 1;
                            changed = true;
                        } else {
                            target[written++] = current;
                            ++index;
                        }
                        continue;
                    }
                }
                if (second >= 0) {
                    pair = table.pairs[first * CompiledPunctuationTable::alphabet_size + second];
                    if (pair.replacement) end = next + 1;
                }
                candidates = &table.extensions[first];
            } else if (!table.buckets.empty() && current <= 0xffff) {
                const auto bucket = table.buckets.find(static_cast<char16_t>(current));
                if (bucket != table.buckets.end()) candidates = &bucket->second;
            }
            std::u16string_view replacement;
            if (candidates) {
                for (const auto rule_index : *candidates) {
                    if (rule_index >= pair.order) break;
                    const auto& rule = rules.replacements[rule_index];
                    if (!matches(characters, index, rule.from, end)) continue;
                    replacement = rule.to;
                    break;
                }
            }
            if (replacement.empty() && pair.replacement) {
                if constexpr (!Markup) {
                    target[written++] = pair.replacement;
                    index = end;
                    changed = true;
                    continue;
                }
                replacement = {&pair.replacement, 1};
            }
            if (replacement.empty()) {
                target[written++] = current;
                ++index;
                continue;
            }
            changed = true;
            if constexpr (Markup) {
                // Anchor the replacement at the first mark and keep intervening tags in place.
                for (; index < end; ++index) {
                    if (characters[index] >= first_markup) {
                        target[written++] = characters[index];
                    } else if (!replacement.empty()) {
                        target[written++] = replacement.front();
                        replacement.remove_prefix(1);
                    }
                }
                for (const auto value : replacement) target[written++] = value;
            } else {
                index = end;
                for (const auto value : replacement) target[written++] = value;
            }
        }
        if (!changed) break;
        changed_any = true;
        std::swap(source, target);
        size = written;
        if (!rules.repeat_until_stable) break;
        for (const auto& previous : seen) {
            if (std::ranges::equal(previous, source.first(size))) return false;
        }
        if (track_cycles) seen.emplace_back(source.begin(), source.begin() + size);
        if (pass + 1 == rules.max_passes) return false;
    }

    if (!changed_any) return false;
    output.clear();
    output.reserve(input.size());
    for (const auto value : source.first(size)) {
        if constexpr (Markup) {
            if (value >= first_markup) {
                output += tags[(value - first_markup) / 2];
                continue;
            }
        }
        if (!append_utf8(value, output)) return false;
    }
    return true;
}

bool starts_tag(char value) noexcept {
    return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') || value == '/';
}

bool closes_tag(char value, char& quote) noexcept {
    if (quote) {
        if (value == quote) quote = 0;
    } else if (value == '\'' || value == '"') {
        quote = value;
    } else {
        return value == '>';
    }
    return false;
}

bool repair_chinese_boundaries_impl(std::string_view input, std::string& output,
                                    const PunctuationRules& rules,
                                    const CompiledPunctuationTable* table,
                                    bool validated = false, bool* invalid_utf8 = nullptr,
                                    bool has_cjk_context = false) {
    const bool applicable = rules.enabled && rules.max_passes != 0 && rules.max_passes <= 64 &&
        (table ? table->valid && (rules.remove_cjk_interword_spaces || !rules.replacements.empty())
               : rules.remove_cjk_interword_spaces && input.find_first_of(" \t") != input.npos);
    if (!applicable) {
        if (invalid_utf8 && !validated) *invalid_utf8 = !valid_utf8(input);
        return false;
    }
    if (input.find('<') == input.npos)
        return repair_plain_boundaries<false>(input, output, rules, table, invalid_utf8, has_cjk_context);
    if (!validated && (!valid_utf8(input) || input.find('\0') != input.npos)) {
        if (invalid_utf8) *invalid_utf8 = true;
        return false;
    }
    return repair_plain_boundaries<true>(input, output, rules, table, invalid_utf8, has_cjk_context);
}

ObjcId punctuation_hook(ObjcId self, Selector command, ObjcId value) noexcept {
    const auto state = hook_state.acquire();
    const bool active = state && state->method;
    const auto call = active ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = active ? state->original.wait() : punctuation_fallback.load();
    if (!original) {
        if (active) log_fallback(*state, "original_missing");
        return nullptr;
    }
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<CombatFn>(original)(self, command, value);
        } catch (...) {
            return nullptr;
        }
    };
    if (!call || punctuation_hook_active) return delegate();
    ReentrancyGuard guard{punctuation_hook_active};
    const auto original_result = delegate();
    if (!call->extension_enabled() || !original_result || !state->is_zh()) {
        return original_result;
    }

    try {
        const auto& objects = state->objects;
        const auto* utf8 = objects.utf8_string(original_result);
        if (!utf8) {
            log_fallback(*state, "utf8_unavailable");
            return original_result;
        }
        const std::string_view text{utf8};
        std::string repaired;
        bool invalid_utf8{};
        if (!state->punctuation.repair(text, repaired, false, &invalid_utf8)) {
            if (invalid_utf8) log_fallback(*state, "invalid_utf8");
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

void repair_story_append(PunctuationHookState::State& state, ObjcId chunk, ObjcId text) {
    const auto backing = typed_imp<CurrentStringFn>(state.current_string_imp)(
        chunk, state.current_string_selector);
    const auto* fragment = state.objects.utf8_string(text);
    const auto* bytes = state.objects.utf8_string(backing);
    if (!bytes) {
        append_tail = {};
        return;
    }
    const std::string_view value{bytes};
    const std::string_view appended = fragment ? fragment : "";
    const auto boundary = fragment && value.ends_with(appended) ? value.size() - appended.size() : 0;
    if (append_tail.state != &state || append_tail.chunk != chunk ||
        append_tail.backing != backing || boundary == 0)
        append_tail = {&state, chunk, backing, {}};

    std::string repaired;
    if (!repair_chinese_interword_append_utf8(value, boundary, append_tail.cursor,
                                             repaired, state.punctuation)) return;
    const auto replacement = state.objects.string_with_utf8(repaired.c_str());
    if (!replacement || !state.objects.set_string(backing, replacement)) append_tail = {};
}

void append_hook(ObjcId self, Selector command, ObjcId text) noexcept {
    const auto state = hook_state.acquire();
    const bool active = state && state->append_method;
    const auto call = active ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = typed_imp<AppendFn>(active ? state->append_original.wait() : append_fallback.load());
    if (!original) return;
    if (!call || !call->extension_enabled() || append_hook_active || !self || !text ||
        !state->is_zh() || !state->punctuation.rules().enabled) {
        append_tail = {};
        original(self, command, text);
        return;
    }
    ReentrancyGuard guard{append_hook_active};
    original(self, command, text);
    try {
        repair_story_append(*state, self, text);
    } catch (...) {
        append_tail = {};
        log_fallback(*state, "exception");
    }
}

void prepare_append(PunctuationHookState::State& state, RuntimeBridge& bridge) noexcept {
    const auto& api = state.api;
    const auto cls = api.objc_getClass("INKStoryChunk");
    if (!cls || !api.class_getSuperclass) return;
    const auto append = bridge.selector("appendString:");
    const auto method = append ? api.class_getInstanceMethod(cls, append) : nullptr;
    if (!method || !encoding_equals(api.method_getTypeEncoding(method), append_encoding)) return;
    const auto parent = bridge.superclass(cls);
    if (parent && method == api.class_getInstanceMethod(parent, append)) return;
    const auto original = api.method_getImplementation(method);
    if (!original || original == callback_imp(&append_hook)) return;

    const auto current = bridge.selector("currentEvaluatedString");
    const auto getter = current ? api.class_getInstanceMethod(cls, current) : nullptr;
    if (!getter || !encoding_equals(api.method_getTypeEncoding(getter), "@8@0:4")) return;
    state.current_string_imp = api.method_getImplementation(getter);
    if (!state.current_string_imp) return;
    state.current_string_selector = current;
    state.append_method = method;
}

ObjcId cached_pronoun_string(const ObjcObjects& objects, std::atomic<ObjcId>& slot, const char* text) {
    if (const auto cached = slot.load(std::memory_order_acquire)) return cached;
    const auto value = objects.string_with_utf8(text);
    if (!value) return nullptr;
    if (const auto retained = objects.retain(value)) {
        ObjcId existing{};
        if (slot.compare_exchange_strong(existing, retained, std::memory_order_acq_rel))
            return retained;
        objects.release(retained);
        return existing;
    }
    return value;
}

ObjcId pronoun_dictionary_value(const PunctuationHookState::State& state, ObjcId dictionary,
                               std::size_t key_index) {
    if (!dictionary) return nullptr;
    const auto cls = state.api.object_getClass(dictionary);
    if (!cls) return nullptr;
    ObjcMethod method{};
    if (cls == state.dictionary_class.load(std::memory_order_acquire)) {
        method = state.dictionary_method.load(std::memory_order_relaxed);
    } else {
        method = state.api.class_getInstanceMethod(cls, state.object_for_key);
        if (!method || !encoding_equals(state.api.method_getTypeEncoding(method), combat_encoding))
            return nullptr;
        ObjcMethod empty{};
        if (state.dictionary_method.compare_exchange_strong(empty, method, std::memory_order_relaxed))
            state.dictionary_class.store(cls, std::memory_order_release);
    }
    const auto lookup = typed_imp<CombatFn>(method ? state.api.method_getImplementation(method) : nullptr);
    const auto key = cached_pronoun_string(state.objects, state.pronoun_key_objects[key_index],
                                           pronoun_keys[key_index]);
    return lookup && key ? lookup(dictionary, state.object_for_key, key) : nullptr;
}

ObjcId chinese_pronoun(const PunctuationHookState::State& state, ObjcId self, ObjcId value) {
    const auto& objects = state.objects;
    const auto* request_text = objects.utf8_string(value);
    if (!request_text) return nullptr;
    const std::string_view request{request_text};
    if (request.empty()) return nullptr;
    const auto word = std::ranges::find_if(pronoun_words, [&](std::string_view candidate) {
        return request == candidate || (request.front() == 'H' && request.substr(1) == candidate.substr(1));
    });
    if (word == pronoun_words.end()) return nullptr;
    const auto word_index = static_cast<std::size_t>(word - pronoun_words.begin());

    const auto dictionary = state.api.object_getIvar(self, state.enemy_dictionary);
    const auto battle_pronouns = pronoun_dictionary_value(state, dictionary, pronoun_words.size());
    if (const auto translation = pronoun_dictionary_value(state, battle_pronouns, word_index)) {
        if (const auto* text = objects.utf8_string(translation); text && *text && valid_utf8(text))
            return translation;
    }
    const auto gender_value = pronoun_dictionary_value(state, dictionary, pronoun_keys.size() - 1);
    const auto* gender_text = gender_value ? objects.utf8_string(gender_value) : nullptr;
    const std::string_view gender = gender_text ? gender_text : "";

    std::size_t pronoun = 0;
    if (const auto found = std::ranges::find(pronoun_genders, gender); found != pronoun_genders.end()) {
        pronoun = static_cast<std::size_t>(found - pronoun_genders.begin());
    } else if (gender == "neuterReflectPlayer" && state.player_is_female_offset >= 0 &&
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
        pronoun = is_female ? 2 : 1;
    }

    const auto& entry = state.pronouns[pronoun][word_index];
    if (!entry.text.empty()) {
        if (const auto result = cached_pronoun_string(objects, entry.retained, entry.text.c_str())) return result;
    }
    return cached_pronoun_string(objects, state.pronoun_default_objects[pronoun], pronoun_defaults[pronoun]);
}

ObjcId pronoun_hook(ObjcId self, Selector command, ObjcId value) noexcept {
    const auto state = hook_state.acquire();
    const bool active = state && state->pronoun_method;
    const auto delegate = [&]() noexcept -> ObjcId {
        const auto original = active ? state->pronoun_original.wait() : pronoun_fallback.load();
        if (!original) return nullptr;
        try {
            return typed_imp<CombatFn>(original)(self, command, value);
        } catch (...) {
            return nullptr;
        }
    };
    if (!active) return delegate();

    auto call = state->gate->enter();
    if (!call.extension_enabled() || !self || !value || pronoun_hook_active) {
        return delegate();
    }
    ReentrancyGuard guard{pronoun_hook_active};
    try {
        auto chinese = state->is_zh();
        std::unique_lock lock{state->live_combat_mutex, std::defer_lock};
        if (state->tracking_combat.load(std::memory_order_acquire)) {
            lock.lock();
            if (const auto found = state->live_generators.find(self); found != state->live_generators.end())
                chinese = found->second.mode == LocaleMode::zh;
        }
        if (chinese) {
            if (const auto replacement = chinese_pronoun(*state, self, value)) return replacement;
        } else {
            return delegate();
        }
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

Imp combat_method(const RuntimeApi& api, ObjcClass cls, Selector selector, std::string_view encoding) {
    const auto method = cls && selector ? api.class_getInstanceMethod(cls, selector) : nullptr;
    return method && encoding_equals(api.method_getTypeEncoding(method), encoding)
        ? api.method_getImplementation(method) : nullptr;
}

// The Win32 report also draws two branch probabilities directly, before
// constructOutputFrom: starts picking text. Only use the verified game layout.
std::uint32_t* report_random_state([[maybe_unused]] ReportFn report) noexcept {
#ifdef SFH_STATIC
    return test_report_random.data();
#else
    const auto base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (!base || reinterpret_cast<const unsigned char*>(report) != base + 0x46ee0) return nullptr;
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != 0x5898f6b2 || nt->OptionalHeader.SizeOfImage != 0x821000 ||
        std::memcmp(base + 0x476c7, "\xe8\x24\x78\xfe\xff", 5) ||
        std::memcmp(base + 0x47bb3, "\xe8\x38\x73\xfe\xff", 5)) return nullptr;
    std::uint32_t* words{};
    std::memcpy(&words, base + 0x2efc9, sizeof(words));
    if (reinterpret_cast<const unsigned char*>(words) != base + 0x5c9530 ||
        !(base[0x5ca8bc] & 1) || *words > 1248) return nullptr;
    return words;
#endif
}

struct ReportRandomSnapshot {
    std::uint32_t* live;
    std::array<std::uint32_t, 1 + 2 * 624> words;

    explicit ReportRandomSnapshot(std::uint32_t* source) noexcept : live(source) {
        std::memcpy(words.data(), live, sizeof(words));
    }
    void restore() const noexcept { std::memcpy(live, words.data(), sizeof(words)); }
};

struct ReportChoices {
    PunctuationHookState::State& state;
    std::vector<int> indices{};
    std::size_t cursor{};
    bool replay{};
    bool valid{true};

    void record(ObjcId content) {
        if (!valid) return;
        valid = false;
        if (!content) return;
        const auto path = typed_imp<CurrentStringFn>(combat_method(
            state.api, state.api.object_getClass(content), state.path_selector, "@8@0:4"));
        const auto chars = path ? state.objects.utf8_string(path(content, state.path_selector)) : nullptr;
        if (!chars) return;
        const std::string_view text{chars};
        const auto dot = text.rfind('.');
        if (dot == text.npos) return;
        int index{};
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data() + dot + 1, end, index);
        if (parsed.ec != std::errc{} || parsed.ptr != end || index < 0) return;
        indices.push_back(index);
        valid = true;
    }

    ObjcId next(ObjcId content) {
        if (!valid) return nullptr;
        valid = false;
        if (!content || cursor == indices.size()) return nullptr;
        const auto& api = state.api;
        const auto cls = api.object_getClass(content);
        const auto array = typed_imp<CurrentStringFn>(combat_method(api, cls, state.array_selector, "@8@0:4"));
        const auto items = array ? array(content, state.array_selector) : nullptr;
        if (!items) return nullptr;
        const auto count = typed_imp<unsigned (*)(ObjcId, Selector)>(combat_method(
            api, api.object_getClass(items), state.count_selector, "I8@0:4"));
        const auto size = count ? count(items, state.count_selector) : 0u;
        const auto at = typed_imp<ObjcId (*)(ObjcId, Selector, int)>(combat_method(
            api, cls, state.index_selector, index_encoding));
        if (!size || !at) return nullptr;
        const auto index = (std::min)(static_cast<unsigned>(indices[cursor++]), size - 1);
        const auto result = at(content, state.index_selector, static_cast<int>(index));
        valid = result != nullptr;
        return result;
    }
};

thread_local ReportChoices* current_choices{};

struct ReportScope {
    explicit ReportScope(ReportChoices& choices) noexcept { current_choices = &choices; }
    ~ReportScope() { current_choices = nullptr; }
};

ObjcId random_hook(ObjcId self, Selector command) noexcept {
    ObjcId result{};
    auto* choices = current_choices;
    try {
        if (choices && choices->replay) return choices->next(self);
        const auto state = hook_state.acquire();
        const auto original = state && state->random_method ? state->random_original.wait() : random_fallback.load();
        if (original) result = typed_imp<CurrentStringFn>(original)(self, command);
        if (choices) choices->record(result);
    } catch (...) {
        if (choices) choices->valid = false;
    }
    return result;
}

template<class Init, class... Args>
OwnedCombatObject make_combat_object(const ObjcObjects& objects, ObjcClass cls, Selector selector,
                                     Init init, Args... args) {
    OwnedCombatObject storage{objects.alloc(cls), ReleaseCombatObject{&objects}};
    if (!storage) return {};
    const auto result = init(storage.get(), selector, args...);
    // An Objective-C initializer consumes the allocation, including on a nil return.
    storage.release();
    return OwnedCombatObject{result, ReleaseCombatObject{&objects}};
}

OwnedCombatObject copy_combat_state(PunctuationHookState::State& state, ObjcId source) {
    const auto cls = state.api.object_getClass(source);
    const auto snapshot = typed_imp<CurrentStringFn>(combat_method(
        state.api, cls, state.snapshot_selector, "@8@0:4"));
    const auto init = typed_imp<CombatFn>(combat_method(state.api, cls, state.state_init_selector, combat_encoding));
    if (!snapshot || !init) return {};
    const auto data = snapshot(source, state.snapshot_selector);
    if (!data) return {};
    // dictionaryOfData shares textCycleCounts. initWithDictionary: copies it before the live report advances it.
    return make_combat_object(state.objects, cls, state.state_init_selector, init, data);
}

ObjcId load_fight_scene(PunctuationHookState::State& state, const LiveCombat& live) {
    const auto load = typed_imp<TwoObjectsFn>(combat_method(state.api, state.api.object_getClass(state.resource_receiver),
                                                            state.resource_selector, two_objects_encoding));
    const auto path = state.objects.string_with_utf8(live.resource.c_str());
    return load && path ? load(state.resource_receiver, state.resource_selector, path, nullptr) : nullptr;
}

ObjcId shadow_generator(PunctuationHookState::State& state, const LiveCombat& live, LiveCombatGenerator& generator) {
    if (!generator.shadow) {
        const auto dictionary = load_fight_scene(state, live);
        const auto init = typed_imp<TwoObjectsFn>(state.generator_init_original.wait());
        if (!dictionary || !init) return nullptr;
        generator.shadow = make_combat_object(state.objects, state.generator_class, state.generator_init_selector,
                                              init, dictionary, generator.modifiers.get());
        if (!generator.shadow) return nullptr;
    }
    if (state.player_is_female_size > 0) {
        const auto offset = state.player_is_female_offset;
        std::memcpy(reinterpret_cast<unsigned char*>(generator.shadow.get()) + offset,
                    reinterpret_cast<const unsigned char*>(live.generator) + offset, state.player_is_female_size);
    }
    return generator.shadow.get();
}

ObjcId report_hook(ObjcId self, Selector command, CombatOutcome outcome, ObjcId source) noexcept {
    const auto state = hook_state.acquire();
    const auto original = typed_imp<ReportFn>(state && state->report_method
        ? state->report_original.wait() : report_fallback.load());
    if (!original) return nullptr;
    const auto primary = [&]() noexcept -> ObjcId {
        try {
            return original(self, command, outcome, source);
        } catch (...) {
            return nullptr;
        }
    };
    if (!state || !self || !source || current_choices) return primary();
    const auto call = state->gate->enter();
    if (!call.extension_enabled() || !state->tracking_combat.load(std::memory_order_acquire)) return primary();

    ObjcId result{};
    try {
        std::lock_guard lock{state->live_combat_mutex};
        const auto battle = std::ranges::find_if(state->live_combat, [self](const auto& entry) {
            return entry.second.generator == self;
        });
        const auto entry = state->live_generators.find(self);
        if (battle == state->live_combat.end() || entry == state->live_generators.end()) return primary();
        const auto mode = entry->second.mode;
        const auto other_mode = mode == LocaleMode::en ? LocaleMode::zh : LocaleMode::en;
        const auto owner = battle->first;
        OwnedCombatObject copy{};
        {
            LocaleState::ScopedThreadMode other(other_mode);
            copy = copy_combat_state(*state, source);
        }
        if (!copy || copy.get() == source) return primary();

        ReportChoices choices{*state};
        ReportScope scope{choices};
        const auto random = report_random_state(original);
        if (!random) return primary();
        const ReportRandomSnapshot before{random};
        result = primary();
        if (!result || !choices.valid) return result;
        const auto live = state->live_combat.find(owner);
        const auto generator = state->live_generators.find(self);
        if (live == state->live_combat.end() || live->second.generator != self ||
            generator == state->live_generators.end() || generator->second.mode != mode) return result;
        choices.replay = true;
        LocaleState::ScopedThreadMode other(other_mode);
        const auto shadow = shadow_generator(*state, live->second, generator->second);
        if (!shadow || shadow == self) return result;
        ObjcId translated{};
        {
            struct RestoreRandom : ReportRandomSnapshot {
                using ReportRandomSnapshot::ReportRandomSnapshot;
                ~RestoreRandom() { restore(); }
            } after{random};
            before.restore();
            translated = original(shadow, command, outcome, copy.get());
        }
        if (!translated || !choices.valid || choices.cursor != choices.indices.size()) return result;
        const auto left = state->objects.utf8_string(result);
        const auto right = state->objects.utf8_string(translated);
        if (left && right) {
            if (mode == LocaleMode::en) remember_ui_pair(left, right);
            else remember_ui_pair(right, left);
        }
    } catch (...) {
        if (!result) return primary();
    }
    return result;
}

void swap_combat_object(ObjcId object, std::ptrdiff_t offset, OwnedCombatObject& replacement) noexcept {
    auto* storage = reinterpret_cast<unsigned char*>(object) + offset;
    ObjcId previous{};
    std::memcpy(&previous, storage, sizeof(previous));
    const auto next = replacement.release();
    std::memcpy(storage, &next, sizeof(next));
    replacement.reset(previous);
}

void reload_combat(PunctuationHookState::State& state, ObjcId combat, const LiveCombat& live,
                   LiveCombatGenerator& generator, LocaleMode mode) {
    const auto& api = state.api;
    const auto hold = [&](ObjcId value) {
        return OwnedCombatObject{state.objects.retain(value), ReleaseCombatObject{&state.objects}};
    };
    const auto array = typed_imp<CurrentStringFn>(combat_method(
        api, api.object_getClass(state.array_receiver), state.array_selector, "@8@0:4"));
    const auto rebuild = typed_imp<AppendFn>(combat_method(
        api, api.object_getClass(live.generator), state.rebuild_selector, append_encoding));
    if (!array || !rebuild) return;

    const auto generation = state.locale_state->generation();
    if (state.locale_state->mode() != mode) return;
    auto dictionary = hold(load_fight_scene(state, live));
    if (!dictionary || generation != state.locale_state->generation() || state.locale_state->mode() != mode) return;
    const auto get = typed_imp<CombatFn>(combat_method(
        api, api.object_getClass(dictionary.get()), state.object_for_key, combat_encoding));
    if (!get) return;
    const auto lookup = [&](const char* key) -> ObjcId {
        const auto object = state.objects.string_with_utf8(key);
        return object ? get(dictionary.get(), state.object_for_key, object) : nullptr;
    };
    auto name = hold(lookup("name"));
    if (!name || !state.objects.utf8_string(name.get())) return;
    int proper{};
    if (const auto value = lookup("proper")) {
        const auto read = typed_imp<int (*)(ObjcId, Selector)>(combat_method(
            api, api.object_getClass(value), state.bool_value_selector, "i8@0:4"));
        if (!read) return;
        proper = read(value, state.bool_value_selector);
    }

    // The game's initializer rebuilds the modifier keys from the caller's player/monster sets.
    std::array<ObjcId, 2> sets{};
    auto modifiers = hold(nullptr);
    if (generator.modifiers) {
        const auto get_set = typed_imp<CombatFn>(combat_method(
            api, api.object_getClass(generator.modifiers.get()), state.object_for_key, combat_encoding));
        const auto player_key = state.objects.string_with_utf8("player");
        const auto monster_key = state.objects.string_with_utf8("monster");
        if (!get_set || !player_key || !monster_key) return;
        sets = {get_set(generator.modifiers.get(), state.object_for_key, player_key),
                get_set(generator.modifiers.get(), state.object_for_key, monster_key)};
        modifiers = hold(array(state.array_receiver, state.array_selector));
        if (!modifiers) return;
    }
    swap_combat_object(live.generator, state.encounter_modifiers_offset, modifiers);
    try {
        for (const auto set : sets)
            if (set) rebuild(live.generator, state.rebuild_selector, set);
    } catch (...) {
        swap_combat_object(live.generator, state.encounter_modifiers_offset, modifiers);
        throw;
    }

    swap_combat_object(live.generator, state.dictionary_offset, dictionary);
    swap_combat_object(combat, state.enemy_name_offset, name);
    auto* proper_storage = reinterpret_cast<unsigned char*>(combat) + state.proper_name_offset;
    std::memcpy(proper_storage, &proper, sizeof(proper));
    // reportTextFromOutcome:state: builds these from the active dictionary for each report.
    auto player = hold(nullptr);
    auto monster = hold(nullptr);
    swap_combat_object(live.generator, state.player_content_offset, player);
    swap_combat_object(live.generator, state.monster_content_offset, monster);
    generator.mode = mode;
    generator.shadow.reset();
}

void refresh_combat(void* context, LocaleMode mode) noexcept {
    auto& state = *static_cast<PunctuationHookState::State*>(context);
    const auto call = state.gate->enter();
    if (!call.extension_enabled() || !state.tracking_combat.load(std::memory_order_acquire)) return;
    try {
        std::lock_guard lock{state.live_combat_mutex};
        std::vector<ObjcId> combats;
        combats.reserve(state.live_combat.size());
        for (const auto& entry : state.live_combat) combats.push_back(entry.first);
        for (const auto combat : combats) {
            const auto found = state.live_combat.find(combat);
            if (found == state.live_combat.end()) continue;
            const auto& live = found->second;
            const auto generator = state.live_generators.find(live.generator);
            if (generator == state.live_generators.end() || generator->second.mode == mode) continue;
            const OwnedCombatObject retained{state.objects.retain(combat), ReleaseCombatObject{&state.objects}};
            if (!retained || state.api.object_getIvar(combat, state.text_generator) != live.generator) continue;
            try {
                reload_combat(state, combat, live, generator->second, mode);
            } catch (...) {
            }
        }
    } catch (...) {
    }
}

ObjcId combat_init_hook(ObjcId self, Selector command, ObjcId dictionary) noexcept {
    const auto state = hook_state.acquire();
    const auto original = state && state->combat_init ? state->combat_init_original.wait()
                                                       : combat_init_fallback.load();
    if (!original) return nullptr;
    ObjcId result{};
    try {
        if (!state) return typed_imp<CombatFn>(original)(self, command, dictionary);
        const auto call = state->gate->enter();
        result = typed_imp<CombatFn>(original)(self, command, dictionary);
        if (!result || !call.extension_enabled() || !state->tracking_combat.load(std::memory_order_acquire))
            return result;
        const auto generator = state->api.object_getIvar(result, state->text_generator);
        const auto ref = state->api.object_getIvar(result, state->enemy_ref);
        const auto* name = ref ? state->objects.utf8_string(ref) : nullptr;
        std::lock_guard lock{state->live_combat_mutex};
        if (name && *name && state->live_generators.contains(generator)) {
            state->live_combat.insert_or_assign(result, LiveCombat{generator, std::string{"FightScenes/"} + name + ".json"});
        }
    } catch (...) {
    }
    return result;
}

ObjcId generator_init_hook(ObjcId self, Selector command, ObjcId dictionary, ObjcId modifiers) noexcept {
    const auto state = hook_state.acquire();
    const auto original = state && state->generator_init ? state->generator_init_original.wait()
                                                          : generator_init_fallback.load();
    if (!original) return nullptr;
    ObjcId result{};
    try {
        if (!state) return typed_imp<TwoObjectsFn>(original)(self, command, dictionary, modifiers);
        const auto call = state->gate->enter();
        const auto mode = state->locale_state->mode();
        result = typed_imp<TwoObjectsFn>(original)(self, command, dictionary, modifiers);
        if (!result || !call.extension_enabled() || !state->tracking_combat.load(std::memory_order_acquire))
            return result;
        OwnedCombatObject retained{state->objects.retain(modifiers), ReleaseCombatObject{&state->objects}};
        if (modifiers && !retained) return result;
        std::lock_guard lock{state->live_combat_mutex};
        state->live_generators.insert_or_assign(result, LiveCombatGenerator{std::move(retained), mode});
    } catch (...) {
    }
    return result;
}

void combat_dealloc(ObjcId self, Selector command) noexcept {
    if (const auto state = hook_state.acquire()) {
        OwnedCombatObject shadow{};
        std::lock_guard lock{state->live_combat_mutex};
        if (const auto removed = state->live_combat.extract(self)) {
            const auto generator = state->live_generators.find(removed.mapped().generator);
            if (generator != state->live_generators.end()) shadow = std::move(generator->second.shadow);
        }
    }
    combat_cleanup.forward(self, command);
}

void generator_dealloc(ObjcId self, Selector command) noexcept {
    if (const auto state = hook_state.acquire()) {
        // A modifier set can release game objects. Remove the entry before releasing it.
        decltype(state->live_generators)::node_type removed;
        {
            std::lock_guard lock{state->live_combat_mutex};
            removed = state->live_generators.extract(self);
            if (removed) {
                std::erase_if(state->live_combat, [self](const auto& entry) {
                    return entry.second.generator == self;
                });
            }
        }
    }
    generator_cleanup.forward(self, command);
}

void prepare_combat_tracking(PunctuationHookState::State& state, RuntimeBridge& bridge,
                             ObjcClass generator) {
    const auto& api = state.api;
    if (!state.locale_state || !state.pronoun_method || !api.class_getSuperclass) return;
    const auto combat = api.objc_getClass("Combat");
    const auto resource_class = api.objc_getClass("NSDictionary");
    const auto array_class = api.objc_getClass("NSMutableArray");
    const auto load = bridge.selector("dictionaryWithResource:ofType:");
    const auto array = bridge.selector("array");
    const auto rebuild = bridge.selector("getAttackDefendModsFromDictionary:");
    const auto bool_value = bridge.selector("boolValue");
    const auto own_method = [&](ObjcClass cls, const char* name, std::string_view type) -> ObjcMethod {
        const auto selector = bridge.selector(name);
        if (!combat_method(api, cls, selector, type)) return nullptr;
        const auto method = api.class_getInstanceMethod(cls, selector);
        const auto parent = api.class_getSuperclass(cls);
        return !parent || method != api.class_getInstanceMethod(parent, selector) ? method : nullptr;
    };
    const auto combat_init = own_method(combat, "initWithDictionary:", combat_encoding);
    const auto generator_init = own_method(generator, "initWithEnemyDictionary:modifierSet:", two_objects_encoding);
    if (!combat_init || !generator_init || !resource_class || !array_class || !bool_value ||
        !combat_method(api, api.object_getClass(reinterpret_cast<ObjcId>(resource_class)), load, two_objects_encoding) ||
        !combat_method(api, api.object_getClass(reinterpret_cast<ObjcId>(array_class)), array, "@8@0:4") ||
        !combat_method(api, generator, rebuild, append_encoding)) return;

    const auto object_ivar = [&](ObjcClass cls, const char* name) -> ObjcIvar {
        const auto ivar = bridge.validated_ivar(cls, name);
        const auto* encoding = ivar ? api.ivar_getTypeEncoding(ivar) : nullptr;
        return encoding && *encoding == '@' ? ivar : nullptr;
    };
    const auto ref = object_ivar(combat, "_enemyRef");
    const auto text = object_ivar(combat, "_textGenerator");
    const auto name = object_ivar(combat, "_enemyName");
    const auto proper = bridge.validated_ivar(combat, "_enemyNameIsProperNoun");
    const auto modifiers = object_ivar(generator, "_encounterModifierSet");
    const auto player = object_ivar(generator, "_playerContent");
    const auto monster = object_ivar(generator, "_monsterContent");
    if (!ref || !text || !name || !proper || !modifiers || !player || !monster ||
        !encoding_equals(api.ivar_getTypeEncoding(proper), "i")) return;

    state.combat_class = combat;
    state.generator_class = generator;
    state.combat_init = combat_init;
    state.generator_init = generator_init;
    state.enemy_ref = ref;
    state.text_generator = text;
    state.enemy_name_offset = api.ivar_getOffset(name);
    state.proper_name_offset = api.ivar_getOffset(proper);
    state.dictionary_offset = api.ivar_getOffset(state.enemy_dictionary);
    state.encounter_modifiers_offset = api.ivar_getOffset(modifiers);
    state.player_content_offset = api.ivar_getOffset(player);
    state.monster_content_offset = api.ivar_getOffset(monster);
    state.resource_receiver = reinterpret_cast<ObjcId>(resource_class);
    state.array_receiver = reinterpret_cast<ObjcId>(array_class);
    state.resource_selector = load;
    state.array_selector = array;
    state.rebuild_selector = rebuild;
    state.bool_value_selector = bool_value;

    auto content = api.objc_getClass("TextGenContent");
    if (!content) content = api.objc_getClass("CombatTextContent");
    const auto random = own_method(content, "getRandom", "@8@0:4");
    const auto report = own_method(generator, "reportTextFromOutcome:state:", report_encoding);
    if (!random || !report) return;
    state.generator_init_selector = bridge.selector("initWithEnemyDictionary:modifierSet:");
    state.state_init_selector = bridge.selector("initWithDictionary:");
    state.snapshot_selector = bridge.selector("dictionaryOfData");
    state.path_selector = bridge.selector("path");
    state.count_selector = bridge.selector("count");
    state.index_selector = bridge.selector("contentAtIndex:");
    if (!state.generator_init_selector || !state.state_init_selector || !state.snapshot_selector ||
        !state.count_selector || !combat_method(api, content, state.path_selector, "@8@0:4") ||
        !combat_method(api, content, array, "@8@0:4") ||
        !combat_method(api, content, state.index_selector, index_encoding)) return;
    state.random_method = random;
    state.report_method = report;
}

}

bool repair_chinese_boundaries_utf8(
    std::string_view input, std::string& output, const PunctuationRules& rules,
    bool apply_punctuation_rules) {
    if (!apply_punctuation_rules) return repair_chinese_boundaries_impl(input, output, rules, nullptr);
    const CompiledPunctuationTable table(rules);
    return repair_chinese_boundaries_impl(input, output, rules, &table);
}

CompiledPunctuationRules::CompiledPunctuationRules(PunctuationRules rules) {
    static const auto defaults = std::make_shared<State>(compiled_punctuation_rules());
    const auto& standard = defaults->rules;
    if (rules.enabled == standard.enabled && rules.max_passes == standard.max_passes &&
        rules.cjk_only == standard.cjk_only &&
        rules.ignore_spaces_between == standard.ignore_spaces_between &&
        rules.repeat_until_stable == standard.repeat_until_stable &&
        rules.remove_cjk_interword_spaces == standard.remove_cjk_interword_spaces &&
        std::ranges::equal(rules.replacements, standard.replacements,
            [](const PunctuationReplacement& left, const PunctuationReplacement& right) {
                return left.from == right.from && left.to == right.to;
            })) {
        state_ = defaults;
    } else {
        state_ = std::make_shared<State>(std::move(rules));
    }
}

const PunctuationRules& CompiledPunctuationRules::rules() const noexcept {
    return state_->rules;
}

bool CompiledPunctuationRules::repair(std::string_view input, std::string& output,
                                      bool validated) const {
    return repair(input, output, validated, nullptr);
}

bool CompiledPunctuationRules::repair(std::string_view input, std::string& output,
                                      bool validated, bool* invalid_utf8) const {
    if (invalid_utf8) *invalid_utf8 = false;
    return repair_chinese_boundaries_impl(input, output, state_->rules, &state_->table,
                                          validated, invalid_utf8);
}

namespace {

std::uint32_t bmp_at(std::string_view input, std::size_t start) noexcept {
    const auto lead = static_cast<unsigned char>(input[start]);
    if (lead < 0x80) return lead;
    if (lead >= 0xf0 || input.size() - start < (lead < 0xe0 ? 2u : 3u)) return 0;
    const auto second = static_cast<unsigned char>(input[start + 1]) & 0x3f;
    if (lead < 0xe0) return ((lead & 0x1f) << 6) | second;
    const auto third = static_cast<unsigned char>(input[start + 2]) & 0x3f;
    return ((lead & 0xf) << 12) | (second << 6) | third;
}

bool cjk_context_at(std::string_view input, std::size_t index) noexcept {
    const auto lead = static_cast<unsigned char>(input[index]);
    if (lead < 0xe2 || lead > 0xef) return false;
    const auto value = bmp_at(input, index);
    return (value >= 0x2e80 && value <= 0x9fff) ||
        (value >= 0xf900 && value <= 0xfaff) || (value >= 0xff00 && value <= 0xffef);
}

std::size_t interword_seam(std::string_view input,
                           const CompiledPunctuationTable* table) noexcept {
    std::size_t end = input.size();
    // Preserve a character of context plus the entire trailing run of marks and
    // style tags. Custom rules can consume up to eight visible codepoints.
    unsigned context = !table || table->only_punctuation ? 1u : 7u;
    while (end != 0) {
        auto start = end - 1;
        if (input[start] == '>') {
            const auto open = input.rfind('<', start);
            if (open != input.npos && open + 1 < start &&
                starts_tag(input[open + 1]) && inline_tag(input.substr(open, end - open))) {
                end = open;
                continue;
            }
            return end;
        }
        while (start != 0 && (static_cast<unsigned char>(input[start]) & 0xc0) == 0x80) --start;
        const auto value = bmp_at(input, start);
        end = start;
        if (!punctuation_space(value) && punctuation_index(value) < 0 && value != 0x2026 &&
            --context == 0) return start;
    }
    return 0;
}

bool repair_append(
    std::string_view input, std::size_t boundary, InterwordAppendCursor& cursor,
    std::string& output, const PunctuationRules& rules, const CompiledPunctuationTable* table) {
    if (boundary > input.size()) {
        cursor = {};
        return false;
    }
    const bool continuing = boundary == cursor.size;
    if (!continuing) {
        cursor = {};
        const auto prefix = input.substr(0, boundary);
        if (prefix.find('<') == input.npos) {
            cursor.scan = cursor.suffix = interword_seam(prefix, table);
            if (table && rules.cjk_only) {
                for (std::size_t end = cursor.scan; end != 0;) {
                    if (cjk_context_at(prefix, --end)) {
                        cursor.has_cjk_context = true;
                        break;
                    }
                }
            }
        }
    }
    const auto new_bytes = input.substr(continuing ? boundary : cursor.suffix);
    if (!valid_utf8(new_bytes) || new_bytes.find('\0') != new_bytes.npos) {
        cursor = {};
        return false;
    }

    auto index = cursor.scan;
    while (index < input.size()) {
        const char value = input[index];
        if (cursor.in_tag) {
            if (closes_tag(value, cursor.quote)) cursor.in_tag = false;
        } else if (value == '<') {
            if (index + 1 == input.size()) break;
            if (starts_tag(input[index + 1])) cursor.in_tag = true;
        } else if (table && !cursor.has_cjk_context && cjk_context_at(input, index)) {
            cursor.has_cjk_context = true;
        }
        ++index;
    }
    cursor.size = input.size();
    cursor.scan = index;
    if (cursor.in_tag) return false;

    std::string repaired;
    const auto suffix = input.substr(cursor.suffix);
    const bool changed = repair_chinese_boundaries_impl(
        suffix, repaired, rules, table, true, nullptr, cursor.has_cjk_context);
    if (changed) {
        cursor.suffix += interword_seam(repaired, table);
        const auto prefix = input.size() - suffix.size();
        repaired.insert(0, input.substr(0, prefix));
        cursor.size = repaired.size();
        cursor.scan = repaired.ends_with('<') ? cursor.size - 1 : cursor.size;
        output = std::move(repaired);
    } else {
        cursor.suffix += interword_seam(suffix, table);
    }
    return changed;
}

}

bool repair_chinese_interword_append_utf8(
    std::string_view input, std::size_t boundary, InterwordAppendCursor& cursor,
    std::string& output, const PunctuationRules& rules) {
    return repair_append(input, boundary, cursor, output, rules, nullptr);
}

bool repair_chinese_interword_append_utf8(
    std::string_view input, std::size_t boundary, InterwordAppendCursor& cursor,
    std::string& output, const CompiledPunctuationRules& rules) {
    return repair_append(input, boundary, cursor, output, rules.state_->rules, &rules.state_->table);
}

PunctuationHookState::PunctuationHookState(const RuntimeApi& api, bool combat_cleanup_enabled,
                                           const LocaleState* locale_state, Logger* logger,
                                           PunctuationRules rules) noexcept {
    try {
        const auto pronoun_tsv = rules.combat_pronouns_tsv;
        if (rules.replacements.empty()) rules = compiled_punctuation_rules();
        rules.combat_pronouns_tsv = {};
        state_ = std::make_shared<State>(api, locale_state, combat_cleanup_enabled, logger,
                                         std::move(rules), pronoun_tsv);
    } catch (...) {
    }
}

PunctuationHookState::PunctuationHookState(const RuntimeApi& api, bool combat_cleanup_enabled, bool static_zh,
                                           Logger* logger, PunctuationRules rules) noexcept
    : PunctuationHookState(api, combat_cleanup_enabled, nullptr, logger, std::move(rules)) {
    if (state_) state_->static_zh = static_zh;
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
        if (target_class) {
            if (state_->combat_cleanup_enabled) {
                const auto selector = bridge.selector("tidyPunctuationAndCasing:");
                const auto method = selector ? api.class_getInstanceMethod(target_class, selector) : nullptr;
                const auto implementation = method ? api.method_getImplementation(method) : nullptr;
                if (implementation && implementation != callback_imp(&punctuation_hook) &&
                    encoding_equals(api.method_getTypeEncoding(method), combat_encoding)) {
                    state_->method = method;
                }
            }
            prepare_pronoun(*state_, bridge, target_class);
            prepare_combat_tracking(*state_, bridge, target_class);
        }
        prepare_append(*state_, bridge);
        if (!state_->method && !state_->pronoun_method && !state_->append_method) {
            log_unavailable(*state_, "target_validation");
            return false;
        }

        state_->gate = &gate;
        if (!hook_state.install(state_)) {
            log_unavailable(*state_, "already_installed");
            return false;
        }
        gate.disable();
        state_->prepared = true;
        return true;
    } catch (...) {
        hook_state.clear(state_.get());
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
        const auto stage_hook = [&](ObjcMethod method, std::string_view encoding, Imp replacement,
                                    OriginalImpSlot& original, HookSlot& fallback, const char* name) {
            if (!method) return false;
            const auto checkpoint = transaction.checkpoint();
            if (const auto displaced = transaction.stage(method, encoding, replacement, original)) {
                fallback.store(displaced);
                if (state_->logger) state_->logger->write(LogSeverity::info, "%s hook staged", name);
                return true;
            }
            transaction.rollback_to(checkpoint);
            if (state_->logger) state_->logger->write(LogSeverity::warning,
                                                     "%s hook unavailable reason=stage_failed", name);
            return false;
        };
        const bool combat = stage_hook(state_->method, combat_encoding, callback_imp(&punctuation_hook),
                                        state_->original, punctuation_fallback, "combat zh punctuation");
        const bool append = stage_hook(state_->append_method, append_encoding, callback_imp(&append_hook),
                                        state_->append_original, append_fallback, "story zh append");
        const bool pronoun = stage_hook(state_->pronoun_method, combat_encoding, callback_imp(&pronoun_hook),
                                        state_->pronoun_original, pronoun_fallback, "combat zh pronoun");
        if (pronoun && state_->combat_init) {
            const auto checkpoint = transaction.checkpoint();
            if (combat_cleanup.stage(state_->api, transaction, state_->combat_class, callback_imp(&combat_dealloc)) &&
                generator_cleanup.stage(state_->api, transaction, state_->generator_class, callback_imp(&generator_dealloc)) &&
                stage_hook(state_->combat_init, combat_encoding, callback_imp(&combat_init_hook),
                           state_->combat_init_original, combat_init_fallback, "combat locale init") &&
                stage_hook(state_->generator_init, two_objects_encoding, callback_imp(&generator_init_hook),
                           state_->generator_init_original, generator_init_fallback, "combat generator locale init") &&
                state_->locale_state->register_refresh_listener(state_.get(), &refresh_combat)) {
                state_->tracking_combat.store(true, std::memory_order_release);
                const auto optional = transaction.checkpoint();
                if (state_->report_method &&
                    (!stage_hook(state_->random_method, "@8@0:4", callback_imp(&random_hook),
                                 state_->random_original, random_fallback, "combat random") ||
                     !stage_hook(state_->report_method, report_encoding, callback_imp(&report_hook),
                                 state_->report_original, report_fallback, "combat report"))) {
                    if (!transaction.rollback_to(optional)) return false;
                }
            } else {
                transaction.rollback_to(checkpoint);
            }
        }
        state_->stage_started = combat || append || pronoun;
        return state_->stage_started;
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
        if (state_->tracking_combat.exchange(false, std::memory_order_acq_rel))
            state_->locale_state->unregister_refresh_listener(state_.get());
        const auto repairs = state_->repairs.load(std::memory_order_relaxed);
        if (repairs != 0 && state_->logger &&
            !state_->repair_summary_logged.test_and_set(std::memory_order_relaxed)) {
            state_->logger->write(LogSeverity::info,
                                  "combat zh punctuation cleanup repairs=%u",
                                  static_cast<unsigned>(repairs));
        }
        if (hook_state.clear(state_.get())) {
            {
                std::lock_guard lock{state_->live_combat_mutex};
                state_->live_combat.clear();
                state_->live_generators.clear();
            }
            const auto release = [&](std::atomic<ObjcId>& slot) {
                if (const auto retained = slot.exchange(nullptr, std::memory_order_acq_rel))
                    state_->objects.release(retained);
            };
            for (auto& key : state_->pronoun_key_objects) release(key);
            for (auto& value : state_->pronoun_default_objects) release(value);
            for (auto& gender : state_->pronouns)
                for (auto& value : gender) release(value.retained);
        }
    } catch (...) {
    }
}

}
