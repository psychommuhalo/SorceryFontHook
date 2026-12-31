#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <bit>
#include <stdlib.h>
#define SFH_DPI_CONFIG_ONLY
#include "../include/sfh/config.h"

// Name, jump table byte offset and Win32 stdcall argument bytes.
#define VERSION_EXPORTS(X) \
    X(GetFileVersionInfoA, 0, 16) \
    X(GetFileVersionInfoByHandle, 4, 16) \
    X(GetFileVersionInfoExA, 8, 20) \
    X(GetFileVersionInfoExW, 12, 20) \
    X(GetFileVersionInfoSizeA, 16, 8) \
    X(GetFileVersionInfoSizeExA, 20, 12) \
    X(GetFileVersionInfoSizeExW, 24, 12) \
    X(GetFileVersionInfoSizeW, 28, 8) \
    X(GetFileVersionInfoW, 32, 16) \
    X(VerFindFileA, 36, 32) \
    X(VerFindFileW, 40, 32) \
    X(VerInstallFileA, 44, 32) \
    X(VerInstallFileW, 48, 32) \
    X(VerLanguageNameA, 52, 12) \
    X(VerLanguageNameW, 56, 12) \
    X(VerQueryValueA, 60, 16) \
    X(VerQueryValueW, 64, 16)

extern "C" {
extern void* version_targets[17];
}

namespace {
#define VERSION_NAME(name, offset, bytes) #name,
constexpr const char* export_names[] = { VERSION_EXPORTS(VERSION_NAME) };
#undef VERSION_NAME

// This private API uses four stdcall arguments on x86 Windows. Wine's
// version.spec omits it. Keep the export callable when that API is absent.
BOOL WINAPI unavailable_version_info_by_handle(DWORD, HANDLE, LPVOID* data, LPDWORD size) noexcept {
    if (data) *data = nullptr;
    if (size) *size = 0;
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

BOOL ensure_system_version() noexcept {
    const DWORD error = GetLastError();
    wchar_t path[MAX_PATH];
    const UINT count = GetSystemDirectoryW(path, MAX_PATH);
    constexpr wchar_t suffix[] = L"\\version.dll";
    if (!count || count + _countof(suffix) > MAX_PATH) return FALSE;
    for (UINT index = 0; index < _countof(suffix); ++index) path[count + index] = suffix[index];
    const HMODULE system = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!system) return FALSE;
    FARPROC targets[_countof(export_names)];
    for (unsigned index = 0; index < _countof(export_names); ++index) {
        targets[index] = GetProcAddress(system, export_names[index]);
        if (!targets[index] && index == 1) {
            targets[index] = reinterpret_cast<FARPROC>(&unavailable_version_info_by_handle);
        }
        if (!targets[index]) {
            FreeLibrary(system);
            SetLastError(ERROR_PROC_NOT_FOUND);
            return FALSE;
        }
    }
    // Concurrent first calls may also come from loader callbacks. Keep one
    // module reference without holding a lock across LoadLibraryExW.
    static void* retained_system;
    if (InterlockedCompareExchangePointer(&retained_system, system, nullptr)) FreeLibrary(system);
    for (unsigned index = 0; index < _countof(targets); ++index) {
        InterlockedExchangePointer(&version_targets[index], reinterpret_cast<void*>(targets[index]));
    }
    SetLastError(error);
    return TRUE;
}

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

bool resolve_hook_path(wchar_t* path, DWORD capacity) noexcept {
    // The executable fixes the game directory even when Steam changes cwd.
    const DWORD count = GetModuleFileNameW(nullptr, path, capacity);
    if (!count || count >= capacity) return false;
    DWORD directory = count;
    while (directory && path[directory - 1] != wchar_t{92} && path[directory - 1] != L'/') --directory;
    static constexpr wchar_t suffix[] = L"SorceryFontHook\\SorceryFontHook.dll";
    if (!directory || directory + _countof(suffix) > capacity) return false;
    for (DWORD index = 0; index < _countof(suffix); ++index) path[directory + index] = suffix[index];
    const DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

DWORD WINAPI load_hook(void* path) noexcept {
    LoadLibraryExW(static_cast<LPCWSTR>(path), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    return 0;
}
}

// The first call resolves all slots outside DllMain. The tail jump passes
// the original stack straight through, including the private ByHandle ABI.
#define VERSION_FORWARD(name, offset, bytes) \
    extern "C" __declspec(naked) void proxy_##name() { \
        __asm { jmp dword ptr [version_targets + offset] } \
    } \
    __declspec(naked) void first_##name() { \
        __asm { call ensure_system_version } \
        __asm { test eax, eax } \
        __asm { jz failed } \
        __asm { jmp dword ptr [version_targets + offset] } \
        __asm { failed: ret bytes } \
    }
VERSION_EXPORTS(VERSION_FORWARD)
#undef VERSION_FORWARD

#define VERSION_INITIAL(name, offset, bytes) reinterpret_cast<void*>(&first_##name),
extern "C" {
void* version_targets[17] = { VERSION_EXPORTS(VERSION_INITIAL) };
}
#undef VERSION_INITIAL
#undef VERSION_EXPORTS

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(instance);
    static wchar_t hook_path[32768];
    if (!resolve_hook_path(hook_path, _countof(hook_path))) return TRUE;
    if (sfh::detail::is_high_dpi_enabled(hook_path)) enable_dpi_awareness();
    HMODULE pinned{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&load_hook), &pinned)) {
        const HANDLE worker = CreateThread(nullptr, 0, load_hook, hook_path, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
