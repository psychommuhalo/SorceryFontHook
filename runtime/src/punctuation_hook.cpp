#include "sfh/punctuation_hook.h"

#include "sfh/objc_objects.h"
#include "sfh/runtime_util.h"

#include <algorithm>
#include <functional>
#include <memory_resource>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace sfh {

PunctuationRules compiled_punctuation_rules() {
    PunctuationRules rules;
    const auto add = [&](char16_t a, char16_t b, char16_t result) {
        rules.replacements.push_back({{a, b}, {result}});
    };
    constexpr std::u16string_view commas = u",、，", terminals = u".!?。！？";
    const auto wide = [](char16_t mark) {
        if (mark == u'.' || mark == u'。') return u'。';
        return mark == u'!' || mark == u'！' ? u'！' : u'？';
    };
    for (auto end : terminals)
        for (auto comma : commas) add(end, comma, u'，');
    for (auto comma : commas)
        for (auto end : terminals) add(comma, end, wide(end));
    for (std::u16string_view group : {u",，", u"、", u".。", u"!！", u"?？", u":：", u";；"}) {
        for (auto a : group) {
            for (auto b : group) {
                const bool ascii = a == b && (a == u':' || a == u';');
                add(a, b, ascii ? a : a == u'、' ? u'，' : group.back());
            }
        }
    }
    constexpr std::u16string_view emphatic = u"！？!?", stops = u"。.";
    for (auto mark : emphatic)
        for (auto stop : stops) add(mark, stop, wide(mark));
    for (auto stop : stops)
        for (auto mark : emphatic) add(stop, mark, wide(mark));
    for (const auto comma : {u'，', u','}) {
        add(comma, u'、', u'，');
        add(u'、', comma, u'，');
    }
    for (const auto mark : {u'；', u'：'}) {
        add(mark, u'。', u'。');
        add(mark, u'.', u'。');
        add(mark == u'；' ? u';' : u':', u'。', u'。');
        add(mark, u'，', u'，');
        add(u'，', mark, u'，');
    }
    rules.replacements.insert(rules.replacements.end(), {
        {u"，”。", u"。”"}, {u"，”.", u"。”"},
        {u"。”。", u"。”"}, {u"。”.", u"。”"}, {u"！”。", u"！”"}, {u"！”.", u"！”"},
        {u"？”。", u"？”"}, {u"？”.", u"？”"}, {u"？”，", u"？”"}, {u"！”，", u"！”"},
        {u"。”，", u"。”"}, {u"。””", u"。”"}, {u"””", u"”"},
        {u"——。", u"——"}, {u"—。", u"—"}});
    return rules;
}

namespace {
using Tokens = std::pmr::vector<std::uint32_t>;
using Cursor = InterwordAppendCursor;
constexpr auto first_markup = 0x110000u;

struct CompiledPunctuationTable {
    // A surrogate is unavailable as a replacement, so it can mark a prefix
    // that needs the ordered matcher. Once marked, keep all later pairs in rule order.
    static constexpr char16_t ordered = 0xd800;
    char16_t pairs[16][16]{};
    bool valid{true};
    bool shrinking{true};
    bool only_punctuation{true};
    std::unordered_map<char16_t, std::vector<const PunctuationReplacement*>> extensions;

    explicit CompiledPunctuationTable(const PunctuationRules& rules) {
        const auto valid_bmp = [](std::u16string_view text) {
            return text.size() <= 8 && std::ranges::none_of(text, [](char16_t value) {
                return !value || (value >= 0xd800 && value <= 0xdfff);
            });
        };
        for (const auto& rule : rules.replacements) {
            if (rule.from.size() < 2 || rule.to.empty() || rule.to.size() > rule.from.size() ||
                !valid_bmp(rule.from) || !valid_bmp(rule.to)) {
                valid = false;
                return;
            }
            shrinking &= rule.to.size() < rule.from.size();
            only_punctuation &= std::ranges::all_of(rule.from, Cursor::punctuation);
            const auto a = Cursor::marks.find(rule.from[0]);
            const auto b = Cursor::marks.find(rule.from[1]);
            if (a != Cursor::marks.npos && b != Cursor::marks.npos) {
                auto& pair = pairs[a][b];
                if (!pair) pair = rule.from.size() == 2 && rule.to.size() == 1 ? rule.to[0] : ordered;
                if (pair != ordered) continue;
            }
            extensions[rule.from.front()].push_back(&rule);
        }
    }
};

bool inline_token(std::uint32_t token) noexcept {
    return token >= first_markup && (token & 1u) == 0;
}

bool space_neighbor(std::uint32_t cp) noexcept {
    constexpr std::u32string_view neighbors = U"。！？，、；：“”‘’（）《》【】—…";
    return (cp >= 0x3400 && cp <= 0x4dbf) || (cp >= 0x4e00 && cp <= 0x9fff) ||
        (cp >= 0xf900 && cp <= 0xfaff) || neighbors.find(cp) != neighbors.npos;
}

std::u16string_view match(const Tokens& text, std::size_t start, std::size_t& end,
                          const CompiledPunctuationTable& table, bool ignore_spaces) {
    const auto skip = [&](std::size_t pos, bool cross_tags) {
        while (pos < text.size() && ((ignore_spaces && Cursor::punctuation_space(text[pos])) ||
                                     (cross_tags && inline_token(text[pos])))) ++pos;
        return pos;
    };
    const auto first = Cursor::marks.find(text[start]);
    // Ellipses can cross style tags, but have no slot in the pair table.
    if (first == Cursor::marks.npos && table.only_punctuation && text[start] != 0x2026) return {};
    if (first != Cursor::marks.npos) {
        const auto next = skip(start + 1, true);
        if (next == text.size()) return {};
        const auto second = Cursor::marks.find(text[next]);
        if (second != Cursor::marks.npos) {
            const auto& pair = table.pairs[first][second];
            if (!pair) return {};
            if (pair != table.ordered) {
                end = next + 1;
                return {&pair, 1};
            }
        }
    }
    if (text[start] > 0xffff) return {};
    const auto bucket = table.extensions.find(static_cast<char16_t>(text[start]));
    if (bucket == table.extensions.end()) return {};
    for (const auto* rule : bucket->second) {
        const bool cross_tags = std::ranges::all_of(rule->from, Cursor::punctuation);
        end = start + 1;
        std::size_t part = 1;
        for (; part < rule->from.size(); ++part) {
            end = skip(end, cross_tags);
            if (end == text.size() || text[end] != rule->from[part]) break;
            ++end;
        }
        if (part == rule->from.size()) return rule->to;
    }
    return {};
}

bool repair_chinese_boundaries_impl(std::string_view input, std::string& output,
                                    const PunctuationRules& rules, const CompiledPunctuationTable* table,
                                    bool validated = false, bool* invalid_utf8 = nullptr, bool has_cjk = false) {
    if (!rules.enabled || !rules.max_passes || rules.max_passes > 64 ||
        (table ? !table->valid || (!rules.remove_cjk_interword_spaces && rules.replacements.empty())
               : !rules.remove_cjk_interword_spaces || input.find_first_of(" \t") == input.npos)) {
        if (invalid_utf8 && !validated) *invalid_utf8 = !valid_utf8(input);
        return false;
    }
    if ((!validated && !valid_utf8(input)) || input.find('\0') != input.npos) {
        if (invalid_utf8) *invalid_utf8 = true;
        return false;
    }
    // Each tag consumes at least three bytes. Short inputs keep both vectors on this call's stack.
    constexpr std::size_t short_text = 512;
    constexpr auto capacity = short_text * sizeof(std::uint32_t) + short_text / 3 * sizeof(std::string_view);
    alignas(std::max_align_t) std::byte local[capacity];
    std::pmr::monotonic_buffer_resource scratch{local, sizeof(local)};
    Tokens text{&scratch};
    std::pmr::vector<std::string_view> tags{&scratch};
    text.reserve(input.size());
    if (input.size() <= short_text && input.find('<') != input.npos) tags.reserve(input.size() / 3);
    for (std::size_t i = 0; i < input.size();) {
        const auto lead = static_cast<unsigned char>(input[i]);
        if (lead == '<' && i + 1 < input.size() && Cursor::starts_tag(input[i + 1])) {
            Cursor tag_scan;
            auto end = i + 1;
            while (end < input.size() && !tag_scan.closes_tag(input[end])) ++end;
            if (end == input.size()) return false;
            const auto tag = input.substr(i, end + 1 - i);
            text.push_back(first_markup + 2u * static_cast<unsigned>(tags.size()) + !Cursor::inline_tag(tag));
            tags.push_back(tag);
            i = end + 1;
        } else if (lead < 0x80) {
            text.push_back(lead);
            ++i;
        } else {
            const auto length = lead < 0xe0 ? 2u : lead < 0xf0 ? 3u : 4u;
            if (length > input.size() - i) return false;
            std::uint32_t value = lead & (0x7fu >> length);
            for (unsigned j = 1; j < length; ++j) value = (value << 6) | (input[i + j] & 0x3fu);
            text.push_back(value);
            i += length;
        }
    }
    if (rules.cjk_only && !has_cjk && !std::ranges::any_of(text, Cursor::cjk_context)) return false;

    bool changed = false;
    if (rules.remove_cjk_interword_spaces && input.find_first_of(" \t") != input.npos) {
        std::size_t written{};
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == ' ' || text[i] == '\t') {
                // The spacing-only API also consumes tab-delimited separators.
                auto end = i + 1;
                if (!table && text[i] == ' ' && end < text.size() && text[end] == '\t') ++end;
                // Skip only style tokens. A second visible space preserves the whole gap.
                auto left = written, right = end;
                while (left && inline_token(text[left - 1])) --left;
                while (right < text.size() && inline_token(text[right])) ++right;
                if (left && right < text.size() && space_neighbor(text[left - 1]) && space_neighbor(text[right])) {
                    i = end - 1;
                    continue;
                }
            }
            text[written++] = text[i];
        }
        changed = written != text.size();
        text.resize(written);
    }

    std::vector<Tokens> seen;
    for (unsigned pass = 0; table && pass < rules.max_passes; ++pass) {
        if (!table->shrinking && rules.repeat_until_stable) seen.push_back(text);
        std::size_t written{};
        bool matched{};
        for (std::size_t i = 0; i < text.size();) {
            std::size_t end{};
            auto replacement = match(text, i, end, *table, rules.ignore_spaces_between);
            if (replacement.empty()) {
                text[written++] = text[i++];
                continue;
            }
            matched = true;
            // Anchor the replacement at the first mark and keep intervening tags in place.
            for (; i < end; ++i) {
                if (text[i] >= first_markup) text[written++] = text[i];
                else if (!replacement.empty()) {
                    text[written++] = replacement.front();
                    replacement.remove_prefix(1);
                }
            }
        }
        if (!matched) break;
        changed = true;
        text.resize(written);
        if (!rules.repeat_until_stable) break;
        if (pass + 1 == rules.max_passes || std::ranges::find(seen, text) != seen.end()) return false;
    }
    if (!changed) return false;
    // Tags still refer to the input, which may be the caller's output string.
    const std::less<const char*> before;
    const bool overlaps = !tags.empty() && before(input.data(), output.data() + output.size()) &&
        before(output.data(), input.data() + input.size());
    std::string tagged;
    auto& result = overlaps ? tagged : output;
    result.clear();
    result.reserve(input.size());
    for (auto value : text) {
        if (value >= first_markup) result += tags[(value - first_markup) / 2];
        else append_utf8(value, result);
    }
    if (overlaps) output = std::move(tagged);
    return true;
}

bool repair_append(
    std::string_view input, std::size_t boundary, InterwordAppendCursor& cursor,
    std::string& output, const PunctuationRules& rules, const CompiledPunctuationTable* table) {
    const auto context = !table || table->only_punctuation ? 1u : 7u;
    if (!cursor.advance(input, boundary, context, table && rules.cjk_only)) return false;

    std::string repaired;
    const auto suffix = input.substr(cursor.suffix);
    const bool changed = repair_chinese_boundaries_impl(
        suffix, repaired, rules, table, true, nullptr, cursor.has_cjk_context);
    cursor.suffix += Cursor::interword_seam(changed ? std::string_view{repaired} : suffix, context);
    if (changed) {
        repaired.insert(0, input.substr(0, input.size() - suffix.size()));
        cursor.size = repaired.size();
        cursor.scan = repaired.ends_with('<') ? cursor.size - 1 : cursor.size;
        output = std::move(repaired);
    }
    return changed;
}

}

struct CompiledPunctuationRules::State {
    explicit State(PunctuationRules value) : rules(std::move(value)), table(rules) {}
    const PunctuationRules rules;
    const CompiledPunctuationTable table;
};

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
    const bool same = rules.enabled == standard.enabled && rules.max_passes == standard.max_passes &&
        rules.cjk_only == standard.cjk_only &&
        rules.ignore_spaces_between == standard.ignore_spaces_between &&
        rules.repeat_until_stable == standard.repeat_until_stable &&
        rules.remove_cjk_interword_spaces == standard.remove_cjk_interword_spaces &&
        std::ranges::equal(rules.replacements, standard.replacements,
            [](const PunctuationReplacement& left, const PunctuationReplacement& right) {
                return left.from == right.from && left.to == right.to;
            });
    state_ = same ? defaults : std::make_shared<State>(std::move(rules));
}

const PunctuationRules& CompiledPunctuationRules::rules() const noexcept {
    return state_->rules;
}

bool CompiledPunctuationRules::repair(std::string_view input, std::string& output,
                                      bool validated, bool* invalid_utf8) const {
    if (invalid_utf8) *invalid_utf8 = false;
    return repair_chinese_boundaries_impl(input, output, state_->rules, &state_->table,
                                          validated, invalid_utf8);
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

struct PunctuationHookState::State {
    State(const RuntimeApi& runtime, bool cleanup, const LocaleState* language, Logger* log, PunctuationRules rules)
        : api(runtime), combat_cleanup_enabled(cleanup), locale(language), logger(log), punctuation(std::move(rules)) {}

    bool is_zh() const noexcept { return locale ? locale->mode() == LocaleMode::zh : static_zh; }
    void warn_fallback(const char* reason) noexcept {
        if (logger && !fallback.test_and_set())
            logger->write(LogSeverity::warning, "combat zh punctuation hook fallback reason=%s", reason);
    }
    bool unavailable(const char* reason) noexcept {
        if (logger && !warned.test_and_set())
            logger->write(LogSeverity::warning, "combat zh punctuation hook unavailable reason=%s", reason);
        return false;
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    bool combat_cleanup_enabled;
    const LocaleState* locale;
    bool static_zh{};
    Logger* logger;
    CompiledPunctuationRules punctuation;
    HookGate* gate{};
    ObjcMethod tidy{}, append{};
    OriginalImpSlot tidy_original, append_original;
    std::atomic_uint32_t repairs{};
    std::atomic_flag warned{}, fallback{};
    bool staged{};
};

namespace {
using State = PunctuationHookState::State;
HookStateSlot<State> hook_state;
HookSlot tidy_fallback, append_fallback;
std::mutex hook_install_mutex;
constexpr std::string_view tidy_encoding = "@12@0:4@8", append_encoding = "v12@0:4@8";

ObjcId punctuation_hook(ObjcId self, Selector command, ObjcId value) noexcept {
    thread_local bool busy{};
    const auto state = hook_state.acquire();
    const auto call = state && state->tidy ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = typed_imp<ObjcId (*)(ObjcId, Selector, ObjcId)>(
        call ? state->tidy_original.wait() : tidy_fallback.load());
    if (!original) {
        if (call) state->warn_fallback("original_missing");
        return nullptr;
    }
    ReentrancyGuard guard{busy};
    ObjcId result{};
    try {
        result = original(self, command, value);
        if (!result || !call || !call->extension_enabled() || guard.previous || !state->is_zh()) return result;
        const auto* text = state->objects.utf8_string(result);
        std::string repaired;
        bool invalid{};
        if (!text) state->warn_fallback("utf8_unavailable");
        else if (state->punctuation.repair(text, repaired, false, &invalid)) {
            if (const auto replacement = state->objects.string_with_utf8(repaired.c_str())) {
                ++state->repairs;
                return replacement;
            }
            state->warn_fallback("replacement_unavailable");
        } else if (invalid) state->warn_fallback("invalid_utf8");
    } catch (...) {
        if (result) state->warn_fallback("exception");
    }
    return result;
}

void append_hook(ObjcId self, Selector command, ObjcId text) noexcept {
    thread_local bool busy{};
    thread_local struct {
        const State* state{};
        ObjcId chunk{}, backing{};
        InterwordAppendCursor cursor;
    } tail;
    const auto state = hook_state.acquire();
    const auto call = state && state->append ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = typed_imp<void (*)(ObjcId, Selector, ObjcId)>(
        call ? state->append_original.wait() : append_fallback.load());
    if (!original) return;
    if (!call || !call->extension_enabled() || busy || !self || !text || !state->is_zh() ||
        !state->punctuation.rules().enabled) {
        tail = {};
        return original(self, command, text);
    }
    ReentrancyGuard guard{busy};
    original(self, command, text);
    try {
        const auto backing = detail::objc_send(state->api, self, "currentEvaluatedString", "@8@0:4");
        const auto fragment = state->objects.utf8_string(text);
        const auto bytes = state->objects.utf8_string(backing);
        const std::string_view value = bytes ? bytes : "";
        const std::string_view appended = fragment ? fragment : "";
        const auto boundary = fragment && value.ends_with(appended) ? value.size() - appended.size() : 0;
        if (!boundary || tail.state != state.get() || tail.chunk != self || tail.backing != backing)
            tail = {state.get(), self, backing, {}};
        std::string repaired;
        if (!repair_chinese_interword_append_utf8(value, boundary, tail.cursor, repaired, state->punctuation)) return;
        const auto replacement = state->objects.string_with_utf8(repaired.c_str());
        if (!replacement || !state->objects.set_string(backing, replacement)) tail = {};
    } catch (...) {
        tail = {};
        state->warn_fallback("exception");
    }
}
}

PunctuationHookState::PunctuationHookState(const RuntimeApi& api, bool combat_cleanup_enabled,
                                           const LocaleState* locale_state, Logger* logger,
                                           PunctuationRules rules) noexcept {
    try {
        if (rules.replacements.empty()) rules.replacements = compiled_punctuation_rules().replacements;
        rules.combat_pronouns_tsv = {};
        state_ = std::make_shared<State>(api, combat_cleanup_enabled, locale_state, logger, std::move(rules));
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
        if (state_->gate) return false;
        const auto& api = state_->api;
        if ((!state_->locale && !state_->static_zh) || !api.objc_getClass || !api.sel_registerName ||
            !api.class_getInstanceMethod || !api.method_getImplementation || !api.method_getTypeEncoding ||
            !api.method_setImplementation || !api.object_getClass || !api.objc_msg_lookup) {
            return state_->unavailable("runtime_or_locale");
        }
        const auto target = [&](const char* cls, Selector sel, std::string_view encoding, Imp hook) {
            const auto method = bridge.instance_method(cls, sel);
            const auto imp = method ? api.method_getImplementation(method) : nullptr;
            if (!imp || imp == hook) return ObjcMethod{};
            return encoding_equals(api.method_getTypeEncoding(method), encoding) ? method : nullptr;
        };
        if (state_->combat_cleanup_enabled)
            state_->tidy = target("CombatTextGenerator", bridge.selector("tidyPunctuationAndCasing:"),
                                  tidy_encoding, callback_imp(&punctuation_hook));
        const auto append = bridge.selector("appendString:");
        const auto parent = bridge.superclass(api.objc_getClass("INKStoryChunk"));
        const auto method = target("INKStoryChunk", append, append_encoding, callback_imp(&append_hook));
        if (method && api.class_getSuperclass && (!parent || method != api.class_getInstanceMethod(parent, append)) &&
            target("INKStoryChunk", bridge.selector("currentEvaluatedString"), "@8@0:4", nullptr))
            state_->append = method;
        if (!state_->tidy && !state_->append) return state_->unavailable("target_validation");
        state_->gate = &gate;
        if (!hook_state.install(state_)) return state_->unavailable("already_installed");
        gate.disable();
        return true;
    } catch (...) {
        return state_->unavailable("exception");
    }
}

bool PunctuationHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!hook_state.holds(state_.get()) || state_->staged) return false;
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
        const bool tidy = stage_hook(state_->tidy, tidy_encoding, callback_imp(&punctuation_hook),
                                     state_->tidy_original, tidy_fallback, "combat zh punctuation");
        const bool append = stage_hook(state_->append, append_encoding, callback_imp(&append_hook),
                                       state_->append_original, append_fallback, "story zh append");
        state_->staged = tidy || append;
        return state_->staged;
    } catch (...) {
        return state_->unavailable("stage_exception");
    }
}

void PunctuationHookState::retire_after_rollback() noexcept {
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_ || !hook_state.clear(state_.get())) return;
        const auto repairs = state_->repairs.load(std::memory_order_relaxed);
        if (repairs && state_->logger)
            state_->logger->write(LogSeverity::info, "combat zh punctuation cleanup repairs=%u",
                                  static_cast<unsigned>(repairs));
    } catch (...) {
    }
}

}
