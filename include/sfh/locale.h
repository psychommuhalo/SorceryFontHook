#pragma once

#include <Windows.h>
#include <atomic>
#include <cstdint>

namespace sfh {

class Logger;

enum class LocaleMode : std::uint8_t {
    zh,
    en,
};

struct LocaleConfig {
    std::uint8_t toggle_virtual_key{'Q'};
    LocaleMode initial_mode{LocaleMode::zh};
};

class LocaleState {
public:
    explicit LocaleState(LocaleConfig config, Logger* logger = nullptr) noexcept;

    LocaleMode mode() const noexcept;
    void set_mode(LocaleMode mode) noexcept;
    void toggle() noexcept;
    std::uint8_t toggle_virtual_key() const noexcept;

private:
    std::atomic<std::uint8_t> mode_{};
    std::uint8_t toggle_virtual_key_{};
    Logger* logger_{};
};

class LocaleTogglePoller {
public:
    LocaleTogglePoller() noexcept = default;
    ~LocaleTogglePoller() noexcept;

    LocaleTogglePoller(const LocaleTogglePoller&) = delete;
    LocaleTogglePoller& operator=(const LocaleTogglePoller&) = delete;

    bool start(LocaleState& state, DWORD process_id) noexcept;
    void stop() noexcept;
    bool running() const noexcept { return thread_ != nullptr; }

private:
    static DWORD WINAPI thread_entry(void* value) noexcept;

    LocaleState* state_{};
    DWORD process_id_{};
    HANDLE stop_event_{};
    HANDLE thread_{};
};

const char* locale_mode_name(LocaleMode mode) noexcept;

}
