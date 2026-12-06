#include "sfh/hook_control.h"

namespace sfh {
HookGate::CallToken::CallToken(CallToken&& other) noexcept
    : gate_(other.gate_), extension_enabled_(other.extension_enabled_) {
    other.gate_ = nullptr;
}

HookGate::CallToken& HookGate::CallToken::operator=(CallToken&& other) noexcept {
    if (this == &other) return *this;
    if (gate_) gate_->leave();
    gate_ = other.gate_;
    extension_enabled_ = other.extension_enabled_;
    other.gate_ = nullptr;
    return *this;
}

HookGate::CallToken::~CallToken() {
    if (gate_) gate_->leave();
}

HookGate::CallToken HookGate::enter() noexcept {
    AcquireSRWLockExclusive(&lock_);
    ++in_flight_;
    const auto extension_enabled = enabled_;
    ReleaseSRWLockExclusive(&lock_);
    return CallToken{*this, extension_enabled};
}

void HookGate::enable() noexcept {
    AcquireSRWLockExclusive(&lock_);
    enabled_ = true;
    ReleaseSRWLockExclusive(&lock_);
}

void HookGate::disable() noexcept {
    AcquireSRWLockExclusive(&lock_);
    enabled_ = false;
    ReleaseSRWLockExclusive(&lock_);
}

bool HookGate::wait_idle(DWORD timeout_ms) noexcept {
    AcquireSRWLockExclusive(&lock_);
    const auto started = GetTickCount64();
    while (in_flight_ != 0) {
        DWORD remaining = timeout_ms;
        if (timeout_ms != INFINITE) {
            const auto elapsed = GetTickCount64() - started;
            if (elapsed >= timeout_ms) {
                ReleaseSRWLockExclusive(&lock_);
                return false;
            }
            remaining = timeout_ms - static_cast<DWORD>(elapsed);
        }
        if (!SleepConditionVariableSRW(&idle_condition_, &lock_, remaining, 0)) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
    }
    ReleaseSRWLockExclusive(&lock_);
    return true;
}

void HookGate::leave() noexcept {
    AcquireSRWLockExclusive(&lock_);
    --in_flight_;
    if (in_flight_ == 0) WakeAllConditionVariable(&idle_condition_);
    ReleaseSRWLockExclusive(&lock_);
}
}
