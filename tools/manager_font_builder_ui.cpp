#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_font_builder_ui.h"

#include <dwrite_3.h>
#include <shobjidl.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <utility>

namespace sfh::launcher {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

void CustomFontViewState::FillPreset(int preset, const fs::path& file) {
    if (preset < 0 || preset > 3) return;
    const auto catalog = FontProfileCatalog();
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        const bool match = preset == 3 ||
            (preset == 0 && catalog[i].in_body_preset) ||
            (preset == 1 && catalog[i].in_ui_preset) ||
            (preset == 2 && catalog[i].in_choice_preset);
        if (match) sources[i] = file;
    }
}

std::vector<FontProfileAssignment> CustomFontViewState::Assignments() const {
    std::vector<FontProfileAssignment> assignments;
    const auto catalog = FontProfileCatalog();
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        if (!sources[i].empty()) assignments.push_back({catalog[i].profile_name, sources[i]});
    }
    return assignments;
}

bool PickCustomFontFile(HWND owner, fs::path& selected) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        return false;
    }
    constexpr COMDLG_FILTERSPEC filter{L"字体文件 (*.ttf; *.otf)", L"*.ttf;*.otf"};
    dialog->SetFileTypes(1, &filter);
    dialog->SetTitle(L"选择源字体");
    DWORD options{};
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    if (FAILED(dialog->Show(owner))) return false;
    ComPtr<IShellItem> item;
    PWSTR path{};
    if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) {
        return false;
    }
    const fs::path candidate(path);
    CoTaskMemFree(path);
    auto extension = candidate.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    if (extension != L".ttf" && extension != L".otf") {
        MessageBoxW(owner, L"请选择 .ttf 或 .otf 字体文件。", L"自定义字体", MB_OK | MB_ICONWARNING);
        return false;
    }
    selected = candidate;
    return true;
}

bool LoadCustomFontPreview(IDWriteFactory5* factory, IDWriteInMemoryFontFileLoader* loader,
                           const fs::path& file, ComPtr<IDWriteFontCollection1>& collection, std::wstring& family) {
    collection.Reset();
    family.clear();
    if (!factory || !loader) return false;

    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const std::streamoff size = input.tellg();
    if (size <= 0 || size > std::numeric_limits<UINT32>::max()) return false;
    const std::unique_ptr<char[]> bytes(new (std::nothrow) char[static_cast<std::size_t>(size)]);
    if (!bytes || !input.seekg(0) || !input.read(bytes.get(), size)) return false;

    ComPtr<IDWriteFontFile> font_file;
    ComPtr<IDWriteFontSetBuilder1> builder;
    ComPtr<IDWriteFontSet> set;
    ComPtr<IDWriteFontCollection1> preview;
    if (FAILED(loader->CreateInMemoryFontFileReference(factory, bytes.get(), static_cast<UINT32>(size),
                                                       nullptr, &font_file)) ||
        FAILED(factory->CreateFontSetBuilder(&builder)) || FAILED(builder->AddFontFile(font_file.Get())) ||
        FAILED(builder->CreateFontSet(&set)) ||
        FAILED(factory->CreateFontCollectionFromFontSet(set.Get(), &preview))) {
        return false;
    }

    ComPtr<IDWriteFontFamily1> font_family;
    ComPtr<IDWriteLocalizedStrings> names;
    UINT32 length{};
    if (preview->GetFontFamilyCount() == 0 || FAILED(preview->GetFontFamily(0, &font_family)) ||
        FAILED(font_family->GetFamilyNames(&names)) || FAILED(names->GetStringLength(0, &length)) || length == 0) {
        return false;
    }
    std::wstring name(length + 1, L'\0');
    if (FAILED(names->GetString(0, name.data(), length + 1))) return false;
    name.resize(length);
    collection = std::move(preview);
    family = std::move(name);
    return true;
}

}  // namespace sfh::launcher
