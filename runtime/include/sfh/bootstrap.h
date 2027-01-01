#pragma once
#include <Windows.h>
#include <cstdint>
#include <memory>

namespace sfh {
class Config;
class ExternalResourceStore;
class LocalePak;
class LocaleState;
class Logger;
class PakRouteObserver;
struct RuntimeApi;

enum class BootstrapState : std::uint8_t {
    idle,
    starting,
    delegating,
    active,
    disabled,
    stopping,
    stopped,
};

void set_module(HMODULE value) noexcept;
HMODULE module() noexcept;
bool start_bootstrap() noexcept;
BootstrapState bootstrap_state() noexcept;
bool shutdown_for_test(DWORD timeout_ms) noexcept;
extern "C" BOOL WINAPI SorceryFontHook_ShutdownForTest() noexcept;

namespace detail {
std::unique_ptr<LocaleState> make_overlay_locale_state(
    const Config& config, bool packed_locale, Logger* logger);
std::unique_ptr<PakRouteObserver> make_pak_routes(
    const RuntimeApi& api, const ExternalResourceStore& store, const LocaleState* locale_state,
    Logger* logger, std::shared_ptr<const LocalePak> pak = {});

enum class BootstrapConfig : std::uint8_t {
    invalid,
    delegate,
    ready,
};

struct BootstrapActions {
    void* context{};
    BootstrapConfig (*load_config)(void*) noexcept{};
    // Window, font and resource hooks share the mandatory transaction.
    bool (*wait_runtime)(void*) noexcept{};
    bool (*pin_module)(void*) noexcept{};
    bool (*register_proxy)(void*) noexcept{};
    bool (*prepare_font)(void*) noexcept{};
    bool (*prepare_spirit)(void*) noexcept{};
    bool (*prepare_resource)(void*) noexcept{};
    bool (*stage_font)(void*) noexcept{};
    bool (*stage_spirit)(void*) noexcept{};
    bool (*stage_resource)(void*) noexcept{};
    void (*commit)(void*) noexcept{};
    void (*enable)(void*) noexcept{};
    bool (*cancelled)(void*) noexcept{};
    void (*cancel)(void*) noexcept{};
    bool (*join)(void*, DWORD) noexcept{};
    void* (*refresh_context)() noexcept{};
    void (*disable)(void*) noexcept{};
    bool (*rollback)(void*) noexcept{};
    bool (*wait_idle)(void*, DWORD, bool rollback_succeeded) noexcept{};
    void (*report_terminal)(void*, BootstrapState, const char*) noexcept{};
    // Optional owners are independently best-effort.  Their stage callback
    // must be safe after prepare declined, and a failed stage must leave no
    // replacement IMP outside the shared transaction before returning.
    // If two optional owners target one Objective-C method, a fan-in owner
    // must supply their composed prepare/stage callbacks here.  Bootstrap
    // never guesses or installs an order for competing replacements itself.
    bool (*prepare_pak)(void*) noexcept{};
    bool (*stage_pak)(void*) noexcept{};
    bool (*prepare_punctuation)(void*) noexcept{};
    bool (*stage_punctuation)(void*) noexcept{};
    bool (*prepare_ui_text)(void*) noexcept{};
    bool (*stage_ui_text)(void*) noexcept{};
};

BootstrapState run_bootstrap(const BootstrapActions& actions) noexcept;
bool stop_bootstrap(const BootstrapActions& actions, DWORD timeout_ms) noexcept;
}
}
