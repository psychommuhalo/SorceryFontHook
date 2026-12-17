#pragma once

#include "sfh/config.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/runtime_bridge.h"

#include <memory>

namespace sfh {

struct SpiritPoint {
    float x;
    float y;
};

struct SpiritSize {
    float width;
    float height;
};

struct SpiritFrame {
    SpiritPoint origin;
    SpiritSize size;
};

static_assert(sizeof(SpiritFrame) == 16);

class SpiritHookState {
public:
    struct State;

    SpiritHookState(const RuntimeApi& api, const Config& config,
                    Logger* logger = nullptr) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}
