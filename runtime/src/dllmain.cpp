#include "sfh/bootstrap.h"
#include <Windows.h>
#include <atomic>
#include <bit>

namespace {
std::atomic<HMODULE> g_module{};
}

namespace sfh {
void set_module(HMODULE value) noexcept { g_module.store(value, std::memory_order_release); }
HMODULE module() noexcept { return g_module.load(std::memory_order_acquire); }
}

#ifndef SFH_STATIC
#define SFH_DPI_CONFIG_ONLY
#include "sfh/config.h"

namespace {
void enable_dpi_awareness() noexcept {
    const auto user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    using SetContext = BOOL (WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto set_context = std::bit_cast<SetContext>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (set_context) {
        const DPI_AWARENESS_CONTEXT contexts[] = {
            DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2,
            DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE,
            DPI_AWARENESS_CONTEXT_SYSTEM_AWARE,
        };
        for (const auto context : contexts) {
            if (set_context(context) || GetLastError() == ERROR_ACCESS_DENIED) return;
        }
        return;
    }
    using SetAware = BOOL (WINAPI*)();
    const auto set_aware = std::bit_cast<SetAware>(GetProcAddress(user32, "SetProcessDPIAware"));
    if (set_aware) set_aware();
}
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        sfh::set_module(instance);
        DisableThreadLibraryCalls(instance);
        // The bootstrap worker executes callback code from this DLL after the
        // loader callback returns.  Pin the module before creating that
        // worker; otherwise an injector can FreeLibrary between attach and
        // the worker's later pin_module stage.
        HMODULE pinned{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(&sfh::start_bootstrap),
                                &pinned)) return FALSE;
        static wchar_t hook_path[32768];
        const auto length = GetModuleFileNameW(instance, hook_path, _countof(hook_path));
        if (!length || length >= _countof(hook_path) || sfh::detail::is_high_dpi_enabled(hook_path)) {
            enable_dpi_awareness();
        }
        sfh::start_bootstrap();
    }
    return TRUE;
}
#endif
