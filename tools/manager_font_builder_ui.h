#pragma once

#include "manager_font_builder.h"
#include "sfh/config.h"

#include <windows.h>
#ifdef DrawText
#undef DrawText
#endif
#include <d2d1.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace sfh::launcher {

struct CustomFontViewState {
    std::array<std::filesystem::path, 9> sources;
    std::size_t focus{};
    bool bitmap{};

    // Presets 0, 1, 2, and 3 fill body, UI, choices, and all slots, respectively.
    void FillPreset(int preset, const std::filesystem::path& file);
    std::vector<FontProfileAssignment> Assignments() const;
};

bool PickCustomFontFile(HWND owner, std::filesystem::path& selected);

struct SystemVectorFont {
    std::wstring label;
    std::wstring family;
    std::wstring search;
    bool chinese{};
};

struct VectorFontCollectionFace {
    std::wstring label;
    std::filesystem::path file;
    UINT32 face_index{};
};

std::vector<SystemVectorFont> EnumerateSystemVectorFonts(IDWriteFactory5* factory);
std::vector<VectorFontCollectionFace> InspectFontCollectionFaces(IDWriteFactory5* factory,
                                                                const std::filesystem::path& file);
std::vector<VectorFontCollectionFace> InspectFontCollectionFaces(IDWriteFactory5* factory,
                                                                const SystemVectorFont& font);

struct VectorFontPreviewSource {
    std::filesystem::path file;
    std::wstring system_family;
    UINT32 face_index{};
    bool bold{};
    bool italic{};
};

using VectorFontPreviewDefaults = std::array<VectorFontPreviewSource, vector_font_profiles.size()>;

// In vector_font_profiles order. Missing or invalid entries have no source.
VectorFontPreviewDefaults LoadVectorFontPreviewDefaults(const std::filesystem::path& game_root);

// An override replaces the source and keeps the slot's bold and italic requirements.
VectorFontPreviewSource ResolveVectorFontPreviewSource(const VectorFontPreviewDefaults& defaults,
                                                     std::size_t slot, const std::filesystem::path& game_root,
                                                     const VectorFontBinding* binding = nullptr);

struct VectorFontPreviewDrawFaces {
    Microsoft::WRL::ComPtr<IDWriteFontFaceReference> source;
    Microsoft::WRL::ComPtr<IDWriteFontFace> simulated;
};

struct VectorFontPreview {
    Microsoft::WRL::ComPtr<IDWriteFontCollection1> collection;
    std::wstring family;
    DWRITE_FONT_WEIGHT weight{DWRITE_FONT_WEIGHT_NORMAL};
    DWRITE_FONT_STYLE style{DWRITE_FONT_STYLE_NORMAL};
    DWRITE_FONT_STRETCH stretch{DWRITE_FONT_STRETCH_NORMAL};
    VectorFontPreviewDrawFaces draw_faces;
};

// Pass the returned attributes to CreateTextFormat. On failure, preview is cleared.
bool LoadVectorFontPreview(IDWriteFactory5* factory, const VectorFontPreviewSource& source,
                           VectorFontPreview& preview);

// Draws a plain preview sample when collection matching cannot simulate the exact face.
HRESULT DrawVectorFontPreviewSample(IDWriteFactory* factory, ID2D1RenderTarget* target,
                                   std::wstring_view text, IDWriteTextFormat* format,
                                   const D2D1_RECT_F& rect, ID2D1Brush* brush,
                                   const VectorFontPreviewDrawFaces& faces);

bool LoadVectorFontPreview(IDWriteFactory5* factory, const std::wstring& system_family,
                           const std::filesystem::path& file, UINT32 face_index,
                           Microsoft::WRL::ComPtr<IDWriteFontCollection1>& collection, std::wstring& family);

// Keep loader registered while using the preview. On failure, both outputs are cleared.
bool LoadCustomFontPreview(IDWriteFactory5* factory, IDWriteInMemoryFontFileLoader* loader,
                           const std::filesystem::path& file,
                           Microsoft::WRL::ComPtr<IDWriteFontCollection1>& collection, std::wstring& family);

}  // namespace sfh::launcher
