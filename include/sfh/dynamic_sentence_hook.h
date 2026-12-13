#pragma once

#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/punctuation_hook.h"
#include "sfh/runtime_bridge.h"
#include "sfh/runtime_layouts.h"

#include <memory>

namespace sfh {

class DynamicSentenceHookState {
public:
    struct State;

    DynamicSentenceHookState(const RuntimeApi& api,
                             std::shared_ptr<const RuntimeLayouts> layouts,
                             bool static_zh, Logger* logger = nullptr,
                             const LocaleState* locale = nullptr,
                             bool cleanup_enabled = false,
                             PunctuationRules rules = {}) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}
