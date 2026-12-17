#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_overlay_ops.h"
#include "sfh/win32_handle.h"

#include <vector>

namespace sfh::launcher {
namespace fs = std::filesystem;

bool IsOverlayEnabled(const fs::path& game_root) {
    const auto attributes = GetFileAttributesW((game_root / L"version.dll").c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool EnableOverlay(const fs::path& game_root, std::wstring& error) {
    if (IsOverlayEnabled(game_root)) return true;
    const auto hook = game_root / L"SorceryFontHook";
    const auto ini = hook / L"mods/SorceryFontHook.ini";
    const auto defaults = hook / L"defaults/mods/SorceryFontHook.ini";
    const auto proxy = game_root / L"version.dll";
    std::error_code ec;
    fs::create_directories(ini.parent_path(), ec);
    if (ec) {
        error = L"无法创建设置目录：" + ini.parent_path().wstring();
        return false;
    }
    if (!CopyFileW(defaults.c_str(), ini.c_str(), TRUE)) {
        const auto code = GetLastError();
        const auto attributes = GetFileAttributesW(ini.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            error = L"无法写入默认设置，Windows 错误码 " + std::to_wstring(code);
            return false;
        }
    }
    if (MoveFileExW((hook / L"version.dll.disabled").c_str(), proxy.c_str(), 0)) return true;
    auto code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND) {
        if (CopyFileW((hook / L"version.dll").c_str(), proxy.c_str(), TRUE)) return true;
        code = GetLastError();
    }
    error = L"无法放置 version.dll，Windows 错误码 " + std::to_wstring(code);
    return false;
}

bool DisableOverlay(const fs::path& game_root, std::wstring& error) {
    const auto disabled = game_root / L"SorceryFontHook/version.dll.disabled";
    if (MoveFileExW((game_root / L"version.dll").c_str(), disabled.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    const auto code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND) return true;
    error = L"无法停用 version.dll，Windows 错误码 " + std::to_wstring(code);
    return false;
}

bool CommitLocalePak(const fs::path& game_root, std::span<const std::pair<fs::path, std::string>> files,
                     std::wstring& error) {
    error.clear();
    const auto root = game_root / L"SorceryFontHook";
    const auto suffix = L".sfh-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetCurrentThreadId()) + L"-" + std::to_wstring(GetTickCount64()) + L".tmp";
    std::vector<std::pair<fs::path, fs::path>> staged;
    staged.reserve(files.size());
    for (const auto& [relative, bytes] : files) {
        const auto target = root / relative;
        auto directory = game_root;
        bool ready = true;
        for (const auto& component : target.parent_path().lexically_relative(game_root)) {
            directory /= component;
            if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                ready = false;
                break;
            }
            const auto attributes = GetFileAttributesW(directory.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                ready = false;
                break;
            }
        }
        if (!ready) {
            error = L"无法使用汉化包目标目录：" + directory.wstring();
            break;
        }
        const auto attributes = GetFileAttributesW(target.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            error = L"汉化包目标必须是普通文件：" + target.wstring();
            break;
        }
        auto temporary = target.wstring() + suffix;
        UniqueHandle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) {
            error = L"无法创建汉化包临时文件：" + target.wstring();
            break;
        }
        staged.emplace_back(std::move(temporary), target);
        DWORD written{};
        if (!WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
            written != bytes.size() || !FlushFileBuffers(file.get())) {
            error = L"无法写入汉化包临时文件：" + target.wstring();
            break;
        }
    }
    if (error.empty()) {
        for (const auto& [temporary, target] : staged) {
            if (ReplaceFileW(target.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr)) continue;
            if (GetLastError() == ERROR_FILE_NOT_FOUND &&
                MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) continue;
            error = L"无法替换汉化包文件，Windows 错误码 " + std::to_wstring(GetLastError()) + L"：" + target.wstring();
            break;
        }
    }
    for (const auto& item : staged) DeleteFileW(item.first.c_str());
    return error.empty();
}

}
