#include "sfh/bootstrap.h"
#include <Windows.h>
#include <atomic>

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
#include "sfh/runtime_util.h"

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
            sfh::detail::enable_dpi_awareness();
        }
        sfh::start_bootstrap();
    }
    return TRUE;
}
#endif
