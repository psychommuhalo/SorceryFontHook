#pragma once

#include "sfh/run_plan.h"

namespace sfh {

enum class KinsokuMode { loose, strict };
enum class TypographyMode { off, standard, strict_mode };

enum class JisClass : uint8_t {
    other, han, latin, opening, closing, punctuation, comma, full_stop,
    middle_dot, hyphen, inseparable, iteration, prolonged, small_kana, kana,
    prefix, postfix, space, combining, word_joiner,
};

JisClass jis_class(uint32_t codepoint) noexcept;

struct GlyphMetricsCache {
    float lsb_em{}, rsb_em{}, advance_em{}, em_units{};
    JisClass jis_class{};
};

struct TypographyOptions {
    KinsokuMode kinsoku{KinsokuMode::strict};
    TypographyMode mode{TypographyMode::standard};
    bool latin_spacing{true};
};

PlanError plan_text(const MasterFont&, std::span<const uint16_t>, RunPlan&,
                    KinsokuMode, bool dynamic) noexcept;
PlanError plan_text(const MasterFont&, std::span<const char16_t>, RunPlan&,
                    KinsokuMode, bool dynamic) noexcept;

// Both spans are indexed by plan position, including synthetic positions.
// Signed synthetic advances and additive kern_after values use font units.
void apply_spacing(RunPlan&, std::span<const GlyphMetricsCache>, TypographyOptions,
                   std::span<int16_t> kern_after) noexcept;

struct TypographyLine {
    float width_em{}, available_em{};
    bool body{}, multiline{}, last{}, hard_break{}, left_aligned{}, justified{};
};

struct TypographyLineResult {
    float shift_em{}, hanging_em{}, overflow_em{};
};

// Pass the visible line's slice, after apply_spacing. Width includes its run
// spacing. Adjustments are added to per-position advances, in em.
TypographyLineResult layout_typography_line(std::span<const RunPosition>,
    std::span<const GlyphMetricsCache>, TypographyOptions, TypographyLine,
    std::span<float> advance_delta_em) noexcept;

// Pass the current baked width and target width. Writes only per-position
// advance changes, leaving edge alignment and hanging to the layout pass.
void justify_typography_line(std::span<const RunPosition>, std::span<const GlyphMetricsCache>,
    TypographyOptions, TypographyLine, std::span<float> advance_delta_em) noexcept;

}
