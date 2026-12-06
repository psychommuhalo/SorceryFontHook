#pragma once
#include <Windows.h>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

namespace sfh {
class RuntimeLayouts;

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
enum class BootstrapConfig : std::uint8_t {
    invalid,
    delegate,
    ready,
};

struct BootstrapActions {
    void* context{};
    BootstrapConfig (*load_config)(void*) noexcept{};
    // The bootstrap core is mandatory: it must either stage both font and
    // resource hooks or roll the whole transaction back.
    bool (*load_masters)(void*) noexcept{};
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
    bool (*prepare_dynamic_sentence)(void*) noexcept{};
    bool (*stage_dynamic_sentence)(void*) noexcept{};
    bool (*prepare_ui_text)(void*) noexcept{};
    bool (*stage_ui_text)(void*) noexcept{};
};

bool is_committed_zh_cn_profile(std::uint32_t schema_version, std::string_view phase,
                                std::string_view active_profile) noexcept;
bool dynamic_sentence_bootstrap_enabled(bool configured, std::uint32_t schema_version,
                                         std::string_view phase,
                                         std::string_view active_profile) noexcept;
std::shared_ptr<const RuntimeLayouts> load_dynamic_sentence_generation(
    const std::filesystem::path& generation_root,
    const std::filesystem::path& hook_dll_path) noexcept;
BootstrapState run_bootstrap(const BootstrapActions& actions) noexcept;
bool stop_bootstrap(const BootstrapActions& actions, DWORD timeout_ms) noexcept;
}
}
