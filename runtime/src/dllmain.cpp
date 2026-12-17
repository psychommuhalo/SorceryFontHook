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
        sfh::start_bootstrap();
    }
    return TRUE;
}
#endif
