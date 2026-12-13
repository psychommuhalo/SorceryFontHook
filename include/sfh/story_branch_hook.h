#pragma once

#include "sfh/config.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/runtime_bridge.h"
#include "sfh/runtime_layouts.h"

#include <filesystem>
#include <memory>

namespace sfh {

// Owns the single INKStoryChunk appendString: swizzle.  Registered branch
// windows and ordinary Chinese spacing repair are routed through this owner so
// two independent features can never hook the same method.
class StoryBranchHookState {
public:
    struct State;

    StoryBranchHookState(const RuntimeApi& api,
                         std::shared_ptr<const RuntimeLayouts> layouts,
                         bool static_zh, Logger* logger = nullptr,
                         PunctuationRules rules = {},
                         std::filesystem::path trace_path = {},
                         const LocaleState* locale_state = nullptr,
                         bool cleanup_enabled = true) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

} // namespace sfh
