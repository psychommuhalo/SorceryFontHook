#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string>

namespace {
bool QueryCurrentModulePath(std::wstring& path) {
    for (DWORD capacity = MAX_PATH; capacity <= 32768; capacity *= 2) {
        std::wstring buffer(capacity, L'\0');
        const DWORD written = GetModuleFileNameW(nullptr, buffer.data(), capacity);
        if (written == 0) return false;
        if (written < capacity - 1) {
            buffer.resize(written);
            path = std::move(buffer);
            return true;
        }
    }
    return false;
}
}  // namespace

int wmain() {
    std::wstring self_path;
    if (!QueryCurrentModulePath(self_path)) {
        MessageBoxW(nullptr, L"无法确定卸载程序所在目录。", L"Sorcery! 汉化卸载",
                    MB_OK | MB_ICONERROR);
        return 2;
    }
    const auto slash = self_path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        MessageBoxW(nullptr, L"无法确定卸载程序所在目录。", L"Sorcery! 汉化卸载",
                    MB_OK | MB_ICONERROR);
        return 2;
    }
    const std::wstring installer_path = self_path.substr(0, slash + 1) + L"Install SorceryFontHook.exe";
    const DWORD attrs = GetFileAttributesW(installer_path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES ||
        (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        MessageBoxW(nullptr,
                    L"未找到同目录下的 Install SorceryFontHook.exe，请确认汉化包解压完整。",
                    L"Sorcery! 汉化卸载", MB_OK | MB_ICONERROR);
        return 2;
    }

    std::wstring command_line = L"\"" + installer_path + L"\" --uninstall";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(installer_path.c_str(), command_line.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, nullptr, &startup, &process)) {
        MessageBoxW(nullptr, L"无法启动 Install SorceryFontHook.exe 执行卸载。",
                    L"Sorcery! 汉化卸载", MB_OK | MB_ICONERROR);
        return 3;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(exit_code);
}
