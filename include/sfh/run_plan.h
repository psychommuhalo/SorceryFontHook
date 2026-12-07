#pragma once

#include "sfh/font_format.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace sfh {

enum class BreakToken : uint8_t {
    ordinary = 0,
    word = 1,
    line = 2,
    both = 3,
};

struct RunPosition {
    uint32_t codepoint;
    uint32_t glyph_index;
    Glyph glyph;
};

struct RunPlan {
    std::vector<RunPosition> positions;
    std::vector<uint8_t> tokens;
};

enum class PlanError {
    none,
    too_long,
    surrogate,
    missing_glyph,
    allocation_failure,
};

struct PlanResult {
    std::optional<RunPlan> plan;
    PlanError error{PlanError::none};

    bool ok() const noexcept { return plan.has_value(); }
};

BreakToken classify_break(char16_t ch) noexcept;
PlanResult build_run_plan(const MasterFont& master, std::span<const char16_t> input) noexcept;
PlanError build_run_plan_into(const MasterFont& master, std::span<const uint16_t> input,
                              RunPlan& plan) noexcept;
PlanError build_run_plan_into(const MasterFont& master, std::span<const char16_t> input,
                              RunPlan& plan) noexcept;

}
