#pragma once

#include "sfh/hook_control.h"
#include "sfh/runtime_bridge.h"

#include <filesystem>
#include <memory>

namespace sfh {
class LocaleState;

class UiTextHookState {
public:
    UiTextHookState(const RuntimeApi& api, const std::filesystem::path& dll_directory,
                    bool capture, const LocaleState* locale_state);

    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

    struct State;

private:
    std::shared_ptr<State> state_;
};
}
