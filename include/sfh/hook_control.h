#pragma once
#include <Windows.h>

namespace sfh {
class HookGate {
public:
    class CallToken {
    public:
        CallToken(CallToken&& other) noexcept;
        ~CallToken();

        CallToken(const CallToken&) = delete;
        CallToken& operator=(const CallToken&) = delete;
        CallToken& operator=(CallToken&& other) noexcept;

        bool extension_enabled() const noexcept { return extension_enabled_; }

    private:
        friend class HookGate;
        CallToken(HookGate& gate, bool extension_enabled) noexcept
            : gate_(&gate), extension_enabled_(extension_enabled) {}

        HookGate* gate_;
        bool extension_enabled_;
    };

    HookGate() noexcept = default;

    HookGate(const HookGate&) = delete;
    HookGate& operator=(const HookGate&) = delete;

    CallToken enter() noexcept;
    void enable() noexcept;
    void disable() noexcept;
    bool wait_idle(DWORD timeout_ms) noexcept;

private:
    friend class CallToken;
    void leave() noexcept;

    SRWLOCK lock_ = SRWLOCK_INIT;
    CONDITION_VARIABLE idle_condition_ = CONDITION_VARIABLE_INIT;
    DWORD in_flight_{};
    bool enabled_{};
};
}
