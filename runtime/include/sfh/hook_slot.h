#pragma once

#include "sfh/runtime_bridge.h"
#include <atomic>
#include <bit>

namespace sfh {
template <typename Function>
Function typed_imp(Imp implementation) noexcept {
    return std::bit_cast<Function>(implementation);
}

template <typename Function>
Imp callback_imp(Function callback) noexcept {
    return std::bit_cast<Imp>(callback);
}

struct ReentrancyGuard {
    explicit ReentrancyGuard(bool& value) noexcept : slot(value), previous(value) { slot = true; }
    ~ReentrancyGuard() { slot = previous; }
    bool& slot;
    bool previous;
};

// An IMP already fetched by the runtime may run after its owner is retired.
class HookSlot {
public:
    void store(Imp original, std::memory_order order = std::memory_order_release) noexcept {
        original_.store(original, order);
    }
    Imp load(std::memory_order order = std::memory_order_acquire) const noexcept {
        return original_.load(order);
    }
private:
    std::atomic<Imp> original_{};
};
}
