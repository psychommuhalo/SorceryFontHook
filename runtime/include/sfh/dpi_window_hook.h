#pragma once
#include "sfh/hook_control.h"
#include "sfh/runtime_bridge.h"

namespace sfh {
class Config;
class LocaleState;

class DpiWindowHookState {
public:
    struct State;
    DpiWindowHookState(const RuntimeApi& api, const Config& config, const LocaleState* locale_state) noexcept;
    ~DpiWindowHookState() noexcept;
    DpiWindowHookState(const DpiWindowHookState&) = delete;
    DpiWindowHookState& operator=(const DpiWindowHookState&) = delete;

    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;
    float ui_px_per_pt() const noexcept;

private:
    friend class FontHookState;
    bool has_screen_scale() const noexcept;
    std::shared_ptr<State> state_;
};
}
