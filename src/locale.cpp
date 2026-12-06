#include "sfh/locale.h"

#include "sfh/log.h"

#include <utility>

namespace sfh {
const char* locale_mode_name(LocaleMode mode) noexcept {
    return mode == LocaleMode::en ? "en" : "zh";
}

LocaleState::LocaleState(LocaleConfig config, Logger* logger) noexcept
    : mode_(static_cast<std::uint8_t>(config.initial_mode)),
      toggle_virtual_key_(config.toggle_virtual_key), logger_(logger) {}

LocaleMode LocaleState::mode() const noexcept {
    return static_cast<LocaleMode>(mode_.load(std::memory_order_acquire));
}

void LocaleState::set_mode(LocaleMode mode) noexcept {
    const auto value = static_cast<std::uint8_t>(mode);
    const auto previous = mode_.exchange(value, std::memory_order_acq_rel);
    if (previous != value && logger_) {
        logger_->write(LogSeverity::info, "locale mode=%s", locale_mode_name(mode));
    }
}

void LocaleState::toggle() noexcept {
    const auto previous = mode_.fetch_xor(1u, std::memory_order_acq_rel);
    const auto next = static_cast<LocaleMode>(previous ^ 1u);
    if (logger_) logger_->write(LogSeverity::info, "locale toggled mode=%s", locale_mode_name(next));
}

std::uint8_t LocaleState::toggle_virtual_key() const noexcept {
    return toggle_virtual_key_;
}

LocaleTogglePoller::~LocaleTogglePoller() noexcept {
    stop();
}

bool LocaleTogglePoller::start(LocaleState& state, DWORD process_id) noexcept {
    if (thread_ || stop_event_) return false;

    const HANDLE stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event) return false;

    state_ = &state;
    process_id_ = process_id;
    stop_event_ = stop_event;
    thread_ = CreateThread(nullptr, 0, &thread_entry, this, 0, nullptr);
    if (!thread_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
        state_ = nullptr;
        process_id_ = 0;
        return false;
    }
    return true;
}

void LocaleTogglePoller::stop() noexcept {
    if (stop_event_) SetEvent(stop_event_);
    if (thread_) {
        WaitForSingleObject(thread_, INFINITE);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
    state_ = nullptr;
    process_id_ = 0;
}

DWORD WINAPI LocaleTogglePoller::thread_entry(void* value) noexcept {
    auto* self = static_cast<LocaleTogglePoller*>(value);
    if (!self || !self->state_ || !self->stop_event_) return 0;

    // Resolve the user32 entry point at runtime so the hook does not acquire
    // a new static import solely for the optional locale switcher.
    using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    bool loaded_user32 = false;
    if (!user32) {
        user32 = LoadLibraryW(L"user32.dll");
        loaded_user32 = user32 != nullptr;
    }
    const auto get_async_key_state = user32
        ? reinterpret_cast<GetAsyncKeyStateFn>(GetProcAddress(user32, "GetAsyncKeyState"))
        : nullptr;

    HANDLE process_handle = nullptr;
    if (self->process_id_) {
        process_handle = OpenProcess(SYNCHRONIZE, FALSE, self->process_id_);
    }

    bool was_pressed = false;
    if (get_async_key_state) {
        const auto virtual_key = self->state_->toggle_virtual_key();
        was_pressed = (get_async_key_state(static_cast<int>(virtual_key)) & 0x8000) != 0;
        const HANDLE wait_handles[] = {self->stop_event_, process_handle};
        const DWORD wait_count = process_handle ? 2u : 1u;
        for (;;) {
            const bool pressed =
                (get_async_key_state(static_cast<int>(virtual_key)) & 0x8000) != 0;
            if (pressed && !was_pressed) self->state_->toggle();
            was_pressed = pressed;

            const DWORD result = WaitForMultipleObjects(wait_count, wait_handles, FALSE, 50);
            if (result == WAIT_OBJECT_0 ||
                (process_handle && result == WAIT_OBJECT_0 + 1)) {
                break;
            }
        }
    } else {
        // Still honour shutdown when user32 is unavailable (for example in a
        // non-interactive test host).
        WaitForSingleObject(self->stop_event_, INFINITE);
    }

    if (process_handle) CloseHandle(process_handle);
    if (loaded_user32) FreeLibrary(user32);
    return 0;
}

}
