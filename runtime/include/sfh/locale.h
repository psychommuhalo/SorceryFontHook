#pragma once

#include "sfh/runtime_bridge.h"
#include <Windows.h>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>

namespace sfh {

class Logger;

enum class LocaleMode : std::uint8_t {
    zh,
    en,
};

enum class RefreshPhase : std::uint8_t {
    data_reload = 0,
    provenance_seed = 1,
    view_refresh = 2,
    render_cache = 3,
};

inline std::uint8_t parse_toggle_key(std::string_view key) noexcept {
    if (key.empty()) return 0;
    const char first = key.front();
    if (key.size() == 1 && first >= 'A' && first <= 'Z') return static_cast<std::uint8_t>(first);
    if (key.size() == 1 && first >= 'a' && first <= 'z')
        return static_cast<std::uint8_t>(first - 'a' + 'A');

    const bool function_key = first == 'F' || first == 'f';
    if (function_key) key.remove_prefix(1);
    unsigned number{};
    const auto end = key.data() + key.size();
    const auto parsed = std::from_chars(key.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end || number == 0) return 0;
    if (function_key) return number <= 24 ? static_cast<std::uint8_t>(VK_F1 + number - 1) : 0;
    return number <= 254 ? static_cast<std::uint8_t>(number) : 0;
}

struct LocaleConfig {
    std::uint8_t toggle_virtual_key{'Q'};
    LocaleMode initial_mode{LocaleMode::zh};
    bool toggle_enabled{true};
};

class LocaleState {
public:
    class ScopedThreadMode {
    public:
        explicit ScopedThreadMode(LocaleMode mode) noexcept;
        ~ScopedThreadMode() noexcept;
        ScopedThreadMode(const ScopedThreadMode&) = delete;
        ScopedThreadMode& operator=(const ScopedThreadMode&) = delete;
    private:
        std::optional<LocaleMode> previous_;
    };

    explicit LocaleState(LocaleConfig config, Logger* logger = nullptr) noexcept;

    LocaleMode mode() const noexcept;
    void set_mode(LocaleMode mode) noexcept;
    void toggle() noexcept;
    using Refresh = void (*)(void*, LocaleMode) noexcept;
    std::uint32_t generation() const noexcept { return generation_.load(std::memory_order_relaxed); }
    bool register_refresh_listener(void* context, Refresh callback,
                                   RefreshPhase phase = RefreshPhase::view_refresh) const noexcept;
    void unregister_refresh_listener(void* context) const noexcept;
    void poll_refresh_on_main_thread() const noexcept;
    std::uint8_t toggle_virtual_key() const noexcept;
    bool toggle_enabled() const noexcept;

private:
    std::atomic<std::uint8_t> mode_{};
    std::atomic<std::uint32_t> generation_{};
    mutable std::atomic<std::uint32_t> dispatched_{};
    struct Listener { void* context; Refresh callback; RefreshPhase phase; };
    mutable std::mutex refresh_lock_;
    mutable std::array<Listener, 16> listeners_{};
    mutable std::size_t listener_count_{};
    std::uint8_t toggle_virtual_key_{};
    bool toggle_enabled_{};
    Logger* logger_{};
};

class LocaleDeallocHook {
public:
    bool stage(const RuntimeApi& api, HookTransaction& transaction, ObjcClass cls, Imp replacement) noexcept;
    void forward(ObjcId self, Selector command) noexcept;
private:
    OriginalImpSlot original_;
    std::atomic<ObjcClass> parent_{};
    std::atomic<ObjcMsgLookupSuperFn> lookup_super_{};
    ObjcMethod inherited_{};
    ObjcClass inherited_class_{};
};

class SharedDeallocHub {
public:
    using Callback = void (*)(ObjcId) noexcept;
    ~SharedDeallocHub() noexcept;
    bool stage_label(const RuntimeApi& api, HookTransaction& transaction, Callback callback) noexcept;
    void remove_label(Callback callback) noexcept;
private:
    static void dealloc(ObjcId self, Selector command) noexcept;
    inline static LocaleDeallocHook hook_;
    inline static std::mutex mutex_;
    inline static SharedDeallocHub* active_{};
    std::array<Callback, 4> callbacks_{};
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
