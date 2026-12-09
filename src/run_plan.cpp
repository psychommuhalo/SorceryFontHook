#include "sfh/run_plan.h"

#include <limits>
#include <string_view>
#include <utility>

namespace sfh {
namespace {

constexpr size_t max_run_length = 16383;
constexpr uint32_t invisible_break_codepoint = 0x200B;

bool contains(std::u16string_view characters, char16_t ch) noexcept {
    return characters.find(ch) != std::u16string_view::npos;
}

bool is_han(char16_t ch) noexcept {
    return (ch >= u'\u3400' && ch <= u'\u4DBF') ||
        (ch >= u'\u4E00' && ch <= u'\u9FFF') ||
        (ch >= u'\uF900' && ch <= u'\uFAFF');
}

bool is_opening_punctuation(char16_t ch) noexcept {
    return contains(u"([{（［｛〈《「『【〔〖〘〚‘“", ch);
}

bool is_closing_punctuation(char16_t ch) noexcept {
    return contains(u")]},.!?;:%）］｝〉》」』】〕〗〙〛’”，．。！？；：、％…—", ch);
}

bool is_alphanumeric(char16_t ch) noexcept {
    return (ch >= u'A' && ch <= u'Z') || (ch >= u'a' && ch <= u'z') ||
        (ch >= u'0' && ch <= u'9') || (ch >= u'Ａ' && ch <= u'Ｚ') ||
        (ch >= u'ａ' && ch <= u'ｚ') || (ch >= u'０' && ch <= u'９');
}

bool should_insert_invisible_break(char16_t left, char16_t right) noexcept {
    if (is_han(left)) {
        return is_han(right) || is_alphanumeric(right) || is_opening_punctuation(right);
    }
    if (is_han(right)) return is_alphanumeric(left) || is_closing_punctuation(left);
    return (left > 0x7F || right > 0x7F) && is_closing_punctuation(left) && is_opening_punctuation(right);
}

bool is_line_separator(char16_t ch) noexcept {
    return ch == u'\n' || ch == u'\r' || ch == u'\u2028' || ch == u'\u2029';
}

RunPosition synthetic_position(uint32_t codepoint) noexcept {
    Glyph glyph{};
    glyph.codepoint = codepoint;
    return {
        codepoint,
        (std::numeric_limits<uint32_t>::max)(),
        glyph,
    };
}

RunPosition line_break_position(uint32_t codepoint, const Glyph& space) noexcept {
    auto position = synthetic_position(codepoint);
    position.glyph.x_advance = space.x_advance;
    position.glyph.tail = space.tail;
    return position;
}

}

BreakToken classify_break(char16_t ch) noexcept {
    if (is_line_separator(ch)) return BreakToken::both;
    if (ch == u'\t' || ch == u' ' || ch == u'\u00A0') return BreakToken::word;
    return BreakToken::ordinary;
}

template<typename CodeUnit>
PlanError build_into(const MasterFont& master, std::span<const CodeUnit> input,
                     RunPlan& plan) noexcept {
    plan.positions.clear();
    plan.tokens.clear();
    if (input.size() > max_run_length) return PlanError::too_long;

    try {
        plan.positions.reserve(input.empty() ? 0 : input.size() * 2 - 1);
        plan.tokens.reserve(input.empty() ? 0 : input.size() * 2 - 1);
        const auto* space = master.glyph_for(uint32_t(u' '));
        const auto glyphs = master.glyphs();
        bool has_han_ligature = false;
        if (master.distance_field()) {
            for (const auto& ligature : master.ligatures()) {
                if (ligature.right <= 0xffff && is_han(static_cast<char16_t>(ligature.right))) {
                    has_han_ligature = true;
                    break;
                }
            }
        }

        size_t space_run_end = 0;
        bool protect_space_run = false;
        for (size_t index = 0; index < input.size(); ++index) {
            const auto ch = static_cast<char16_t>(input[index]);
            if (ch >= char16_t(0xD800) && ch <= char16_t(0xDFFF)) {
                return PlanError::surrogate;
            }

            if (is_line_separator(ch)) {
                if (!space) return PlanError::missing_glyph;
                const auto token = ch == u'\r' && index + 1 < input.size() &&
                        input[index + 1] == u'\n'
                    ? BreakToken::ordinary
                    : BreakToken::both;
                plan.positions.push_back(line_break_position(ch, *space));
                plan.tokens.push_back(static_cast<uint8_t>(token));
                continue;
            }

            if (index > 0 && should_insert_invisible_break(input[index - 1], ch)) {
                plan.positions.push_back(synthetic_position(invisible_break_codepoint));
                plan.tokens.push_back(static_cast<uint8_t>(BreakToken::word));
            }
            const uint32_t codepoint = ch;
            // The distance companion carries the original Western ligatures.
            // Fold sequentially so f+f+i can become the native ffi glyph; the
            // proxy still supplies glyphs and kerning by the resulting positions.
            if (master.distance_field() && !plan.positions.empty() &&
                (!is_han(ch) || has_han_ligature)) {
                const auto* ligature = master.ligature_for(plan.positions.back().codepoint, codepoint);
                if (ligature) {
                    const auto target = master.index_for(ligature->result);
                    if (!target) return PlanError::missing_glyph;
                    plan.positions.back() = {ligature->result, *target, glyphs[*target]};
                    continue;
                }
            }
            const auto glyph_index = master.index_for(codepoint);
            if (!glyph_index) return PlanError::missing_glyph;
            plan.positions.push_back({codepoint, *glyph_index, glyphs[*glyph_index]});
            auto token = classify_break(ch);
            if (token == BreakToken::word) {
                if (index >= space_run_end) {
                    space_run_end = index + 1;
                    while (space_run_end < input.size() && classify_break(input[space_run_end]) == BreakToken::word) {
                        ++space_run_end;
                    }
                    protect_space_run = (index > 0 && is_opening_punctuation(input[index - 1])) ||
                        (space_run_end < input.size() && is_closing_punctuation(input[space_run_end]));
                }
                if (protect_space_run) token = BreakToken::ordinary;
            }
            plan.tokens.push_back(static_cast<uint8_t>(token));
        }

        return PlanError::none;
    } catch (...) {
        return PlanError::allocation_failure;
    }
}

PlanError build_run_plan_into(const MasterFont& master, std::span<const uint16_t> input,
                              RunPlan& plan) noexcept {
    return build_into(master, input, plan);
}

PlanError build_run_plan_into(const MasterFont& master, std::span<const char16_t> input,
                              RunPlan& plan) noexcept {
    return build_into(master, input, plan);
}

PlanResult build_run_plan(const MasterFont& master, std::span<const char16_t> input) noexcept {
    RunPlan plan;
    const auto error = build_run_plan_into(master, input, plan);
    if (error != PlanError::none) return {std::nullopt, error};
    return {std::move(plan), PlanError::none};
}

}
