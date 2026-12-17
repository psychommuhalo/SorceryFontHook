#include "sfh/punctuation_hook.h"

#include "sfh/objc_objects.h"
#include "sfh/utf8.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sfh {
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

constexpr std::array pronoun_strings{
    "它", "它的", "他", "他的", "她", "她的", "它们", "它们的", "gender"};

}

struct CompiledPunctuationRules::State {
    explicit State(PunctuationRules value) : rules(std::move(value)), table(rules) {}
    const PunctuationRules rules;
    const CompiledPunctuationTable table;
};

struct PunctuationHookState::State {
    State(const RuntimeApi& api_value, const LocaleState* locale_state_value,
          bool static_zh_value, Logger* logger_value, PunctuationRules rules_value)
        : api(api_value), locale_state(locale_state_value), static_zh(static_zh_value),
          logger(logger_value), punctuation(std::move(rules_value)) {}

    bool is_zh() const noexcept {
        return locale_state ? locale_state->mode() == LocaleMode::zh : static_zh;
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    const LocaleState* locale_state{};
    bool static_zh{};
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
    mutable std::array<std::atomic<ObjcId>, pronoun_strings.size()> pronouns{};
    mutable std::atomic<ObjcMethod> dictionary_method{};
    mutable std::atomic<ObjcClass> dictionary_class{};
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
constexpr std::string_view append_encoding{"v12@0:4@8"};

using CombatFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using AppendFn = void (*)(ObjcId, Selector, ObjcId);
using CurrentStringFn = ObjcId (*)(ObjcId, Selector);

HookStateSlot<PunctuationHookState::State> hook_state;
// A captured replacement IMP can be invoked after rollback.  Retain its
// original delegate independently of the gate so this path remains valid
// after the gate's stack owner and the active state have gone away.
std::atomic<std::shared_ptr<PunctuationHookState::State>> retired_hook_state;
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

bool is_cjk_ideograph(std::uint32_t value) noexcept {
    return (value >= 0x3400 && value <= 0x4dbf) ||
        (value >= 0x4e00 && value <= 0x9fff) ||
        (value >= 0xf900 && value <= 0xfaff);
}

bool cjk_ideograph_at(std::string_view input, std::size_t index) noexcept {
    if (input.size() - index < 3) return false;
    const auto a = static_cast<unsigned char>(input[index]);
    const auto b = static_cast<unsigned char>(input[index + 1]);
    const auto c = static_cast<unsigned char>(input[index + 2]);
    if (a < 0xe3 || a > 0xef || (b & 0xc0) != 0x80 || (c & 0xc0) != 0x80) return false;
    return is_cjk_ideograph(((a & 0x0f) << 12) | ((b & 0x3f) << 6) | (c & 0x3f));
}

bool remove_cjk_spaces(std::string_view input, std::string& output) {
    auto space = input.find_first_of(" \t");
    std::size_t kept = 0;
    std::string result;
    while (space != std::string_view::npos) {
        auto end = input.find_first_not_of(" \t", space);
        if (end == std::string_view::npos) break;
        if (space >= 3 && cjk_ideograph_at(input, space - 3) && cjk_ideograph_at(input, end)) {
            if (kept == 0) result.reserve(input.size());
            result.append(input.substr(kept, space - kept));
            kept = end;
        }
        space = input.find_first_of(" \t", end);
    }
    if (kept == 0) return false;
    result.append(input.substr(kept));
    output = std::move(result);
    return true;
}

constexpr std::uint32_t first_markup = 0x110000;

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
                             const PunctuationRules& rules, const CompiledPunctuationTable& table,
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
            if constexpr (!Markup) {
                if ((first == ' ' || first == '\t') && rules.remove_cjk_interword_spaces &&
                    size != 0 && is_cjk_ideograph(source[size - 1])) {
                    auto following = i;
                    while (following < input.size() &&
                           (input[following] == ' ' || input[following] == '\t')) ++following;
                    if (cjk_ideograph_at(input, following)) {
                        i = following;
                        changed_any = true;
                        continue;
                    }
                }
            }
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
                if (cross_tags && value[index] >= first_markup && (value[index] & 1u) == 0) {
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

    if (Markup && rules.remove_cjk_interword_spaces && size >= 3) {
        std::size_t written{};
        for (std::size_t index{}; index < size;) {
            if ((source[index] == ' ' || source[index] == '\t') &&
                written != 0 && is_cjk_ideograph(source[written - 1])) {
                auto end = index;
                while (end < size && (source[end] == ' ' || source[end] == '\t')) ++end;
                if (end < size && is_cjk_ideograph(source[end])) {
                    index = end;
                    changed_any = true;
                    continue;
                }
            }
            source[written++] = source[index++];
        }
        size = written;
    }

    const bool track_cycles = rules.repeat_until_stable && !table.shrinking;
    std::vector<std::vector<std::uint32_t>> seen;
    if (track_cycles) seen.emplace_back(source.begin(), source.begin() + size);
    for (std::uint32_t pass{}; pass < rules.max_passes; ++pass) {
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
    const auto markup = input.find('<');
    if (!validated && !table &&
        (!valid_utf8(input) || input.find('\0') != input.npos)) {
        if (invalid_utf8) *invalid_utf8 = true;
        return false;
    }
    if (table) {
        if (!validated && markup != input.npos &&
            (!valid_utf8(input) || input.find('\0') != input.npos)) {
            if (invalid_utf8) *invalid_utf8 = true;
            return false;
        }
        return markup == input.npos
            ? repair_plain_boundaries<false>(input, output, rules, *table, invalid_utf8, has_cjk_context)
            : repair_plain_boundaries<true>(input, output, rules, *table, invalid_utf8, has_cjk_context);
    }
    if (markup == input.npos) return remove_cjk_spaces(input, output);
    std::string result;
    bool changed = false;
    const auto append_text = [&](std::string_view text) {
        std::string repaired;
        if (remove_cjk_spaces(text, repaired)) {
            result += repaired;
            changed = true;
        } else result += text;
    };
    std::size_t start = 0;
    for (auto index = markup; index < input.size(); ++index) {
        if (input[index] != '<' || index + 1 == input.size()) continue;
        if (!starts_tag(input[index + 1])) continue;
        auto end = index + 1;
        char quote = 0;
        for (; end < input.size(); ++end) {
            if (closes_tag(input[end], quote)) break;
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
    const auto active_state = hook_state.acquire();
    const bool active = active_state && active_state->method;
    const auto retired = active ? nullptr : retired_hook_state.load(std::memory_order_acquire);
    auto* const state = active ? active_state.get() : retired.get();
    if (!state || !state->method) return nullptr;
    const auto call = active ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state->original.wait();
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
    const auto active_state = hook_state.acquire();
    const bool active = active_state && active_state->append_method;
    const auto retired = active ? nullptr : retired_hook_state.load(std::memory_order_acquire);
    auto* const state = active ? active_state.get() : retired.get();
    if (!state || !state->append_method) return;
    const auto call = active ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = typed_imp<AppendFn>(state->append_original.wait());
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

ObjcId cached_pronoun_string(const PunctuationHookState::State& state, std::size_t index) {
    auto& slot = state.pronouns[index];
    if (const auto cached = slot.load(std::memory_order_acquire)) return cached;
    const auto value = state.objects.string_with_utf8(pronoun_strings[index]);
    if (!value) return nullptr;
    if (const auto retained = state.objects.retain(value)) {
        ObjcId existing{};
        if (slot.compare_exchange_strong(existing, retained, std::memory_order_acq_rel))
            return retained;
        state.objects.release(retained);
        return existing;
    }
    return value;
}

ObjcId chinese_pronoun(const PunctuationHookState::State& state, ObjcId self, ObjcId value) {
    const auto& objects = state.objects;
    const auto* request_text = objects.utf8_string(value);
    if (!request_text) return nullptr;
    const std::string_view request{request_text};
    const bool possessive = request == "his" || request == "His";
    if (!possessive && request != "he" && request != "He") return nullptr;

    std::string_view gender;
    if (const auto dictionary = state.api.object_getIvar(self, state.enemy_dictionary)) {
        const auto cls = state.api.object_getClass(dictionary);
        ObjcMethod method{};
        if (cls && cls == state.dictionary_class.load(std::memory_order_acquire)) {
            method = state.dictionary_method.load(std::memory_order_relaxed);
        } else if (cls) {
            method = state.api.class_getInstanceMethod(cls, state.object_for_key);
            if (!method || !encoding_equals(state.api.method_getTypeEncoding(method), combat_encoding))
                return nullptr;
            ObjcMethod empty{};
            if (state.dictionary_method.compare_exchange_strong(empty, method,
                                                                 std::memory_order_relaxed)) {
                state.dictionary_class.store(cls, std::memory_order_release);
            }
        }
        const auto lookup = method ? state.api.method_getImplementation(method) : nullptr;
        const auto key = cached_pronoun_string(state, pronoun_strings.size() - 1);
        if (!lookup || !key) return nullptr;
        const auto gender_value = typed_imp<CombatFn>(lookup)(dictionary, state.object_for_key, key);
        if (const auto* text = objects.utf8_string(gender_value)) gender = text;
    }

    std::size_t pronoun = 0;
    if (gender == "male") pronoun = 2;
    else if (gender == "female") pronoun = 4;
    else if (gender == "plural") pronoun = 6;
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
        pronoun = is_female ? 4 : 2;
    }

    return cached_pronoun_string(state, pronoun + possessive);
}

ObjcId pronoun_hook(ObjcId self, Selector command, ObjcId value) noexcept {
    const auto active_state = hook_state.acquire();
    const bool active = active_state && active_state->pronoun_method;
    const auto retired = active ? nullptr : retired_hook_state.load(std::memory_order_acquire);
    auto* const state = active ? active_state.get() : retired.get();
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
    if (table) {
        std::size_t end = input.size();
        // Preserve a character of context plus the entire trailing run of marks and
        // style tags. Custom rules can consume up to eight visible codepoints.
        unsigned context = table->only_punctuation ? 1u : 7u;
        while (end != 0) {
            auto start = end - 1;
            if (input[start] == '>') {
                const auto open = input.rfind('<', start);
                if (open != input.npos && start - open <= 8 && open + 1 < start &&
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
    const auto end = input.find_last_not_of(" \t");
    if (end == input.npos) return 0;
    auto seam = end;
    while (seam != 0 && (static_cast<unsigned char>(input[seam]) & 0xc0) == 0x80) --seam;
    return seam;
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
                                           Logger* logger, PunctuationRules rules) noexcept
    : PunctuationHookState(api, enabled && static_zh, nullptr, logger, std::move(rules)) {
    if (state_) state_->static_zh = true;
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
        const auto target_method = target_class && target_selector
            ? api.class_getInstanceMethod(target_class, target_selector) : nullptr;
        const auto target_implementation = target_method
            ? api.method_getImplementation(target_method) : nullptr;
        if (target_method && target_implementation && target_implementation != callback_imp(&punctuation_hook) &&
            encoding_equals(api.method_getTypeEncoding(target_method), combat_encoding)) {
            state_->method = target_method;
            prepare_pronoun(*state_, bridge, target_class);
        }
        prepare_append(*state_, bridge);
        if (!state_->method && !state_->append_method) {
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
        const auto checkpoint = transaction.checkpoint();
        const bool staged = (!state_->method || transaction.stage(state_->method, combat_encoding,
                                                    callback_imp(&punctuation_hook), state_->original)) &&
            (!state_->append_method || transaction.stage(state_->append_method, append_encoding,
                                                callback_imp(&append_hook), state_->append_original));
        if (!staged) {
            transaction.rollback_to(checkpoint);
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
        if (hook_state.clear(state_.get())) {
            for (auto& pronoun : state_->pronouns) {
                if (const auto retained = pronoun.exchange(nullptr, std::memory_order_acq_rel))
                    state_->objects.release(retained);
            }
        }
    } catch (...) {
    }
}

}
