#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "launcher_manager_ui.h"

#include <filesystem>

int wmain() {
    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length && length < executable.size()) {
        executable.resize(length);
        const auto root = std::filesystem::path(executable).parent_path();
        const auto attributes = GetFileAttributesW((root / sfh::launcher::kGameFilename).c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
            return sfh::launcher::RunManager(root.wstring());
    }
    MessageBoxW(nullptr, L"请把 SorceryFontHook Settings.exe 放到 Sorcery!.exe 所在目录。",
                L"SorceryFontHook Settings", MB_OK | MB_ICONERROR);
    return 2;
}
