#pragma once

#include "sfh/hook_control.h"
#include "sfh/locale.h"
#include "sfh/log.h"

#include <memory>
#include <string_view>

namespace sfh {

class CombatHookState {
public:
    struct State;

    CombatHookState(const RuntimeApi& api, const LocaleState* locale, Logger* logger = nullptr,
                    std::string_view pronoun_tsv = {}) noexcept;
    CombatHookState(const RuntimeApi& api, bool static_zh, Logger* logger = nullptr,
                    std::string_view pronoun_tsv = {}) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}
