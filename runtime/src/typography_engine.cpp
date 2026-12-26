#include "sfh/typography_engine.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>
#include <string_view>

namespace sfh {
namespace {

constexpr uint32_t synthetic_index = (std::numeric_limits<uint32_t>::max)();
constexpr uint32_t invisible_break = 0x200B;
constexpr float sixth_em = 1.0f/6.0f;
constexpr float twelfth_em = 1.0f/12.0f;
constexpr float han_push_em = 0.02f;

constexpr bool between(uint32_t ch, uint32_t first, uint32_t last) noexcept {
    return ch >= first && ch <= last;
}

bool contains(std::u32string_view set, uint32_t ch) noexcept {
    return set.find(static_cast<char32_t>(ch)) != std::u32string_view::npos;
}

constexpr bool line_separator(uint32_t ch) noexcept {
    return ch == u'\n' || ch == u'\r' || ch == 0x2028 || ch == 0x2029;
}

bool word_space(uint32_t ch) noexcept {
    return ch == u'\t' || ch == u' ' || ch == 0x00A0 || ch == 0x3000;
}

bool digit(uint32_t ch) noexcept {
    return between(ch, '0', '9') || between(ch, 0xFF10, 0xFF19);
}

bool grouped_number(uint32_t left, JisClass separator, uint32_t right) noexcept {
    return digit(left) && digit(right) && (separator == JisClass::comma || separator == JisClass::full_stop);
}

bool cjk_text(JisClass kind) noexcept {
    return kind == JisClass::han || kind == JisClass::kana || kind == JisClass::small_kana ||
        kind == JisClass::iteration || kind == JisClass::prolonged;
}

bool close_side(JisClass kind) noexcept {
    return kind == JisClass::closing || kind == JisClass::comma || kind == JisClass::full_stop ||
        kind == JisClass::punctuation;
}

bool optical_close(JisClass kind) noexcept {
    return kind == JisClass::closing || kind == JisClass::comma || kind == JisClass::full_stop;
}

bool wide_punctuation(uint32_t ch) noexcept {
    return ch > 0x7F && !between(ch, 0xFF61, 0xFF65);
}

bool forbidden(JisClass before, uint32_t right, JisClass after, KinsokuMode mode) noexcept {
    if (before == JisClass::word_joiner || after == JisClass::word_joiner ||
        after == JisClass::combining || before == JisClass::opening ||
        close_side(after) || after == JisClass::inseparable || right == ':' || right == ';' || right == '%')
        return true;
    if (before == JisClass::prefix && (after == JisClass::latin || cjk_text(after))) return true;
    if (mode == KinsokuMode::strict) {
        return after == JisClass::middle_dot || after == JisClass::hyphen ||
            after == JisClass::iteration || after == JisClass::prolonged || after == JisClass::small_kana ||
            after == JisClass::postfix;
    }
    return false;
}

bool insert_break(uint32_t left, JisClass before, uint32_t right, JisClass after,
                  KinsokuMode mode) noexcept {
    if (left == invisible_break || right == invisible_break || word_space(left) || word_space(right) ||
        line_separator(left) || line_separator(right) || forbidden(before, right, after, mode))
        return false;
    if (cjk_text(before)) return cjk_text(after) || after == JisClass::latin ||
        after == JisClass::opening || after == JisClass::prefix || after == JisClass::middle_dot ||
        after == JisClass::hyphen || after == JisClass::postfix;
    if (cjk_text(after)) return before == JisClass::latin || close_side(before) ||
        before == JisClass::inseparable || before == JisClass::middle_dot || before == JisClass::hyphen ||
        before == JisClass::postfix;
    if (before == JisClass::latin && after == JisClass::opening) return true;
    if (before == JisClass::closing && after == JisClass::latin) return true;
    if (after == JisClass::latin && (close_side(before) || before == JisClass::inseparable))
        return wide_punctuation(left);
    return (close_side(before) || before == JisClass::inseparable) && after == JisClass::opening &&
        (wide_punctuation(left) || wide_punctuation(right));
}

RunPosition synthetic_position(uint32_t cp) noexcept {
    return {cp, synthetic_index, Glyph{cp}};
}

template<class CodeUnit>
uint32_t read_codepoint(std::span<const CodeUnit> input, size_t& offset) noexcept {
    const uint32_t high = input[offset++];
    if (between(high, 0xD800, 0xDBFF) && offset < input.size()) {
        const uint32_t low = input[offset];
        if (between(low, 0xDC00, 0xDFFF)) {
            ++offset;
            return 0x10000 + ((high - 0xD800) << 10) + (low - 0xDC00);
        }
    }
    return high;
}

template<class CodeUnit>
PlanError build_plan(const MasterFont& master, std::span<const CodeUnit> input, RunPlan& plan,
                     KinsokuMode mode, bool dynamic) noexcept {
    plan.positions.clear();
    plan.tokens.clear();
    if (input.size() > 16383) return PlanError::too_long;
    const auto fail = [&plan](PlanError error) noexcept {
        plan.positions.clear();
        plan.tokens.clear();
        return error;
    };
    try {
        const auto capacity = input.empty() ? size_t{} : input.size()*2-1;
        plan.positions.reserve(capacity);
        plan.tokens.reserve(capacity);
        const auto append = [&plan](RunPosition position, BreakToken token) {
            plan.positions.push_back(position);
            plan.tokens.push_back(static_cast<uint8_t>(token));
        };
        const auto* space = master.glyph_for(u' ');
        const auto glyphs = master.glyphs();
        const auto ligatures = master.ligatures();
        const bool has_han_ligature = std::any_of(ligatures.begin(), ligatures.end(), [](const auto& ligature) {
            return jis_class(ligature.right) == JisClass::han;
        });
        uint32_t previous_cp = 0;
        JisClass previous = JisClass::other;
        size_t spaces_end = 0;
        bool protected_spaces = false;
        for (size_t offset = 0; offset < input.size();) {
            const auto i = offset;
            const uint32_t cp = read_codepoint(input, offset);
            if (between(cp, 0xD800, 0xDFFF)) return fail(PlanError::surrogate);
            const auto kind = jis_class(cp);
            auto token = cp <= 0xFFFF ? classify_break(static_cast<char16_t>(cp)) : BreakToken::ordinary;
            if (line_separator(cp)) {
                if (!space) return fail(PlanError::missing_glyph);
                auto position = synthetic_position(cp);
                position.glyph.x_advance = space->x_advance;
                position.glyph.tail = space->tail;
                if (cp == u'\r' && offset < input.size() && input[offset] == u'\n') token = BreakToken::ordinary;
                append(position, token);
            } else {
                // Prefer a font-defined ligature over a break between its components.
                // Fonts without a Han right-hand component skip lookup for Han.
                if (!ligatures.empty() && cp != invisible_break && !word_space(cp) &&
                    (kind != JisClass::han || has_han_ligature) && !plan.positions.empty() &&
                    plan.positions.back().glyph_index != synthetic_index &&
                    !word_space(previous_cp)) {
                    if (const auto* ligature = master.ligature_for(plan.positions.back().codepoint, cp)) {
                        const auto target = master.index_for(ligature->result);
                        if (!target) return fail(PlanError::missing_glyph);
                        plan.positions.back() = {ligature->result, *target, glyphs[*target]};
                        previous_cp = cp;
                        previous = kind;
                        continue;
                    }
                }
                const bool within_number = i >= 2 && grouped_number(input[i-2], previous, cp);
                if (i != 0 && !within_number && insert_break(previous_cp, previous, cp, kind, mode))
                    append(synthetic_position(invisible_break), BreakToken::word);
                if (cp == invisible_break || word_space(cp)) {
                    if (i >= spaces_end) {
                        spaces_end = i+1;
                        bool joined = cp == 0x00A0;
                        bool explicit_space = word_space(cp);
                        while (spaces_end < input.size() &&
                               (word_space(input[spaces_end]) || input[spaces_end] == invisible_break)) {
                            joined |= input[spaces_end] == 0x00A0;
                            explicit_space |= word_space(input[spaces_end]);
                            ++spaces_end;
                        }
                        auto next = spaces_end;
                        const uint32_t next_cp = next < input.size() ? read_codepoint(input, next) : 0;
                        protected_spaces = joined || forbidden(previous, next_cp, jis_class(next_cp), mode) ||
                            (!explicit_space && i >= 2 && grouped_number(input[i-2], previous, next_cp));
                    }
                    token = protected_spaces ? BreakToken::ordinary : BreakToken::word;
                }
                if (cp == invisible_break) {
                    append(synthetic_position(cp), token);
                } else {
                    const auto index = master.index_for(cp);
                    if (!index && !dynamic) return fail(PlanError::missing_glyph);
                    append({cp, index.value_or(synthetic_index-1), index ? glyphs[*index] : Glyph{cp}}, token);
                }
            }
            previous_cp = cp;
            previous = kind;
        }
        return PlanError::none;
    } catch (...) {
        return fail(PlanError::allocation_failure);
    }
}

bool is_carrier(const RunPosition& position) noexcept {
    return position.codepoint == invisible_break && position.glyph_index == synthetic_index;
}

bool visible(const RunPosition& position) noexcept {
    return !is_carrier(position) && !word_space(position.codepoint) && !line_separator(position.codepoint) &&
        !contains(U"\u200C\u200D\u202F\u2060\uFEFF", position.codepoint);
}

float optical_side(float bearing, float cap) noexcept {
    return std::clamp(bearing, 0.0f, cap);
}

bool optical_punctuation(JisClass kind) noexcept {
    return close_side(kind) || kind == JisClass::opening || kind == JisClass::middle_dot ||
        kind == JisClass::inseparable || kind == JisClass::hyphen;
}

float punctuation_gap(const GlyphMetricsCache& a, const GlyphMetricsCache& b) noexcept {
    const bool left_punctuation = optical_punctuation(a.jis_class);
    const bool right_punctuation = optical_punctuation(b.jis_class);
    const float gap = a.rsb_em+b.lsb_em;
    if (left_punctuation && right_punctuation) return (std::max)(0.0f, gap-0.15f);
    if ((left_punctuation && b.jis_class == JisClass::han) ||
        (right_punctuation && a.jis_class == JisClass::han)) return (std::max)(0.0f, gap-0.45f);
    return 0;
}

bool latin_gap(const GlyphMetricsCache& a, const GlyphMetricsCache& b) noexcept {
    return (a.jis_class == JisClass::latin && b.jis_class == JisClass::han) ||
        (a.jis_class == JisClass::han && b.jis_class == JisClass::latin);
}

int16_t font_units(float em, float units) noexcept {
    if (!std::isfinite(em) || !std::isfinite(units) || units <= 0) return 0;
    return static_cast<int16_t>(std::round(std::clamp(em*units, -32768.0f, 32767.0f)));
}

float side_bearing_budget(const GlyphMetricsCache& a, const GlyphMetricsCache& b) noexcept {
    const float run_squeeze = punctuation_gap(a, b);
    const float ink_gap = (std::max)(0.0f, a.rsb_em+b.lsb_em-run_squeeze);
    return (std::min)(run_squeeze, ink_gap);
}

bool adjustable(TypographyOptions options, TypographyLine line) noexcept {
    return options.mode != TypographyMode::off && line.body && line.multiline && !line.last &&
        !line.hard_break && line.left_aligned && line.available_em > 0 && line.available_em < FLT_MAX &&
        std::isfinite(line.width_em);
}

float compress_line(std::span<const RunPosition> positions, std::span<const GlyphMetricsCache> metrics,
                    TypographyOptions options, std::span<float> delta, float remaining) noexcept {
    if (options.mode != TypographyMode::strict_mode) return remaining;
    const auto walk = [&](auto visit) {
        for (size_t i = 0; i+1 < positions.size(); ++i) {
            if (!visible(positions[i])) continue;
            const bool carrier = is_carrier(positions[i+1]);
            const size_t next = i+1+static_cast<size_t>(carrier);
            if (next >= positions.size() || !visible(positions[next])) continue;
            visit(i, next, carrier ? i+1 : i, carrier);
        }
    };
    const auto distribute = [&](auto budget) {
        if (remaining <= 0) return;
        float available = 0;
        walk([&](size_t i, size_t j, size_t slot, bool carrier) { available += budget(i, j, slot, carrier); });
        if (available <= 0) return;
        const float consumed = (std::min)(available, remaining);
        const float ratio = consumed/available;
        walk([&](size_t i, size_t j, size_t slot, bool carrier) { delta[slot] -= budget(i, j, slot, carrier)*ratio; });
        remaining -= consumed;
    };
    distribute([&](size_t i, size_t j, size_t, bool) {
        return side_bearing_budget(metrics[i], metrics[j]);
    });
    if (options.latin_spacing) {
        distribute([&](size_t i, size_t j, size_t slot, bool carrier) {
            if (!latin_gap(metrics[i], metrics[j])) return 0.0f;
            const float units = metrics[slot].em_units > 0 ? metrics[slot].em_units : metrics[i].em_units;
            const float mixed = carrier && units > 0
                ? static_cast<float>(positions[slot].glyph.x_advance)/units
                : sixth_em;
            return std::clamp(mixed-twelfth_em, 0.0f, sixth_em-twelfth_em);
        });
    }
    distribute([&](size_t i, size_t j, size_t, bool) {
        return metrics[i].jis_class == JisClass::han && metrics[j].jis_class == JisClass::han ? han_push_em : 0.0f;
    });
    return remaining;
}

} // namespace

JisClass jis_class(uint32_t ch) noexcept {
    // JIS X 4051 classes as listed in JLReq appendix A, with narrow, full-width
    // and presentation-form variants used by the runtime's UTF-16 text.
    if (between(ch, 0x3400, 0x4DBF) || between(ch, 0x4E00, 0x9FFF) ||
        between(ch, 0xF900, 0xFAFF) || between(ch, 0x20000, 0x2A6DF) ||
        between(ch, 0x2A700, 0x2EE5F) || between(ch, 0x2F800, 0x2FA1F) ||
        between(ch, 0x30000, 0x3347F) || ch == 0x3007) return JisClass::han;
    if (digit(ch) || between(ch, 'A', 'Z') || between(ch, 'a', 'z') ||
        between(ch, 0x00C0, 0x00D6) || between(ch, 0x00D8, 0x00F6) || between(ch, 0x00F8, 0x02AF) ||
        between(ch, 0x1E00, 0x1EFF) || between(ch, 0xFB00, 0xFB06) ||
        between(ch, 0xFF21, 0xFF3A) || between(ch, 0xFF41, 0xFF5A))
        return JisClass::latin;
    if (word_space(ch)) return JisClass::space;
    if (contains(U"([{（［｛〈《「『【〔〖〘〚‘“«‹｟〝｢︵︷︹︻︽︿﹁﹃﹇﹙﹛﹝", ch))
        return JisClass::opening;
    if (contains(U")]}）］｝〉》」』】〕〗〙〛’”»›｠〞〟｣︶︸︺︼︾﹀﹂﹄﹈﹚﹜﹞", ch))
        return JisClass::closing;
    if (contains(U",，、､︐︑﹐﹑", ch)) return JisClass::comma;
    if (contains(U".．。｡︒﹒", ch)) return JisClass::full_stop;
    if (contains(U"!！?？‼⁇⁈⁉︕︖﹗﹖", ch)) return JisClass::punctuation;
    if (contains(U":：;；・･·︓︔﹔﹕", ch)) return JisClass::middle_dot;
    if (contains(U"‐–〜～゠", ch)) return JisClass::hyphen;
    if (contains(U"—―…‥〳〴〵︙", ch)) return JisClass::inseparable;
    if (contains(U"々〻ゝゞヽヾ", ch)) return JisClass::iteration;
    if (ch == 0x30FC || ch == 0xFF70) return JisClass::prolonged;
    if (contains(U"ぁぃぅぇぉっゃゅょゎゕゖァィゥェォッャュョヮヵヶｧｨｩｪｫｯｬｭｮ", ch) ||
        between(ch, 0x31F0, 0x31FF) || between(ch, 0x1B130, 0x1B16F)) return JisClass::small_kana;
    if (between(ch, 0x3041, 0x3096) || between(ch, 0x30A1, 0x30FA) || between(ch, 0xFF66, 0xFF9D) ||
        between(ch, 0x1B000, 0x1B12F)) return JisClass::kana;
    if (contains(U"￥¥＄$￡£＃#€№₩￦", ch)) return JisClass::prefix;
    if (contains(U"°′″‴℃℉￠¢％%‰‱ℓ", ch) || between(ch, 0x3300, 0x3357) ||
        between(ch, 0x3371, 0x33DF)) return JisClass::postfix;
    if (between(ch, 0x0300, 0x036F) || between(ch, 0x1AB0, 0x1AFF) || between(ch, 0x1DC0, 0x1DFF) ||
        between(ch, 0x20D0, 0x20FF) || between(ch, 0xFE00, 0xFE0F) || between(ch, 0xFE20, 0xFE2F) ||
        between(ch, 0xE0100, 0xE01EF) || between(ch, 0x3099, 0x309C) || between(ch, 0xFF9E, 0xFF9F))
        return JisClass::combining;
    if (contains(U"\u200C\u200D\u2011\u202F\u2060\uFEFF", ch)) return JisClass::word_joiner;
    return JisClass::other;
}

BreakToken classify_break(char16_t ch) noexcept {
    if (line_separator(ch)) return BreakToken::both;
    if (word_space(ch) || ch == invisible_break) return BreakToken::word;
    return BreakToken::ordinary;
}

PlanError plan_text(const MasterFont& master, std::span<const uint16_t> input,
                    RunPlan& plan, KinsokuMode mode, bool dynamic) noexcept {
    return build_plan(master, input, plan, mode, dynamic);
}

PlanError plan_text(const MasterFont& master, std::span<const char16_t> input,
                    RunPlan& plan, KinsokuMode mode, bool dynamic) noexcept {
    return build_plan(master, input, plan, mode, dynamic);
}

void apply_spacing(RunPlan& plan, std::span<const GlyphMetricsCache> metrics, TypographyOptions options,
                   std::span<int16_t> kern_after) noexcept {
    const bool optical_enabled = options.mode != TypographyMode::off;
    if (!optical_enabled && !options.latin_spacing) return;
    for (size_t i = 0; i+1 < plan.positions.size(); ++i) {
        auto& left = plan.positions[i];
        if (!visible(left)) continue;
        size_t next = i+1;
        const bool synthetic = is_carrier(plan.positions[next]);
        const bool carrier = synthetic &&
            plan.tokens[next] == static_cast<uint8_t>(BreakToken::word);
        if (synthetic) ++next;
        if (next == plan.positions.size() || !visible(plan.positions[next])) continue;
        const auto& a = metrics[i];
        const auto& b = metrics[next];
        const float mixed = options.latin_spacing && latin_gap(a, b) ? sixth_em : 0;
        const float optical = optical_enabled ? punctuation_gap(a, b) : 0;
        const float gap = mixed-optical;
        const float units = carrier && metrics[i+1].em_units > 0 ? metrics[i+1].em_units : a.em_units;
        if (carrier) {
            plan.positions[i+1].glyph.x_advance = font_units(gap, units);
        } else {
            const int adjustment = font_units(gap, units);
            kern_after[i] = static_cast<int16_t>(std::clamp(kern_after[i]+adjustment, -32768, 32767));
        }
    }
}

TypographyLineResult layout_typography_line(std::span<const RunPosition> positions,
    std::span<const GlyphMetricsCache> metrics, TypographyOptions options, TypographyLine line,
    std::span<float> delta) noexcept {
    std::fill(delta.begin(), delta.end(), 0.0f);
    TypographyLineResult result;
    if (line.justified || !adjustable(options, line)) return result;
    size_t first = 0, end = positions.size();
    while (first < end && !visible(positions[first])) ++first;
    while (end > first && !visible(positions[end-1])) --end;
    if (first == end) return result;
    const size_t last = end-1;
    if (metrics[first].jis_class == JisClass::opening && wide_punctuation(positions[first].codepoint))
        result.shift_em = -optical_side(metrics[first].lsb_em, 0.5f);
    if (optical_close(metrics[last].jis_class) && wide_punctuation(positions[last].codepoint))
        delta[last] = -optical_side(metrics[last].rsb_em, 0.5f);
    const float overflow = (std::max)(0.0f, line.width_em+result.shift_em+delta[last]-line.available_em);
    const float remaining = compress_line(positions, metrics, options, delta, overflow);
    if (wide_punctuation(positions[last].codepoint) &&
        (metrics[last].jis_class == JisClass::comma || metrics[last].jis_class == JisClass::full_stop)) {
        const auto& m = metrics[last];
        const float ink = (std::max)(0.0f, m.advance_em-m.lsb_em-m.rsb_em);
        result.hanging_em = (std::min)({remaining, ink, 0.5f});
    }
    result.overflow_em = remaining-result.hanging_em;
    return result;
}

void justify_typography_line(std::span<const RunPosition> positions, std::span<const GlyphMetricsCache> metrics,
    TypographyOptions options, TypographyLine line, std::span<float> delta) noexcept {
    std::fill(delta.begin(), delta.end(), 0.0f);
    if (!adjustable(options, line)) return;
    float remaining = line.available_em-line.width_em;
    if (remaining < 0) {
        compress_line(positions, metrics, options, delta, -remaining);
        return;
    }
    if (remaining == 0) return;
    const auto walk = [&](bool optical, auto visit) {
        size_t previous = positions.size();
        uint32_t preceding = 0;
        size_t slot = positions.size();
        bool explicit_space = false;
        bool joined = false;
        for (size_t i = 0; i < positions.size(); ++i) {
            const auto& position = positions[i];
            const uint32_t cp = position.codepoint;
            if (line_separator(cp)) {
                previous = positions.size();
                preceding = 0;
                slot = positions.size();
                explicit_space = false;
                joined = false;
            } else if (is_carrier(position) || word_space(cp)) {
                if (slot == positions.size() || (!explicit_space && word_space(cp))) slot = i;
                explicit_space |= word_space(cp);
                joined |= cp == 0x00A0;
            } else if (!visible(position)) {
                joined = true;
            } else {
                if (previous != positions.size() && !joined &&
                    (explicit_space || !grouped_number(preceding, metrics[previous].jis_class, cp))) {
                    const auto left = metrics[previous].jis_class;
                    const auto right = metrics[i].jis_class;
                    const bool breakable = !forbidden(left, cp, right, options.kinsoku) &&
                        (slot != positions.size() ||
                         insert_break(positions[previous].codepoint, left, cp, right, options.kinsoku));
                    if (breakable || (optical && !explicit_space)) {
                        visit(previous, i, breakable && slot != positions.size() ? slot : previous, explicit_space);
                    }
                }
                preceding = previous != positions.size() ? positions[previous].codepoint : 0;
                previous = i;
                slot = positions.size();
                explicit_space = false;
                joined = false;
            }
        }
    };
    const auto distribute = [&](bool optical, auto budget) {
        if (remaining <= 0) return;
        float available = 0;
        walk(optical, [&](size_t i, size_t j, size_t, bool space) { available += budget(i, j, space); });
        if (available <= 0) return;
        const float used = (std::min)(available, remaining);
        const float ratio = used/available;
        walk(optical, [&](size_t i, size_t j, size_t slot, bool space) { delta[slot] += budget(i, j, space)*ratio; });
        remaining -= used;
    };
    // Restore the optical space, then widen the mixed gap from 1/6 to 1/4 em.
    distribute(true, [&](size_t i, size_t j, bool space) {
        return space ? 0.0f : punctuation_gap(metrics[i], metrics[j]);
    });
    if (options.latin_spacing) {
        distribute(false, [&](size_t i, size_t j, bool space) {
            return !space && latin_gap(metrics[i], metrics[j]) ? twelfth_em : 0.0f;
        });
    }
    if (remaining <= 0) return;
    const auto han_gap = [&](size_t i, size_t j, bool space) {
        return !space && metrics[i].jis_class == JisClass::han && metrics[j].jis_class == JisClass::han;
    };
    const auto fill = [&](auto eligible) {
        size_t count = 0;
        walk(false, [&](size_t i, size_t j, size_t, bool space) { count += eligible(i, j, space); });
        if (count == 0) return false;
        const float share = remaining/static_cast<float>(count);
        walk(false, [&](size_t i, size_t j, size_t slot, bool space) {
            if (eligible(i, j, space)) delta[slot] += share;
        });
        return true;
    };
    if (!fill(han_gap)) {
        fill([&](size_t i, size_t j, bool space) {
            return space || (cjk_text(metrics[i].jis_class) && cjk_text(metrics[j].jis_class));
        });
    }
}

}
