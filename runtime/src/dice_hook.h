#pragma once

#include "sfh/hook_control.h"
#include "sfh/runtime_bridge.h"

#include <memory>
#include <string_view>
#include <unordered_map>

namespace sfh {

class LocaleState;

class DiceHookState {
public:
    struct Text {
        void add_exact(const char* source, std::string_view translation);
        std::unordered_map<std::string_view, const char*> alert_titles;
        std::unordered_map<std::string_view, const char*> choices;
        std::string_view bid_pattern;
    };

    DiceHookState(const RuntimeApi& api, const LocaleState* locale_state, Text text);
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

    struct State;

private:
    std::shared_ptr<State> state_;
};

}
