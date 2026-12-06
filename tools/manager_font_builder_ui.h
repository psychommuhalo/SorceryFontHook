#pragma once

#include "manager_font_builder.h"

#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

struct IDWriteFactory5;
struct IDWriteInMemoryFontFileLoader;
struct IDWriteFontCollection1;

namespace sfh::launcher {

struct CustomFontViewState {
    std::array<std::filesystem::path, 9> sources;
    std::size_t focus{};
    bool bitmap{};

    // Presets 0, 1, and 2 fill body, body and choices, and all slots, respectively.
    void FillPreset(int preset, const std::filesystem::path& file);
    std::vector<FontProfileAssignment> Assignments() const;
};

bool PickCustomFontFile(HWND owner, std::filesystem::path& selected);

// Keep loader registered while using the preview. On failure, both outputs are cleared.
bool LoadCustomFontPreview(IDWriteFactory5* factory, IDWriteInMemoryFontFileLoader* loader,
                           const std::filesystem::path& file,
                           Microsoft::WRL::ComPtr<IDWriteFontCollection1>& collection, std::wstring& family);

}  // namespace sfh::launcher
