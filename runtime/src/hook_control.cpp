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
    const auto previous = state_.fetch_add(call_increment, std::memory_order_acquire);
    return CallToken{*this, (previous & enabled_bit) != 0};
}

void HookGate::enable() noexcept {
    state_.fetch_or(enabled_bit, std::memory_order_release);
}

void HookGate::disable() noexcept {
    state_.fetch_and(~enabled_bit, std::memory_order_release);
}

bool HookGate::wait_idle(DWORD timeout_ms) noexcept {
    AcquireSRWLockExclusive(&lock_);
    ++waiters_;
    state_.fetch_or(waiter_bit, std::memory_order_acq_rel);
    const auto started = GetTickCount64();
    bool idle = true;
    while ((state_.load(std::memory_order_acquire) & call_mask) != 0) {
        DWORD remaining = timeout_ms;
        if (timeout_ms != INFINITE) {
            const auto elapsed = GetTickCount64() - started;
            if (elapsed >= timeout_ms) {
                idle = false;
                break;
            }
            remaining = timeout_ms - static_cast<DWORD>(elapsed);
        }
        if (!SleepConditionVariableSRW(&idle_condition_, &lock_, remaining, 0)) {
            idle = false;
            break;
        }
    }
    if (--waiters_ == 0) state_.fetch_and(~waiter_bit, std::memory_order_relaxed);
    ReleaseSRWLockExclusive(&lock_);
    return idle;
}

void HookGate::leave() noexcept {
    auto previous = state_.load(std::memory_order_relaxed);
    do {
        if ((previous & (call_mask | waiter_bit)) == (call_increment | waiter_bit)) {
            AcquireSRWLockExclusive(&lock_);
            const auto last = state_.fetch_sub(call_increment, std::memory_order_release);
            if ((last & call_mask) == call_increment) WakeAllConditionVariable(&idle_condition_);
            ReleaseSRWLockExclusive(&lock_);
            return;
        }
    } while (!state_.compare_exchange_weak(previous, previous - call_increment,
                                           std::memory_order_release,
                                           std::memory_order_relaxed));
}
}
