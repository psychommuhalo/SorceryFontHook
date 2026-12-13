#include "sfh/typography_engine.h"

#include <utility>

namespace sfh {

PlanError build_run_plan_into(const MasterFont& master, std::span<const uint16_t> input,
                              RunPlan& plan) noexcept {
    return plan_text(master, input, plan, KinsokuMode::strict, false);
}

PlanError build_run_plan_into(const MasterFont& master, std::span<const char16_t> input,
                              RunPlan& plan) noexcept {
    return plan_text(master, input, plan, KinsokuMode::strict, false);
}

PlanResult build_run_plan(const MasterFont& master, std::span<const char16_t> input) noexcept {
    RunPlan plan;
    const auto error = build_run_plan_into(master, input, plan);
    if (error != PlanError::none) return {std::nullopt, error};
    return {std::move(plan), PlanError::none};
}

}
