#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_overlay_ops.h"
#include "manager_font_builder_ui.h"
#include "sfh/win32_handle.h"

#include <algorithm>
#include <fstream>
#include <set>
#include <vector>

namespace sfh::launcher {
namespace fs = std::filesystem;

bool ReadVectorFontProfiles(const fs::path& vector_root, VectorFontPreviewDefaults& defaults,
                            std::vector<VectorFontPreviewSource>* fallbacks);

namespace {
bool ValidDll(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS32 nt{};
    if (!file.read(reinterpret_cast<char*>(&dos), sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
    file.seekg(dos.e_lfanew);
    return file.read(reinterpret_cast<char*>(&nt), sizeof(nt)) && nt.Signature == IMAGE_NT_SIGNATURE &&
           nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386 && (nt.FileHeader.Characteristics & IMAGE_FILE_DLL) &&
           nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
}

bool ValidLocale(const fs::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= 0 || size > 128 * 1024 * 1024) return false;
    std::string data(static_cast<size_t>(size), '\0');
    return file.seekg(0).read(data.data(), size) && IsCurrentLocalePak(data);
}

bool ValidFont(IDWriteFactory* factory, const fs::path& path) {
    Microsoft::WRL::ComPtr<IDWriteFontFile> file;
    BOOL supported{};
    DWRITE_FONT_FILE_TYPE type{};
    DWRITE_FONT_FACE_TYPE face{};
    UINT32 count{};
    return factory && SUCCEEDED(factory->CreateFontFileReference(path.c_str(), nullptr, &file)) &&
           SUCCEEDED(file->Analyze(&supported, &type, &face, &count)) && supported && count;
}
}

bool IsOverlayEnabled(const fs::path& game_root) {
    const auto attributes = GetFileAttributesW((game_root / L"version.dll").c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool EnableOverlay(const fs::path& game_root, std::wstring& error) {
    error.clear();
    const auto hook = game_root / L"SorceryFontHook";
    const auto ini = hook / L"mods/SorceryFontHook.ini";
    const auto defaults = hook / L"defaults/mods/SorceryFontHook.ini";
    const auto proxy = game_root / L"version.dll";
    const auto disabled = hook / L"version.dll.disabled";
    const auto backup = hook / L"defaults/version.dll";
    const auto fonts = hook / L"mods/fonts/vector";
    const auto manifest = fonts / L"font-profiles.tsv";
    const auto pak = hook / L"localization/locale.sfhpak";
    const auto dll = hook / L"SorceryFontHook.dll";
    const auto missing = [&](const fs::path& path) {
        error += L"\r\n" + path.lexically_relative(game_root).wstring();
    };
    const bool installed = ValidDll(proxy);
    const bool has_backup = ValidDll(backup);
    if (!installed && !has_backup && !ValidDll(disabled) && !ValidDll(hook / L"version.dll")) missing(proxy);
    if (!ValidDll(dll)) missing(dll);
    if (!ValidLocale(pak)) missing(pak);
    std::ifstream packaged(defaults, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(packaged), {}};
    if (text.find("[general]") == text.npos || text.find("[fonts]") == text.npos) missing(defaults);
    VectorFontPreviewDefaults profiles{};
    std::vector<VectorFontPreviewSource> fallbacks;
    if (!ReadVectorFontProfiles(fonts, profiles, &fallbacks) ||
        std::ranges::any_of(profiles, [](const auto& profile) { return profile.file.empty(); })) {
        missing(manifest);
    } else {
        std::set<fs::path> files;
        for (const auto& profile : profiles) files.insert(profile.file);
        for (const auto& fallback : fallbacks) files.insert(fallback.file);
        Microsoft::WRL::ComPtr<IDWriteFactory> factory;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(factory.GetAddressOf()));
        for (const auto& file : files) if (!ValidFont(factory.Get(), file)) missing(file);
    }
    if (!error.empty()) {
        error.insert(0, L"请重新解压汉化包，以下文件缺失或损坏：");
        return false;
    }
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
    if (installed) return true;
    if (!has_backup && ValidDll(disabled)) {
        if (MoveFileExW(disabled.c_str(), proxy.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    } else {
        const auto source = has_backup ? backup : hook / L"version.dll";
        if (CopyFileW(source.c_str(), proxy.c_str(), FALSE)) {
            DeleteFileW(disabled.c_str());
            return true;
        }
    }
    error = L"无法放置 version.dll，Windows 错误码 " + std::to_wstring(GetLastError());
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
                     std::wstring& error, const std::function<void(double)>& progress) {
    error.clear();
    const auto root = game_root / L"SorceryFontHook";
    const auto suffix = L".sfh-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetCurrentThreadId()) + L"-" + std::to_wstring(GetTickCount64()) + L".tmp";
    std::vector<std::pair<fs::path, fs::path>> staged;
    staged.reserve(files.size());
    if (progress) progress(0.0);
    const auto count = static_cast<double>(files.size());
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
        if (progress) progress(0.8 * static_cast<double>(staged.size()) / count);
    }
    if (error.empty()) {
        std::size_t published = 0;
        for (const auto& [temporary, target] : staged) {
            if (!ReplaceFileW(target.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr) &&
                !(GetLastError() == ERROR_FILE_NOT_FOUND &&
                  MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))) {
                error = L"无法替换汉化包文件，Windows 错误码 " + std::to_wstring(GetLastError()) + L"：" + target.wstring();
                break;
            }
            ++published;
            if (progress && published < staged.size()) progress(0.8 + 0.2 * static_cast<double>(published) / count);
        }
    }
    for (const auto& item : staged) DeleteFileW(item.first.c_str());
    if (progress && error.empty()) progress(1.0);
    return error.empty();
}

}
