#pragma once
#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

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
    static constexpr std::uint32_t enabled_bit = 1;
    static constexpr std::uint32_t waiter_bit = 2;
    static constexpr std::uint32_t call_increment = 4;
    static constexpr std::uint32_t call_mask = ~(enabled_bit | waiter_bit);
    std::atomic<std::uint32_t> state_{};
    unsigned waiters_{};
};

// A callback needs a lifetime guard before it can read a state's runtime gate.
// Installation and retirement are serialized by the owning hook module.
template<typename State>
class HookStateSlot {
public:
    class Read {
    public:
        explicit operator bool() const noexcept { return state_ != nullptr; }
        State* get() const noexcept { return state_; }
        State* operator->() const noexcept { return state_; }
        State& operator*() const noexcept { return *state_; }

    private:
        friend class HookStateSlot;
        std::optional<HookGate::CallToken> guard_;
        State* state_{};
    };

    Read acquire() noexcept {
        Read read;
        if (fast_state_.load(std::memory_order_acquire)) {
            read.guard_.emplace(readers_.enter());
            read.state_ = fast_state_.load(std::memory_order_acquire);
        }
        return read;
    }

    bool install(const std::shared_ptr<State>& state) noexcept {
        if (owner_) return false;
        owner_ = state;
        fast_state_.store(state.get(), std::memory_order_release);
        return true;
    }

    bool clear(const State* expected) noexcept {
        if (!owner_ || owner_.get() != expected) return false;
        fast_state_.store(nullptr, std::memory_order_release);
        readers_.wait_idle(INFINITE);
        owner_.reset();
        return true;
    }

    bool holds(const State* state) const noexcept { return owner_.get() == state; }

private:
    HookGate readers_;
    std::shared_ptr<State> owner_;
    std::atomic<State*> fast_state_{};
};
}
