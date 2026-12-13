#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <stdlib.h>

// Win32 ABI tail jumps preserve every argument and return value, including
// the undocumented GetFileVersionInfoByHandle signature.
extern "C" {
FARPROC version_targets[17] = {};
}

namespace {
constexpr const char* export_names[] = {
    "GetFileVersionInfoA", "GetFileVersionInfoByHandle", "GetFileVersionInfoExA",
    "GetFileVersionInfoExW", "GetFileVersionInfoSizeA", "GetFileVersionInfoSizeExA",
    "GetFileVersionInfoSizeExW", "GetFileVersionInfoSizeW", "GetFileVersionInfoW",
    "VerFindFileA", "VerFindFileW", "VerInstallFileA", "VerInstallFileW",
    "VerLanguageNameA", "VerLanguageNameW", "VerQueryValueA", "VerQueryValueW",
};

// This private API uses four stdcall arguments on x86 Windows. Wine's
// version.spec omits it. Keep the export callable when that API is absent.
BOOL WINAPI unavailable_version_info_by_handle(DWORD, HANDLE, LPVOID* data, LPDWORD size) noexcept {
    if (data) *data = nullptr;
    if (size) *size = 0;
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

bool load_system_version() noexcept {
    wchar_t path[MAX_PATH];
    const UINT count = GetSystemDirectoryW(path, MAX_PATH);
    constexpr wchar_t suffix[] = L"\\version.dll";
    if (!count || count + _countof(suffix) > MAX_PATH) return false;
    for (UINT index = 0; index < _countof(suffix); ++index) path[count + index] = suffix[index];
    const HMODULE system = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!system) return false;
    for (unsigned index = 0; index < _countof(export_names); ++index) {
        version_targets[index] = GetProcAddress(system, export_names[index]);
        if (!version_targets[index] && index == 1) {
            version_targets[index] = reinterpret_cast<FARPROC>(&unavailable_version_info_by_handle);
        }
        if (!version_targets[index]) return false;
    }
    return true;
}

DWORD WINAPI load_hook(void*) noexcept {
    // The executable fixes the game directory even when Steam changes cwd.
    static wchar_t path[32768];
    const DWORD count = GetModuleFileNameW(nullptr, path, _countof(path));
    if (!count || count >= _countof(path)) return 0;
    DWORD directory = count;
    while (directory && path[directory - 1] != wchar_t{92} && path[directory - 1] != L'/') --directory;
    constexpr wchar_t suffix[] = L"SorceryFontHook\\SorceryFontHook.dll";
    if (!directory || directory + _countof(suffix) > _countof(path)) return 0;
    for (DWORD index = 0; index < _countof(suffix); ++index) path[directory + index] = suffix[index];
    // An absent optional hook leaves the real version API fully usable.
    const DWORD attributes = GetFileAttributesW(path);
    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    return 0;
}
}

#define VERSION_FORWARD(name, offset) \
    extern "C" __declspec(naked) void proxy_##name() { \
        __asm { jmp dword ptr [version_targets + offset] } \
    }

VERSION_FORWARD(GetFileVersionInfoA, 0)
VERSION_FORWARD(GetFileVersionInfoByHandle, 4)
VERSION_FORWARD(GetFileVersionInfoExA, 8)
VERSION_FORWARD(GetFileVersionInfoExW, 12)
VERSION_FORWARD(GetFileVersionInfoSizeA, 16)
VERSION_FORWARD(GetFileVersionInfoSizeExA, 20)
VERSION_FORWARD(GetFileVersionInfoSizeExW, 24)
VERSION_FORWARD(GetFileVersionInfoSizeW, 28)
VERSION_FORWARD(GetFileVersionInfoW, 32)
VERSION_FORWARD(VerFindFileA, 36)
VERSION_FORWARD(VerFindFileW, 40)
VERSION_FORWARD(VerInstallFileA, 44)
VERSION_FORWARD(VerInstallFileW, 48)
VERSION_FORWARD(VerLanguageNameA, 52)
VERSION_FORWARD(VerLanguageNameW, 56)
VERSION_FORWARD(VerQueryValueA, 60)
VERSION_FORWARD(VerQueryValueW, 64)

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(instance);
    if (!load_system_version()) return FALSE;
    HMODULE pinned{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&load_hook), &pinned)) {
        const HANDLE worker = CreateThread(nullptr, 0, load_hook, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
