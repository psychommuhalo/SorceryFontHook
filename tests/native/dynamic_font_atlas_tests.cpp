#include "sfh/dynamic_font_atlas.h"
#include "sfh/atlas_image.h"
#include "sfh/msdf_generator.h"
#include "../../runtime/src/outline_bold.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <string>
#include <type_traits>
#include <utility>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <GL/gl.h>
#include <dwrite_3.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_LCD_FILTER_H
#include FT_MODULE_H
#include FT_OUTLINE_H
#include <wrl/client.h>
#include "native_test_paths.h"

namespace {

using Pixels = std::vector<std::uint8_t>;
using Microsoft::WRL::ComPtr;
constexpr auto page_size = sfh::DynamicFontAtlas::page_size;
constexpr float raster_em = static_cast<float>(sfh::DynamicFontAtlas::raster_em);
constexpr float max_pixel_em = sfh::DynamicFontAtlas::max_pixel_em;
constexpr float pixel_range = 8.0f;
constexpr int border = 6;
constexpr size_t page_bytes = size_t(page_size) * page_size * 4;
constexpr size_t pixel_page_bytes = size_t(page_size) * page_size;
constexpr std::array<std::uint32_t, 7> cjk_punctuation{0x00b7, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2026};
static_assert(raster_em == 64.0f && max_pixel_em == 128.0f);
static_assert(sfh::DynamicFontAtlas::distance_range == pixel_range);
constexpr std::array<std::uint32_t, 8> complex{0x8d62, 0x66e6, 0x9b13, 0x9e9f, 0x9e70, 0x99a8, 0x56ca, 0x61ff};

const auto font_directory = std::filesystem::path(__FILEW__).parent_path().parent_path().parent_path()
    / L"config" / L"font-shared";
const auto cjk_font = font_directory / L"ChillDuanHeiSongPro_Regular.otf";

struct WesternFixture {
    static constexpr std::uint16_t side = 32;
    static constexpr sfh::DiskGlyph a{'A', 7, 1, -7, 5, -4, 5, 7, 0};
    static constexpr sfh::DiskGlyph space{' ', 4, 0, 0, 0, 0, 5, 7, 0};
    static constexpr sfh::DiskGlyph nbsp{0x00a0, 4, 0, 0, 0, 0, 5, 7, 0};
    sfh::ParseResult source;
    Pixels coverage;

    explicit WesternFixture(std::uint16_t units_per_em = 16, float uv_scale = 1.0f) : coverage(side * side, 0) {
        sfh::DiskHeader header{};
        std::memcpy(header.magic, "fontex02", 8);
        constexpr std::array glyphs{a, space, nbsp};
        header.glyph_count = static_cast<std::uint16_t>(glyphs.size());
        header.line_height = 16;
        header.baseline = 12;
        header.padding = 2;
        header.units_per_em = units_per_em;
        header.atlas_size = side;
        header.uv_scale = uv_scale;
        std::array<std::byte, sizeof(header) + sizeof(glyphs)> bytes{};
        std::memcpy(bytes.data(), &header, sizeof(header));
        std::memcpy(bytes.data() + sizeof(header), glyphs.data(), sizeof(glyphs));
        source = sfh::parse_font(bytes, {side, side});
        SFH_REQUIRE(source.ok());
        for (unsigned y = 0; y < 3; ++y) {
            for (unsigned x = 0; x < 4; ++x) {
                coverage[(y + a.texture_y) * side + x + a.texture_x] = static_cast<std::uint8_t>(71 + 17 * y + x);
            }
        }
    }

    sfh::DynamicWesternFont western() const { return {*source.font, coverage}; }
};

// Match the calibrated CJK and Western em with layout units finer than 0.05 px.
constexpr std::uint16_t pixel_layout_em = 4096;
constexpr float pixel_fixture_uv = raster_em / pixel_layout_em;

sfh::DynamicFontAtlasOptions atlas_options() {
    sfh::DynamicFontAtlasOptions options;
    options.primary.file = cjk_font;
    options.calibration = sfh::DynamicFontCalibration{raster_em, 0.0f};
    return options;
}

template <class Function>
Function graphics_function(HMODULE module, const char* name) {
    const auto function = GetProcAddress(module, name);
    SFH_REQUIRE(function);
    return std::bit_cast<Function>(function);
}

ComPtr<IDWriteFontFace> open_face(const std::filesystem::path& path, UINT32 index = 0) {
    ComPtr<IDWriteFactory> factory;
    SFH_REQUIRE(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf()))));
    ComPtr<IDWriteFontFile> file;
    SFH_REQUIRE(SUCCEEDED(factory->CreateFontFileReference(path.c_str(), nullptr, &file)));
    BOOL supported{};
    DWRITE_FONT_FILE_TYPE file_type{};
    DWRITE_FONT_FACE_TYPE face_type{};
    UINT32 count{};
    SFH_REQUIRE(SUCCEEDED(file->Analyze(&supported, &file_type, &face_type, &count)));
    SFH_REQUIRE(supported && index < count);
    auto* files = file.Get();
    ComPtr<IDWriteFontFace> face;
    SFH_REQUIRE(SUCCEEDED(factory->CreateFontFace(face_type, 1, &files, index,
        DWRITE_FONT_SIMULATIONS_NONE, &face)));
    return face;
}

UINT16 glyph_index(IDWriteFontFace& face, std::uint32_t cp) {
    UINT16 index{};
    SFH_REQUIRE(SUCCEEDED(face.GetGlyphIndices(&cp, 1, &index)) && index != 0);
    return index;
}

void require_msdf(const sfh::MsdfBitmap& bitmap) {
    static_assert(std::is_integral_v<decltype(bitmap.left)> && std::is_integral_v<decltype(bitmap.top)>);
    static_assert(std::is_integral_v<decltype(bitmap.width)> && std::is_integral_v<decltype(bitmap.height)>);
    SFH_REQUIRE(bitmap.width > 0 && bitmap.height > 0);
    SFH_REQUIRE(bitmap.rgba.size() == size_t(bitmap.width + 2 * border) *
        (bitmap.height + 2 * border) * 4);
    bool colored{}, inside{}, outside{}, true_distance{};
    for (size_t i = 0; i < bitmap.rgba.size(); i += 4) {
        const auto r = bitmap.rgba[i];
        const auto g = bitmap.rgba[i + 1];
        const auto b = bitmap.rgba[i + 2];
        const auto a = bitmap.rgba[i + 3];
        const auto median = std::max(std::min(r, g), std::min(std::max(r, g), b));
        colored |= r != g || g != b;
        inside |= median > 128 && a > 128;
        outside |= median < 128 && a < 128;
        true_distance |= median != a;
    }
    SFH_REQUIRE(colored && inside && outside && true_distance);
}

void require_layout(const sfh::Glyph& actual, const sfh::Glyph& original) {
    SFH_REQUIRE(actual.codepoint == original.codepoint && actual.x_advance == original.x_advance);
    SFH_REQUIRE(actual.offset_x == original.offset_x && actual.offset_y == original.offset_y);
    SFH_REQUIRE(actual.box_right == original.box_right && actual.box_bottom == original.box_bottom);
    SFH_REQUIRE(actual.tail == original.tail);
}

void require_engine_axis(int origin, int ink_extent, int layout_extent, float uv) {
    // AP_Font_Run rounds up the UV extent, extends by four, then the shader samples +/-0.5.
    const auto engine_extent = static_cast<int>(std::ceil(layout_extent * uv));
    SFH_REQUIRE(engine_extent > 0);
    for (int half_texel = -8; half_texel <= 2 * (engine_extent + 4); ++half_texel) {
        for (const float shader_offset : {-0.5f, 0.5f}) {
            const auto first = static_cast<int>(std::floor(half_texel * 0.5f + shader_offset - 0.5f));
            SFH_REQUIRE(first >= -border && first + 1 < ink_extent + border);
            SFH_REQUIRE(origin + first >= 0 && origin + first + 1 < page_size);
        }
    }
}

void require_tile(const Pixels& page, const sfh::Glyph& glyph, float uv,
                  const sfh::MsdfBitmap& reference) {
    SFH_REQUIRE(page.size() == page_bytes && glyph.texture_x / page_size == 4);
    SFH_REQUIRE(glyph.texture_y < page_size);
    const int x = glyph.texture_x % page_size;
    const int y = glyph.texture_y % page_size;
    const int width = reference.width + 2 * border;
    const int height = reference.height + 2 * border;
    SFH_REQUIRE(x >= border && y >= border);
    SFH_REQUIRE(x - border + width <= page_size && y - border + height <= page_size);
    SFH_REQUIRE(reference.rgba.size() == size_t(width) * height * 4);
    for (int row = 0; row < height; ++row) {
        for (int column = 0; column < width; ++column) {
            const auto actual = (size_t(y - border + row) * page_size + x - border + column) * 4;
            const auto expected = (size_t(row) * width + column) * 4;
            for (size_t channel = 0; channel < 4; ++channel) {
                SFH_REQUIRE(page[actual + channel] == reference.rgba[expected + channel]);
            }
        }
    }
    require_engine_axis(x, reference.width, glyph.box_right - glyph.offset_x, uv);
    require_engine_axis(y, reference.height, glyph.box_bottom - glyph.offset_y, uv);
}

struct ReleaseProfile {
    const char* name;
    const char8_t* file;
    sfh::DynamicFontCalibration calibration;
    bool bold, italic;
};

// Released vector calibrations are embedded so a checkout needs only the font inputs.
constexpr std::array<ReleaseProfile, 9> release_profiles{{
    {"Baskerville", u8"font-shared/京華老宋体GB.ttf", {86.0f, -7.466040435791019f}, false, false},
    {"Baskerville-Bold", u8"font-shared/京華老宋体GB.ttf", {81.0f, -7.115228210449217f}, true, false},
    {"Baskerville-BoldItalic", u8"font-shared/京華老宋体GB.ttf", {80.0f, -5.923359375f}, true, true},
    {"Baskerville-Italic", u8"font-profiles/Baskerville-Italic/CorpSrcWinSong-.4.ttf",
        {87.0f, -3.080824401855473f}, false, true},
    {"Helvetica", u8"font-profiles/Helvetica/FrexSansGB-Medium.ttf", {91.0f, -4.462886177062991f}, false, false},
    {"Helvetica-Bold", u8"font-shared/FrexSansGB-Bold.ttf", {86.0f, -4.661893562316898f}, false, false},
    {"Helvetica-Oblique", u8"font-shared/FrexSansGB-Bold.ttf", {88.0f, -3.528226119995118f}, false, true},
    {"Journal", u8"font-profiles/Journal/LikeJianJianTi-Regular-ntgt.ttf", {119.0f, 5.87962114715576f}, false, false},
    {"ShangriLaNF", u8"font-profiles/ShangriLaNF/XiaoLangTianQiong.ttf", {94.0f, -4.4148871994018535f}, false, false},
}};

sfh::DynamicFontAtlasOptions profile_options(const ReleaseProfile& profile) {
    auto options = atlas_options();
    options.primary.file = font_directory.parent_path() / std::filesystem::path(profile.file);
    if (!std::filesystem::is_regular_file(options.primary.file)) {
        const auto length = GetEnvironmentVariableW(L"SFH_H4_FONT_DIR", nullptr, 0);
        if (length) {
            std::wstring directory(length, L'\0');
            const auto written = GetEnvironmentVariableW(L"SFH_H4_FONT_DIR", directory.data(), length);
            SFH_REQUIRE(written > 0 && written < length);
            directory.resize(written);
            options.primary.file = std::filesystem::path(directory) / options.primary.file.filename();
        }
    }
    if (!std::filesystem::is_regular_file(options.primary.file))
        std::fwprintf(stderr, L"H4 missing font %ls; set SFH_H4_FONT_DIR to the released vector fonts\n",
            options.primary.file.c_str());
    SFH_REQUIRE(std::filesystem::is_regular_file(options.primary.file));
    options.calibration = profile.calibration;
    options.bold = profile.bold;
    options.italic = profile.italic;
    options.official_fallback.file = cjk_font;
    options.additional_fallbacks.push_back({font_directory / L"SorceryFallbackSymbols.ttf"});
    return options;
}

bool performance_enabled() {
    wchar_t value[8]{};
    return GetEnvironmentVariableW(L"SFH_H4_PERF", value, 8) == 1 && value[0] == L'1';
}

void require_readback(const Pixels& actual, const Pixels& expected,
                      std::span<const sfh::Glyph> glyphs, float uv) {
    SFH_REQUIRE(actual.size() == page_bytes && expected.size() == page_bytes);
    for (const auto& glyph : glyphs) {
        const int x = glyph.texture_x % page_size;
        const int y = glyph.texture_y % page_size;
        const auto width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv));
        const auto height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv));
        SFH_REQUIRE(width > 0 && height > 0);
        SFH_REQUIRE(x >= border && y >= border);
        SFH_REQUIRE(x + width + border <= page_size && y + height + border <= page_size);
        bool has_coverage{};
        for (int row = -border; row < height + border; ++row) {
            for (int column = -border; column < width + border; ++column) {
                const auto pixel = (size_t(y + row) * page_size + x + column) * 4;
                has_coverage |= expected[pixel] != 0;
                for (size_t channel = 0; channel < 4; ++channel) {
                    SFH_REQUIRE(actual[pixel + channel] == expected[pixel + channel]);
                }
            }
        }
        SFH_REQUIRE(has_coverage);
    }
}

void require_pixel_atlas(const sfh::DynamicFontAtlas& atlas, const Pixels& pixels, const sfh::Glyph& glyph) {
    SFH_REQUIRE(atlas.uses_pixel_coverage() && pixels.size() == pixel_page_bytes);
    SFH_REQUIRE(glyph.texture_x / page_size == 1 && glyph.texture_y < page_size);
    const int x = glyph.texture_x % page_size;
    const int y = glyph.texture_y;
    const float uv = atlas.header().uv_scale;
    const auto width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv));
    const auto height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv));
    SFH_REQUIRE(width > 0 && height > 0);
    require_engine_axis(x, width, glyph.box_right - glyph.offset_x, uv);
    require_engine_axis(y, height, glyph.box_bottom - glyph.offset_y, uv);
    bool has_ink{};
    for (int row = -border; row < height + border; ++row) {
        for (int column = -border; column < width + border; ++column) {
            const auto alpha = pixels[size_t(y + row) * page_size + x + column];
            const bool in_bounds = row >= 0 && row < height && column >= 0 && column < width;
            if (in_bounds) has_ink |= alpha > 0;
            else SFH_REQUIRE(alpha == 0);
        }
    }
    SFH_REQUIRE(has_ink);
}

struct GrayGlyph {
    int left{}, top{}, width{}, height{};
    Pixels alpha;
    unsigned ink{};

    int at(int x, int y) const {
        if (x < 0 || y < 0 || x >= width || y >= height) return 0;
        return alpha[size_t(y) * width + x];
    }
};

GrayGlyph gray_glyph(const sfh::DynamicFontAtlas& atlas, const Pixels& page, const sfh::Glyph& glyph) {
    require_pixel_atlas(atlas, page, glyph);
    const float uv = atlas.header().uv_scale;
    const auto snapped = [](float value) {
        SFH_REQUIRE(std::abs(value - std::round(value)) < 0.05f);
        return static_cast<int>(std::round(value));
    };
    GrayGlyph result;
    result.left = snapped(glyph.offset_x * uv);
    result.top = snapped(glyph.offset_y * uv);
    const float width = (glyph.box_right - glyph.offset_x) * uv;
    const float height = (glyph.box_bottom - glyph.offset_y) * uv;
    result.width = snapped(width);
    result.height = snapped(height);
    SFH_REQUIRE(result.width == std::ceil(width) && result.height == std::ceil(height));
    result.alpha.reserve(size_t(result.width) * result.height);
    for (int y = 0; y < result.height; ++y) {
        const auto offset = size_t(glyph.texture_y + y) * page_size + glyph.texture_x % page_size;
        for (int x = 0; x < result.width; ++x) {
            const auto alpha = page[offset + x];
            result.alpha.push_back(alpha);
            result.ink += alpha;
        }
    }
    return result;
}

// FreeType 2.13.3 (FreeType License). Compare atlas glyphs to an independent
// face with optional horizontal-stroke support and hinting.
struct ReferenceFace {
    Pixels bytes;
    FT_Library library{};
    FT_Face face{};

    explicit ReferenceFace(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary);
        bytes.resize(static_cast<size_t>(std::filesystem::file_size(path)));
        SFH_REQUIRE(file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
        SFH_REQUIRE(!FT_Init_FreeType(&library));
        SFH_REQUIRE(!FT_New_Memory_Face(library, bytes.data(), static_cast<FT_Long>(bytes.size()), 0, &face));
        constexpr FT_Bool disabled = true;
        SFH_REQUIRE(!FT_Property_Set(library, "autofitter", "no-stem-darkening", &disabled));
        SFH_REQUIRE(!FT_Library_SetLcdFilter(library, FT_LCD_FILTER_DEFAULT));
    }

    ~ReferenceFace() {
        FT_Done_Face(face);
        FT_Done_FreeType(library);
    }
    ReferenceFace(const ReferenceFace&) = delete;
    ReferenceFace& operator=(const ReferenceFace&) = delete;

    GrayGlyph raster(std::uint32_t cp, float em, bool support = true, bool hint = true) const {
        SFH_REQUIRE(!FT_Set_Char_Size(face, 0, std::lround(em * 64.f), 72, 72));
        const auto index = FT_Get_Char_Index(face, cp);
        SFH_REQUIRE(index);
        const auto flags = FT_LOAD_NO_BITMAP | (hint ? FT_LOAD_TARGET_LIGHT : FT_LOAD_NO_HINTING);
        SFH_REQUIRE(!FT_Load_Glyph(face, index, flags));
        const auto slot = face->glyph;
        if (support && slot->outline.n_points) {
            const float t = std::clamp((em - 16.f) / 24.f, 0.f, 1.f);
            const auto half = std::lround(5.f * (1.f - t * t * (3.f - 2.f * t)));
            if (half) {
                SFH_REQUIRE(!FT_Outline_EmboldenXY(&slot->outline, 0, 2 * half));
                FT_Outline_Translate(&slot->outline, 0, -half);
            }
        }
        SFH_REQUIRE(!FT_Render_Glyph(slot, FT_RENDER_MODE_LCD));
        const auto& bitmap = slot->bitmap;
        SFH_REQUIRE(bitmap.pixel_mode == FT_PIXEL_MODE_LCD && bitmap.width % 3 == 0);
        GrayGlyph mask{slot->bitmap_left, -slot->bitmap_top, static_cast<int>(bitmap.width / 3),
                       static_cast<int>(bitmap.rows), {}};
        for (int y = 0; y < mask.height; ++y) {
            const auto* row = bitmap.buffer + y * bitmap.pitch;
            for (int x = 0; x < mask.width; ++x) {
                const auto* rgb = row + 3 * x;
                const auto gray = static_cast<std::uint8_t>((rgb[0] + rgb[1] + rgb[2] + 1) / 3);
                mask.alpha.push_back(gray);
                mask.ink += gray;
            }
        }
        return mask;
    }
};

void require_same_mask(const GrayGlyph& actual, const GrayGlyph& expected) {
    SFH_REQUIRE(actual.left == expected.left && actual.top == expected.top);
    SFH_REQUIRE(actual.width == expected.width && actual.height == expected.height);
    SFH_REQUIRE(actual.alpha == expected.alpha);
}

// Sample the middle of the horizontal strokes, away from serifs and vertical stems.
std::vector<int> stroke_peaks(const GrayGlyph& mask) {
    std::vector<int> peaks;
    int peak{};
    for (int y = 0; y <= mask.height; ++y) {
        const int x = mask.width / 2;
        const int value = (mask.at(x - 1, y) + mask.at(x, y) + mask.at(x + 1, y)) / 3;
        if (value > 12) peak = std::max(peak, value);
        else if (peak) {
            peaks.push_back(peak);
            peak = 0;
        }
    }
    return peaks;
}

void require_local_expansion(const GrayGlyph& plain, const GrayGlyph& bold) {
    SFH_REQUIRE(bold.ink > plain.ink);
    // Match the two masks in baseline space, allowing for the optical shift.
    const int dx = bold.left - plain.left;
    const int dy = bold.top - plain.top;
    for (int y = 0; y < bold.height; ++y) {
        for (int x = 0; x < bold.width; ++x) {
            if (bold.at(x, y) < 96) continue;
            bool near_ink{};
            for (int row = y + dy - 1; row <= y + dy + 1; ++row) {
                for (int col = x + dx - 2; col <= x + dx + 1; ++col)
                    near_ink |= plain.at(col, row) != 0;
            }
            SFH_REQUIRE(near_ink);
        }
    }
    // A solid stroke must not acquire a hole where its expanded contours overlap.
    for (int y = 0; y < plain.height; ++y) {
        for (int x = 0; x < plain.width; ++x) {
            if (plain.at(x, y) >= 224)
                SFH_REQUIRE(std::max(bold.at(x - dx, y - dy), bold.at(x - dx + 1, y - dy)) >= 96);
        }
    }
}

int physical_advance(IDWriteFontFace& face, std::uint32_t cp, float em) {
    const auto index = glyph_index(face, cp);
    DWRITE_GLYPH_METRICS glyph{};
    DWRITE_FONT_METRICS font{};
    face.GetMetrics(&font);
    SFH_REQUIRE(font.designUnitsPerEm && SUCCEEDED(face.GetDesignGlyphMetrics(&index, 1, &glyph, FALSE)));
    return static_cast<int>(std::round(static_cast<float>(glyph.advanceWidth) * em / font.designUnitsPerEm));
}

void require_physical_advance(const sfh::Glyph& glyph, float uv, int pixels) {
    SFH_REQUIRE(std::abs(glyph.x_advance * uv - static_cast<float>(pixels)) < 0.05f);
}

void require_viewport(int width, int height, bool main_framebuffer) {
    const sfh::DynamicFontAtlas::ViewportInfo viewport = sfh::DynamicFontAtlas::viewport_info();
    SFH_REQUIRE(viewport.width == width && viewport.height == height);
    SFH_REQUIRE(viewport.main_framebuffer == main_framebuffer);
}

}

SFH_TEST(dynamic_font_atlas_msdf_generates_ttf_otf_and_ttc_outlines) {
    const WesternFixture fixture;
    wchar_t windows[MAX_PATH]{};
    SFH_REQUIRE(GetWindowsDirectoryW(windows, MAX_PATH));
    const auto collection = std::filesystem::path(windows) / L"Fonts" / L"simsun.ttc";
    SFH_REQUIRE(std::filesystem::is_regular_file(collection));
    for (const auto& path : {font_directory / L"京華老宋体GB.ttf", cjk_font, collection}) {
        const auto face = open_face(path);
        const auto index = glyph_index(*face.Get(), 0x6587);
        const auto empty = sfh::generate_msdf(*face.Get(), glyph_index(*face.Get(), ' '),
            raster_em, false, border, pixel_range);
        SFH_REQUIRE(empty && empty->left == 0 && empty->top == 0);
        SFH_REQUIRE(empty->width == 0 && empty->height == 0 && empty->rgba.empty());
        for (const bool italic : {false, true}) {
            const auto bitmap = sfh::generate_msdf(*face.Get(), index, raster_em, italic, border, pixel_range);
            SFH_REQUIRE(bitmap);
            require_msdf(*bitmap);
            const auto repeated = sfh::generate_msdf(*face.Get(), index, raster_em, italic, border, pixel_range);
            SFH_REQUIRE(repeated && repeated->left == bitmap->left && repeated->top == bitmap->top);
            SFH_REQUIRE(repeated->width == bitmap->width && repeated->height == bitmap->height);
            SFH_REQUIRE(repeated->rgba == bitmap->rgba);
            auto options = atlas_options();
            options.primary.file = path;
            options.italic = italic;
            const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
            SFH_REQUIRE(atlas);
            const auto glyph = atlas->resolve(0x6587);
            SFH_REQUIRE(glyph && glyph->page == 0);
            const auto page = atlas->copy_page_coverage(0);
            SFH_REQUIRE(page);
            require_tile(*page, glyph->glyph, atlas->header().uv_scale, *bitmap);
        }
    }
    const auto second = open_face(collection, 1);
    const auto bitmap = sfh::generate_msdf(*second.Get(), glyph_index(*second.Get(), 0x6587),
        raster_em, false, border, pixel_range);
    SFH_REQUIRE(bitmap);
    require_msdf(*bitmap);
    auto options = atlas_options();
    options.primary.file = collection;
    options.primary.face_index = 1;
    const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(atlas);
    const auto glyph = atlas->resolve(0x6587);
    SFH_REQUIRE(glyph && glyph->page == 0);
    const auto page = atlas->copy_page_coverage(0);
    SFH_REQUIRE(page);
    require_tile(*page, glyph->glyph, atlas->header().uv_scale, *bitmap);
}

SFH_TEST(dynamic_font_atlas_parallel_scanlines_match_serial_rgba) {
    for (const auto& profile : release_profiles) {
        const auto face = open_face(profile_options(profile).primary.file);
        for (const auto cp : complex) {
            UINT16 index{};
            SFH_REQUIRE(SUCCEEDED(face->GetGlyphIndices(&cp, 1, &index)));
            if (!index) continue;
            const auto reference = sfh::generate_msdf(*face.Get(), index, raster_em, profile.italic, border, pixel_range);
            SFH_REQUIRE(reference && !reference->rgba.empty());
            for (int repeat = 0; repeat < 3; ++repeat) {
                const auto parallel = sfh::generate_msdf(*face.Get(), index, raster_em, profile.italic,
                                                         border, pixel_range, true);
                SFH_REQUIRE(parallel && parallel->rgba == reference->rgba);
            }
        }
    }
}

SFH_TEST(dynamic_font_atlas_msdf_nine_release_profiles_keep_western_layout_and_footprints) {
    constexpr std::array<std::uint32_t, 3> samples{0x6587, 0x6c38, 0x56fd};
    const auto originals = sfh::load_original_western_fonts(sfh::test::game_directory());
    SFH_REQUIRE(originals);
    for (const auto& profile : release_profiles) {
        const auto& original = (*originals)[sfh::vector_font_profile_index(profile.name)];
        SFH_REQUIRE(original.master);
        auto options = profile_options(profile);
        const auto face = open_face(options.primary.file);
        ComPtr<IDWriteFontFace3> styled;
        SFH_REQUIRE(SUCCEEDED(face.As(&styled)));
        const bool faux_italic = options.italic && styled->GetStyle() == DWRITE_FONT_STYLE_NORMAL;
        const bool faux_bold = options.bold && styled->GetWeight() < DWRITE_FONT_WEIGHT_DEMI_BOLD;
        const float ratio = faux_bold ? sfh::measure_stem_ratio(*face.Get()) : 0.f;
        DWRITE_FONT_METRICS metrics{};
        face->GetMetrics(&metrics);
        for (const float scale : {0.75f, 1.0f, 1.25f}) {
            options.scale = scale;
            const auto atlas = sfh::DynamicFontAtlas::create(options, {*original.master, original.coverage});
            SFH_REQUIRE(atlas);
            const auto& before = original.master->header();
            const auto& after = atlas->header();
            const float expected_uv = raster_em / (options.calibration->pixel_size * scale) * before.uv_scale;
            SFH_REQUIRE(std::abs(after.uv_scale - expected_uv) <= expected_uv * 1e-6f);
            SFH_REQUIRE(after.line_height == before.line_height && after.baseline == before.baseline);
            SFH_REQUIRE(after.units_per_em == before.units_per_em && after.padding == before.padding);
            for (const auto& western : original.master->glyphs()) {
                if (std::find(cjk_punctuation.begin(), cjk_punctuation.end(), western.codepoint) !=
                    cjk_punctuation.end()) continue;
                const auto glyph = atlas->resolve(western.codepoint);
                const bool empty = western.box_right == western.offset_x || western.box_bottom == western.offset_y;
                SFH_REQUIRE(glyph && glyph->page == 0 && glyph->glyph.texture_x / page_size == (empty ? 2 : 0));
                if (empty) SFH_REQUIRE(glyph->glyph.texture_y == 0);
                require_layout(glyph->glyph, western);
            }
            std::array<sfh::DynamicAtlasGlyph, samples.size()> glyphs{};
            const auto page_index = atlas->resolve_run(samples, glyphs);
            SFH_REQUIRE(page_index);
            const auto page = atlas->copy_page_coverage(*page_index);
            SFH_REQUIRE(page && page->size() == page_bytes);
            for (size_t i = 0; i < samples.size(); ++i) {
                SFH_REQUIRE(!original.master->index_for(samples[i]));
                SFH_REQUIRE(glyphs[i].page == *page_index && glyphs[i].glyph.codepoint == samples[i]);
                const auto index = glyph_index(*face.Get(), samples[i]);
                const auto reference = sfh::generate_msdf(*face.Get(), index, raster_em,
                    faux_italic, border, pixel_range, false, ratio, faux_bold ? 1.85f : 0.f);
                SFH_REQUIRE(reference);
                require_tile(*page, glyphs[i].glyph, after.uv_scale, *reference);
                DWRITE_GLYPH_METRICS design{};
                SFH_REQUIRE(SUCCEEDED(face->GetDesignGlyphMetrics(&index, 1, &design, FALSE)));
                const auto advance = std::lround(static_cast<float>(design.advanceWidth) * options.calibration->pixel_size *
                    scale / metrics.designUnitsPerEm / before.uv_scale);
                SFH_REQUIRE(glyphs[i].glyph.x_advance == advance);
            }
        }
        std::printf("H4 release profile %s em=%.0f baseline=%.6f scales=0.75,1,1.25 RGBA footprints checked\n",
            profile.name, profile.calibration.pixel_size, profile.calibration.baseline_shift_px);
    }
}

SFH_TEST(dynamic_font_atlas_msdf_adjacent_tiles_and_page_edges_keep_every_texel) {
    const WesternFixture fixture;
    const auto options = atlas_options();
    const auto face = open_face(options.primary.file);
    const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(atlas);
    std::vector<sfh::DynamicAtlasGlyph> glyphs;
    std::vector<sfh::MsdfBitmap> references;
    bool next_shelf{}, near_left{}, near_right{};
    int first_row = -1;
    // Two shelves put unlike outlines immediately beside and below earlier tiles.
    for (std::uint32_t cp = 0x4e00; cp < 0x4e00 + 96; ++cp) {
        const auto glyph = atlas->resolve(cp);
        SFH_REQUIRE(glyph && glyph->page == 0);
        const auto reference = sfh::generate_msdf(*face.Get(), glyph_index(*face.Get(), cp),
            raster_em, false, border, pixel_range);
        SFH_REQUIRE(reference);
        const int x = glyph->glyph.texture_x % page_size;
        const int y = glyph->glyph.texture_y % page_size;
        if (first_row < 0) first_row = y;
        next_shelf |= y != first_row;
        near_left |= x == border;
        near_right |= x + reference->width + border > page_size - 64;
        glyphs.push_back(*glyph);
        references.push_back(*reference);
    }
    SFH_REQUIRE(next_shelf && near_left && near_right);
    const auto page = atlas->copy_page_coverage(0);
    SFH_REQUIRE(page);
    for (size_t i = 0; i < glyphs.size(); ++i) {
        require_tile(*page, glyphs[i].glyph, atlas->header().uv_scale, references[i]);
        const int x = glyphs[i].glyph.texture_x % page_size - border;
        const int y = glyphs[i].glyph.texture_y % page_size - border;
        for (size_t j = 0; j < i; ++j) {
            const int other_x = glyphs[j].glyph.texture_x % page_size - border;
            const int other_y = glyphs[j].glyph.texture_y % page_size - border;
            SFH_REQUIRE(x + references[i].width + 2 * border <= other_x ||
                other_x + references[j].width + 2 * border <= x ||
                y + references[i].height + 2 * border <= other_y ||
                other_y + references[j].height + 2 * border <= y);
        }
    }
}

SFH_TEST(dynamic_font_atlas_western_resampling_preserves_layout_and_isolates_neighbors) {
    WesternFixture fixture;
    std::fill(fixture.coverage.begin(), fixture.coverage.end(), std::uint8_t{255});
    const auto original = fixture.source.font->glyphs().front();
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 4; ++x)
            fixture.coverage[size_t(original.texture_y + y) * WesternFixture::side + original.texture_x + x] = 64;
    }
    for (const float calibration : {raster_em, 80.0f, 120.0f}) {
        auto options = atlas_options();
        options.calibration->pixel_size = calibration;
        const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
        SFH_REQUIRE(atlas);
        const auto glyph = atlas->resolve('A');
        SFH_REQUIRE(glyph && glyph->page == 0 && glyph->glyph.texture_x / page_size == 0);
        require_layout(glyph->glyph, original);
        SFH_REQUIRE(atlas->resolve(0x6587));
        const auto page = atlas->copy_page_coverage(0);
        SFH_REQUIRE(page && page->size() == page_bytes);
        const float uv = atlas->header().uv_scale;
        SFH_REQUIRE(std::abs(uv - raster_em / calibration) < 1e-6f);
        const auto width = static_cast<int>(std::ceil(4 * uv));
        const auto height = static_cast<int>(std::ceil(3 * uv));
        const int origin_x = glyph->glyph.texture_x % page_size;
        const int origin_y = glyph->glyph.texture_y % page_size;
        for (int y = -border; y < height + border; ++y) {
            for (int x = -border; x < width + border; ++x) {
                const auto pixel = (size_t(origin_y + y) * page_size + origin_x + x) * 4;
                const bool ink = x >= 0 && x < width && y >= 0 && y < height;
                SFH_REQUIRE((*page)[pixel] == (ink ? 64 : 0));
                for (size_t channel = 1; channel < 4; ++channel) SFH_REQUIRE((*page)[pixel + channel] == 0);
            }
        }
        require_engine_axis(origin_x, width, 4, uv);
        require_engine_axis(origin_y, height, 3, uv);
    }
}

SFH_TEST(dynamic_font_atlas_copies_western_coverage_and_uses_official_fallback) {
    const WesternFixture fixture;
    auto options = atlas_options();
    options.official_fallback = options.primary;
    options.primary.file = font_directory / L"SorceryFallbackSymbols.ttf";
    const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(atlas);
    SFH_REQUIRE(atlas->pending_uploads(0) == 1);
    const auto template_bytes = atlas->western_template_bytes();
    SFH_REQUIRE(template_bytes > 0 && template_bytes < page_bytes);
    SFH_REQUIRE(atlas->pending_pixel_bytes(0) == 0);
    const auto western = atlas->resolve('A');
    SFH_REQUIRE(western && western->page == 0);
    const auto original = WesternFixture::a;
    SFH_REQUIRE(western->glyph.x_advance == original.x_advance);
    SFH_REQUIRE(western->glyph.offset_x == original.offset_x && western->glyph.offset_y == original.offset_y);
    SFH_REQUIRE(western->glyph.box_right == original.box_right && western->glyph.box_bottom == original.box_bottom);
    const auto page = atlas->copy_page_coverage(western->page);
    SFH_REQUIRE(page && page->size() == page_bytes);
    SFH_REQUIRE(atlas->pending_uploads(0) == 1);
    for (size_t y = 0; y < 3; ++y) {
        for (size_t x = 0; x < 4; ++x) {
            const auto before = (y + original.texture_y) * WesternFixture::side + x + original.texture_x;
            const auto after = (y + western->glyph.texture_y) * page_size + x + western->glyph.texture_x;
            SFH_REQUIRE((*page)[after * 4] == fixture.coverage[before]);
        }
    }

    constexpr auto dragon = 0x9f98u;
    const auto fallback = atlas->resolve(dragon);
    SFH_REQUIRE(fallback && fallback->page == 0 && fallback->glyph.codepoint == dragon);
    SFH_REQUIRE(fallback->glyph.texture_x / page_size == 4);
    SFH_REQUIRE(atlas->pending_uploads(0) == 2);
    const auto dragon_bytes = atlas->pending_pixel_bytes(0);
    SFH_REQUIRE(dragon_bytes > 0);
    const auto cached = atlas->resolve(dragon);
    SFH_REQUIRE(cached && cached->page == fallback->page && cached->glyph.texture_x == fallback->glyph.texture_x);
    SFH_REQUIRE(atlas->pending_uploads(0) == 2);
    SFH_REQUIRE(atlas->pending_pixel_bytes(0) == dragon_bytes);

    constexpr std::array<std::uint32_t, 4> run{'A', dragon, 0x6587, 0x6587};
    std::array<sfh::DynamicAtlasGlyph, run.size()> glyphs{};
    SFH_REQUIRE(atlas->resolve_run(run, glyphs) == 0);
    SFH_REQUIRE(glyphs[2].glyph.codepoint == run[2] && glyphs[3].glyph.codepoint == run[3]);
    SFH_REQUIRE(glyphs[2].glyph.texture_x == glyphs[3].glyph.texture_x &&
                glyphs[2].glyph.texture_y == glyphs[3].glyph.texture_y);
    SFH_REQUIRE(atlas->pending_uploads(0) == 3);
    const auto pending_bytes = atlas->pending_pixel_bytes(0);
    SFH_REQUIRE(pending_bytes > dragon_bytes && pending_bytes < page_bytes);
    const auto snapshot = atlas->copy_page_coverage(0);
    SFH_REQUIRE(snapshot && *snapshot != *page);
    SFH_REQUIRE(atlas->pending_uploads(0) == 3);
    SFH_REQUIRE(atlas->upload_page(0) == 0);
    SFH_REQUIRE(atlas->pending_uploads(0) == 3);
    SFH_REQUIRE(atlas->pending_pixel_bytes(0) == pending_bytes);
    SFH_REQUIRE(atlas->western_template_bytes() == template_bytes);
}

SFH_TEST(dynamic_font_atlas_failed_runs_preserve_outputs_and_pending_pixels) {
    const WesternFixture fixture;
    const auto atlas = sfh::DynamicFontAtlas::create(atlas_options(), fixture.western());
    SFH_REQUIRE(atlas && atlas->resolve(0x6587));
    const auto before = atlas->copy_page_coverage(0);
    const auto uploads = atlas->pending_uploads(0);
    const auto bytes = atlas->pending_pixel_bytes(0);
    const auto pages = atlas->page_count();
    for (const auto invalid : {0xd800u, 0x110000u}) {
        const std::array<std::uint32_t, 2> run{0x6c38, invalid};
        std::array<sfh::DynamicAtlasGlyph, 2> output{};
        for (auto& glyph : output) {
            glyph.page = 17;
            glyph.glyph.codepoint = 0x123456;
        }
        SFH_REQUIRE(!atlas->resolve_run(run, output));
        SFH_REQUIRE(!atlas->resolve_run(run, std::span(output).first(1)));
        for (const auto& glyph : output)
            SFH_REQUIRE(glyph.page == 17 && glyph.glyph.codepoint == 0x123456);
        SFH_REQUIRE(atlas->page_count() == pages && atlas->pending_uploads(0) == uploads);
        SFH_REQUIRE(atlas->pending_pixel_bytes(0) == bytes && atlas->copy_page_coverage(0) == before);
    }
    SFH_REQUIRE(!atlas->copy_page_coverage(static_cast<std::uint16_t>(pages)));
}

SFH_TEST(dynamic_font_atlas_freetype_pixel_sizes_preserve_float_uv_and_blank_planes) {
    const WesternFixture fixture(pixel_layout_em, pixel_fixture_uv);
    const auto options = atlas_options();
    const auto base = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(base && !base->uses_pixel_coverage());
    SFH_REQUIRE(!base->create_pixel_atlas(*fixture.source.font, .49f / pixel_layout_em));
    SFH_REQUIRE(base->create_pixel_atlas(*fixture.source.font, .5f / pixel_layout_em));
    SFH_REQUIRE(!base->create_pixel_atlas(*fixture.source.font, (max_pixel_em + 1) / pixel_layout_em));
    const auto reference_face = open_face(options.primary.file);
    const ReferenceFace reference(options.primary.file);
    SFH_REQUIRE(options.subpixel == sfh::FontSubpixel::off);
    for (const float em : {16.0f, 22.0f, 29.0f, 36.0f, 48.0f, 64.0f, 96.0f, 128.0f, 20.375f}) {
        const float uv = em / pixel_layout_em;
        const auto atlas = base->create_pixel_atlas(*fixture.source.font, uv);
        SFH_REQUIRE(atlas && atlas->uses_pixel_coverage() && atlas->header().uv_scale == uv);
        SFH_REQUIRE(std::abs(atlas->header().uv_scale * atlas->header().units_per_em - em) < 1e-5f);
        constexpr std::array<std::uint32_t, 7> text{'A', 0x6587, ' ', 0x00a0, 0x200b, '\r', '\n'};
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        SFH_REQUIRE(atlas->resolve_run(text, glyphs) == 0);
        const auto pixels = atlas->copy_page_coverage(0);
        SFH_REQUIRE(pixels);
        require_pixel_atlas(*atlas, *pixels, glyphs[0].glyph);
        SFH_REQUIRE(atlas->subpixel() == sfh::FontSubpixel::off);
        const auto mask = gray_glyph(*atlas, *pixels, glyphs[1].glyph);
        require_same_mask(mask, reference.raster(text[1], em));
        SFH_REQUIRE(std::any_of(mask.alpha.begin(), mask.alpha.end(),
            [](auto alpha) { return alpha > 0 && alpha < 255; }));
        require_physical_advance(glyphs[1].glyph, uv, physical_advance(*reference_face.Get(), text[1], em));
        SFH_REQUIRE(glyphs[2].glyph.x_advance == WesternFixture::space.x_advance);
        SFH_REQUIRE(glyphs[3].glyph.x_advance == WesternFixture::nbsp.x_advance);
        for (size_t i = 2; i < glyphs.size(); ++i) {
            const auto& glyph = glyphs[i].glyph;
            SFH_REQUIRE(glyph.texture_x == sfh::DynamicFontAtlas::blank_texture_x && glyph.texture_y == 0);
            SFH_REQUIRE(glyph.box_right == glyph.offset_x && glyph.box_bottom == glyph.offset_y);
        }
        for (size_t y = 0; y < page_size; ++y)
            for (size_t x = page_size - border; x < page_size; ++x)
                SFH_REQUIRE((*pixels)[y * page_size + x] == 0);
    }
}

SFH_TEST(dynamic_font_atlas_coarse_layout_preserves_pixel_geometry_and_western_spacing) {
    auto options = atlas_options();
    options.calibration->pixel_size = 48.f;
    const auto face = open_face(options.primary.file);
    const ReferenceFace reference(options.primary.file);
    for (const auto units : {48, 1000, 2048}) {
        const WesternFixture fixture(static_cast<uint16_t>(units), 48.f / units);
        const auto base = sfh::DynamicFontAtlas::create(options, fixture.western());
        SFH_REQUIRE(base);
        for (const float em : {29.f, 96.f, 128.f}) {
            const auto atlas = base->create_pixel_atlas(*fixture.source.font, em / units);
            SFH_REQUIRE(atlas);
            const auto& header = atlas->header();
            const float uv = header.uv_scale;
            SFH_REQUIRE(std::abs(uv * header.units_per_em - em) < .001f);
            const auto western = atlas->resolve('A');
            SFH_REQUIRE(western && western->glyph.x_advance * units ==
                WesternFixture::a.x_advance * header.units_per_em);
            const auto glyph = atlas->resolve(0x85cf);
            SFH_REQUIRE(glyph);
            const auto page = atlas->copy_page_coverage(glyph->page);
            SFH_REQUIRE(page);
            require_same_mask(gray_glyph(*atlas, *page, glyph->glyph), reference.raster(0x85cf, em));
            require_physical_advance(glyph->glyph, uv, physical_advance(*face.Get(), 0x85cf, em));
        }
    }
}

SFH_TEST(dynamic_font_atlas_freetype_parallel_cold_batch_matches_serial_coverage) {
    const WesternFixture fixture(pixel_layout_em, pixel_fixture_uv);
    auto options = profile_options(release_profiles.front());
    options.calibration = sfh::DynamicFontCalibration{raster_em, 0.0f};
    const auto base = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(base);
    const auto face = open_face(options.primary.file);
    const ReferenceFace reference(options.primary.file);
    for (const float em : {29.f, 48.f}) {
        const float uv = em / pixel_layout_em;
        std::array<std::uint32_t, 80> text{};
        size_t count{};
        for (std::uint32_t cp = em == 29.f ? 0x5500 : 0x6500; count < text.size() && cp <= 0x9fff; ++cp) {
            UINT16 index{};
            SFH_REQUIRE(SUCCEEDED(face->GetGlyphIndices(&cp, 1, &index)));
            if (index) text[count++] = cp;
        }
        SFH_REQUIRE(count == text.size());
        std::array<double, 7> times{};
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        for (size_t sample = 0; sample < times.size(); ++sample) {
            const auto atlas = base->create_pixel_atlas(*fixture.source.font, uv);
            SFH_REQUIRE(atlas && atlas->pending_uploads(0) == 1 && atlas->pending_pixel_bytes(0) == 0);
            const auto start = std::chrono::steady_clock::now();
            const auto resolved = atlas->resolve_run(text, glyphs);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            times[sample] = std::chrono::duration<double, std::milli>(elapsed).count();
            SFH_REQUIRE(resolved == 0 && atlas->pending_uploads(0) == text.size() + 1);
            if (sample + 1 != times.size()) continue;
            const auto page = atlas->copy_page_coverage(0);
            SFH_REQUIRE(page);
            for (size_t i = 0; i < text.size(); ++i) {
                const auto& glyph = glyphs[i].glyph;
                SFH_REQUIRE(glyph.codepoint == text[i] && glyphs[i].page == 0);
                const auto mask = gray_glyph(*atlas, *page, glyph);
                require_same_mask(mask, reference.raster(text[i], em));
                require_physical_advance(glyph, uv, physical_advance(*face.Get(), text[i], em));
            }
        }
        const double first = times.front();
        std::sort(times.begin(), times.end());
        std::printf("S2 FreeType parallel cold batch em=%.0f n=%zu samples=%zu first=%.3f ms "
                    "p50=%.3f ms max=%.3f ms target=8.000 ms\n",
                    em, text.size(), times.size(), first, times[times.size() / 2], times.back());
    }
}

SFH_TEST(dynamic_font_atlas_freetype_light_hints_and_darkens_small_horizontal_strokes) {
    const WesternFixture fixture(pixel_layout_em, pixel_fixture_uv);
    auto options = profile_options(release_profiles.front());
    options.calibration = sfh::DynamicFontCalibration{raster_em, 0.f};
    const ReferenceFace reference(options.primary.file);
    constexpr std::array<std::uint32_t, 2> text{U'三', U'目'};
    constexpr std::array sizes{16.f, 18.f, 20.f, 22.f};
    std::array<double, 2> spread{}, unhinted_spread{};
    const auto report = [](const char* label, const std::vector<int>& peaks) {
        const auto [low, high] = std::minmax_element(peaks.begin(), peaks.end());
        const double mean = std::accumulate(peaks.begin(), peaks.end(), 0.) / static_cast<double>(peaks.size());
        const double relative = 100. * (*high - *low) / mean;
        std::printf(" %s peaks=[", label);
        for (size_t i = 0; i < peaks.size(); ++i) std::printf("%s%d", i ? "," : "", peaks[i]);
        std::printf("] mean=%.2f range/mean=%.2f%%", mean, relative);
        return relative;
    };
    for (const float em : sizes) {
        const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western(), em / pixel_layout_em);
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        SFH_REQUIRE(atlas && atlas->resolve_run(text, glyphs) == 0);
        const auto page = atlas->copy_page_coverage(0);
        SFH_REQUIRE(page);
        for (size_t i = 0; i < text.size(); ++i) {
            const auto mask = gray_glyph(*atlas, *page, glyphs[i].glyph);
            require_same_mask(mask, reference.raster(text[i], em));
            const auto peaks = stroke_peaks(mask);
            const auto raw = stroke_peaks(reference.raster(text[i], em, false, false));
            SFH_REQUIRE(peaks.size() == 3 + i && raw.size() == peaks.size());
            std::printf("S2 U+%04X em=%.0f", text[i], em);
            const auto before = report("raw", raw);
            const auto after = report("light+support", peaks);
            std::printf("\n");
            spread[i] += after;
            unhinted_spread[i] += before;
        }
    }
    for (size_t i = 0; i < text.size(); ++i) {
        std::printf("S2 U+%04X mean relative spread, raw=%.2f%% light+support=%.2f%%\n",
                    text[i], unhinted_spread[i] / sizes.size(), spread[i] / sizes.size());
    }
    for (size_t i = 0; i < text.size(); ++i) SFH_REQUIRE(spread[i] < unhinted_spread[i]);
}

SFH_TEST(dynamic_font_atlas_small_horizontal_strokes_gain_ink_without_widening_verticals) {
    const WesternFixture fixture(pixel_layout_em, pixel_fixture_uv);
    auto options = profile_options(release_profiles.front());
    options.calibration = sfh::DynamicFontCalibration{raster_em, 0.f};
    const ReferenceFace reference(options.primary.file);
    constexpr std::array<std::uint32_t, 4> text{U'一', U'丨', U'永', U'藏'};
    constexpr std::array sizes{15.f, 20.f, 24.f, 31.f, 32.f, 33.f, 36.f, 40.f, 48.f};
    std::array<double, sizes.size()> horizontal_gain{};
    // A cross-section through the middle excludes changes at the stroke tips.
    const auto thickness = [](const GrayGlyph& mask, bool horizontal, int center) {
        int mass{};
        for (int sample = center - 1; sample <= center + 1; ++sample) {
            if (horizontal) {
                for (int y = 0; y < mask.height; ++y) mass += mask.at(sample - mask.left, y);
            } else {
                for (int x = 0; x < mask.width; ++x) mass += mask.at(x, sample - mask.top);
            }
        }
        return mass / (3. * 255.);
    };
    for (size_t i = 0; i < sizes.size(); ++i) {
        const float em = sizes[i];
        const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western(), em / pixel_layout_em);
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        SFH_REQUIRE(atlas && atlas->resolve_run(text, glyphs) == 0);
        const auto page = atlas->copy_page_coverage(0);
        SFH_REQUIRE(page);
        for (size_t j = 0; j < text.size(); ++j) {
            SFH_REQUIRE(glyphs[j].glyph.codepoint == text[j]);
            const auto mask = gray_glyph(*atlas, *page, glyphs[j].glyph);
            const auto light = reference.raster(text[j], em, false);
            SFH_REQUIRE(light.ink > 0);
            const double ratio = double(mask.ink) / light.ink;
            std::printf("FreeType %.0fpx U+%04X atlas/light ink=%.4f\n", em, text[j], ratio);
            if (j != 0) SFH_REQUIRE(ratio >= .98 && ratio <= 1.15);
            if (j <= 1) {
                const bool horizontal = j == 0;
                const int center = horizontal ? light.left + light.width / 2 : light.top + light.height / 2;
                const double gain = thickness(mask, horizontal, center) - thickness(light, horizontal, center);
                std::printf("FreeType %.0fpx %s stroke thickness gain=%+.4fpx\n",
                            em, horizontal ? "horizontal" : "vertical", gain);
                if (horizontal) horizontal_gain[i] = gain;
                else SFH_REQUIRE(std::abs(gain) <= .025);
            }
            if (em >= 40.f) require_same_mask(mask, light);
        }
    }
    SFH_REQUIRE(horizontal_gain.front() >= .07 && horizontal_gain.front() <= .20);
    SFH_REQUIRE(horizontal_gain[0] > horizontal_gain[2] && horizontal_gain[2] > horizontal_gain[3]);
    for (size_t i = 3; i <= 5; ++i) {
        SFH_REQUIRE(horizontal_gain[i] > .012 && horizontal_gain[i] < .09);
        SFH_REQUIRE(std::abs(horizontal_gain[i] - horizontal_gain[i - 1]) <= .07);
    }
}

SFH_TEST(dynamic_font_atlas_subpixel_masks_keep_western_gray_and_match_lcd_order) {
    const WesternFixture fixture(static_cast<std::uint16_t>(raster_em));
    auto options = atlas_options();
    const ReferenceFace reference(options.primary.file);
    constexpr float em = 24.f;
    constexpr std::array<std::uint32_t, 3> text{'A', U'三', U'藏'};
    std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
    const auto gray = sfh::DynamicFontAtlas::create(options, fixture.western(), em / raster_em);
    SFH_REQUIRE(gray && gray->subpixel() == sfh::FontSubpixel::off && gray->resolve_run(text, glyphs) == 0);
    const auto mask = gray->copy_page_coverage(0);
    SFH_REQUIRE(mask && mask->size() == pixel_page_bytes);
    for (const auto mode : {sfh::FontSubpixel::rgb, sfh::FontSubpixel::bgr}) {
        options.subpixel = mode;
        const auto base = sfh::DynamicFontAtlas::create(options, fixture.western());
        SFH_REQUIRE(base && base->subpixel() == sfh::FontSubpixel::off);
        const auto lcd = base->create_pixel_atlas(*fixture.source.font, em / raster_em);
        std::array<sfh::DynamicAtlasGlyph, text.size()> colored{};
        SFH_REQUIRE(lcd && lcd->subpixel() == mode && lcd->resolve_run(text, colored) == 0);
        SFH_REQUIRE(lcd->western_template_bytes() == 4 * gray->western_template_bytes());
        SFH_REQUIRE(lcd->pending_pixel_bytes(0) == 4 * gray->pending_pixel_bytes(0));
        const auto page = lcd->copy_page_coverage(0);
        SFH_REQUIRE(page && page->size() == page_bytes);
        for (size_t i = 0; i < text.size(); ++i) {
            const auto& glyph = colored[i].glyph;
            require_layout(glyph, glyphs[i].glyph);
            SFH_REQUIRE(glyph.texture_x / page_size == 1 && glyph.texture_y < page_size);
            const auto& original = glyphs[i].glyph;
            require_pixel_atlas(*gray, *mask, original);
            const auto width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * lcd->header().uv_scale));
            const auto height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * lcd->header().uv_scale));
            if (i) {
                const auto expected = reference.raster(text[i], em);
                SFH_REQUIRE(width == expected.width && height == expected.height);
            }
            bool colored_edge{};
            for (int y = -border; y < height + border; ++y) {
                for (int x = -border; x < width + border; ++x) {
                    const auto offset = size_t(glyph.texture_y + y) * page_size + glyph.texture_x % page_size + x;
                    const auto* rgba = page->data() + 4 * offset;
                    const auto alpha = (*mask)[size_t(original.texture_y + y) * page_size + original.texture_x % page_size + x];
                    SFH_REQUIRE(rgba[3] == alpha && (rgba[0] + rgba[1] + rgba[2] + 1) / 3 == alpha);
                    if (i == 0 || y < 0 || x < 0 || y >= height || x >= width) {
                        SFH_REQUIRE(rgba[0] == alpha && rgba[1] == alpha && rgba[2] == alpha);
                        continue;
                    }
                    const auto& bitmap = reference.face->glyph->bitmap;
                    const auto* rgb = bitmap.buffer + y * bitmap.pitch + 3 * x;
                    SFH_REQUIRE(rgba[0] == rgb[mode == sfh::FontSubpixel::rgb ? 0 : 2]);
                    SFH_REQUIRE(rgba[1] == rgb[1]);
                    SFH_REQUIRE(rgba[2] == rgb[mode == sfh::FontSubpixel::rgb ? 2 : 0]);
                    colored_edge |= rgba[0] != rgba[2];
                }
            }
            SFH_REQUIRE(colored_edge == (i != 0));
        }
    }
}

SFH_TEST(dynamic_font_atlas_shared_punctuation_uses_chinese_faces_in_mixed_runs) {
    const auto originals = sfh::load_original_western_fonts(sfh::test::game_directory());
    SFH_REQUIRE(originals);
    const auto& profile = release_profiles.front();
    const auto& original = (*originals)[sfh::vector_font_profile_index(profile.name)];
    SFH_REQUIRE(original.master);
    const auto options = profile_options(profile);
    const auto base = sfh::DynamicFontAtlas::create(options, {*original.master, original.coverage});
    SFH_REQUIRE(base);
    const auto pixel = base->create_pixel_atlas(*original.master, 24.0f / original.master->header().units_per_em);
    SFH_REQUIRE(pixel);
    const auto face = open_face(options.primary.file);
    for (const auto cp : cjk_punctuation) {
        const auto msdf = base->resolve(cp);
        const auto glyph = pixel->resolve(cp);
        SFH_REQUIRE(msdf && msdf->glyph.texture_x / page_size == 4);
        SFH_REQUIRE(glyph && glyph->glyph.texture_x / page_size == 1);
        SFH_REQUIRE(msdf->metrics.em_units == glyph->metrics.em_units);
        const auto reference = sfh::generate_msdf(*face.Get(), glyph_index(*face.Get(), cp),
            raster_em, false, border, pixel_range);
        const auto snapshot = base->copy_page_coverage(msdf->page);
        SFH_REQUIRE(reference && snapshot);
        require_tile(*snapshot, msdf->glyph, base->header().uv_scale, *reference);
    }
}

SFH_TEST(dynamic_font_atlas_128px_baskerville_keeps_real_western_tiles) {
    const auto& profile = release_profiles.front();
    const auto originals = sfh::load_original_western_fonts(sfh::test::game_directory());
    SFH_REQUIRE(originals);
    const auto& original = (*originals)[sfh::vector_font_profile_index(profile.name)];
    SFH_REQUIRE(original.master);
    const auto options = profile_options(profile);
    const auto base = sfh::DynamicFontAtlas::create(options, {*original.master, original.coverage});
    SFH_REQUIRE(base);
    const float uv = max_pixel_em / original.master->header().units_per_em;
    const auto atlas = base->create_pixel_atlas(*original.master, uv);
    SFH_REQUIRE(atlas && atlas->uses_pixel_coverage() && atlas->header().uv_scale == uv);
    const auto western_bytes = atlas->western_template_bytes();
    SFH_REQUIRE(western_bytes > 0 && western_bytes < pixel_page_bytes);
    size_t western_tiles{};
    size_t tile_bytes{};
    for (const auto& source : original.master->glyphs()) {
        if (std::find(cjk_punctuation.begin(), cjk_punctuation.end(), source.codepoint) !=
            cjk_punctuation.end()) continue;
        const auto glyph = atlas->resolve(source.codepoint);
        SFH_REQUIRE(glyph && glyph->page == 0);
        require_layout(glyph->glyph, source);
        const auto width = static_cast<int>(std::ceil((source.box_right - source.offset_x) * uv));
        const auto height = static_cast<int>(std::ceil((source.box_bottom - source.offset_y) * uv));
        if (!width || !height) {
            SFH_REQUIRE(glyph->glyph.texture_x == sfh::DynamicFontAtlas::blank_texture_x);
            continue;
        }
        SFH_REQUIRE(glyph->glyph.texture_x / page_size == 1);
        require_engine_axis(glyph->glyph.texture_x % page_size, width, source.box_right - source.offset_x, uv);
        require_engine_axis(glyph->glyph.texture_y, height, source.box_bottom - source.offset_y, uv);
        tile_bytes += size_t(width + 2 * border) * (height + 2 * border);
        ++western_tiles;
    }
    SFH_REQUIRE(western_tiles > 0 && tile_bytes <= western_bytes);
    SFH_REQUIRE(atlas->pending_uploads(0) == 1 && atlas->pending_pixel_bytes(0) == 0);
    constexpr std::array<std::uint32_t, 4> text{'A', 'M', 0x6587, 0x00b7};
    std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
    SFH_REQUIRE(atlas->resolve_run(text, glyphs) == 0);
    const auto page = atlas->copy_page_coverage(0);
    SFH_REQUIRE(page && page->size() == pixel_page_bytes);
    for (size_t i = 0; i < text.size(); ++i) {
        SFH_REQUIRE(glyphs[i].page == 0 && glyphs[i].glyph.codepoint == text[i]);
        require_pixel_atlas(*atlas, *page, glyphs[i].glyph);
    }
    SFH_REQUIRE(atlas->page_count() == 1 && atlas->pending_uploads(0) == 3);
    SFH_REQUIRE(western_bytes + atlas->pending_pixel_bytes(0) <= page->size());
    std::printf("R1 Baskerville em=%.0f Western tiles=%zu tile_bytes=%zu template_bytes=%zu page_bytes=%zu\n",
        max_pixel_em, western_tiles, tile_bytes, western_bytes, page->size());
}

SFH_TEST(dynamic_font_atlas_measures_song_and_sans_stem_ratios) {
    for (const auto index : {0, 5}) {
        const auto& profile = release_profiles[index];
        const auto face = open_face(profile_options(profile).primary.file);
        const float ratio = sfh::measure_stem_ratio(*face.Get());
        std::array<double, 31> timings{};
        for (auto& time : timings) {
            const auto start = std::chrono::steady_clock::now();
            const float repeated = sfh::measure_stem_ratio(*face.Get());
            const auto elapsed = std::chrono::steady_clock::now() - start;
            time = std::chrono::duration<double, std::milli>(elapsed).count();
            SFH_REQUIRE(repeated == ratio);
        }
        std::sort(timings.begin(), timings.end());
        std::printf("S2 %s stem dy/dx=%.3f p50=%.4f ms target=0.150 ms\n",
                    profile.name, ratio, timings[timings.size() / 2]);
        SFH_REQUIRE(ratio >= .28f && ratio <= .85f);
        SFH_REQUIRE(std::abs(ratio - (index == 0 ? .34f : .78f)) < .12f);
    }
}

SFH_TEST(dynamic_font_atlas_baskerville_bold_limits_dense_outlines_and_keeps_integer_advances) {
    const WesternFixture fixture(pixel_layout_em, pixel_fixture_uv);
    auto options = profile_options(release_profiles[1]);
    options.calibration = sfh::DynamicFontCalibration{raster_em, 0.0f};
    const auto face = open_face(options.primary.file);
    ComPtr<IDWriteFontFace3> styled;
    SFH_REQUIRE(SUCCEEDED(face.As(&styled)) && styled->GetWeight() < DWRITE_FONT_WEIGHT_DEMI_BOLD);
    constexpr std::array<std::uint32_t, 9> text{U'一', U'永', U'藏', U'囊', U'鬱', U'里', U'他', U'·', U'…'};
    for (const float em : {12.f, 14.f, 16.f, 18.f, 20.f, 22.f, 24.f, 29.f, 36.f, 48.f, 56.f, 64.f, 96.f}) {
        const float uv = em / pixel_layout_em;
        options.bold = false;
        const auto regular = sfh::DynamicFontAtlas::create(options, fixture.western(), uv);
        options.bold = true;
        const auto bold = sfh::DynamicFontAtlas::create(options, fixture.western(), uv);
        SFH_REQUIRE(regular && bold);
        std::array<sfh::DynamicAtlasGlyph, text.size()> regular_glyphs{}, bold_glyphs{};
        SFH_REQUIRE(regular->resolve_run(text, regular_glyphs) == 0);
        SFH_REQUIRE(bold->resolve_run(text, bold_glyphs) == 0);
        const auto regular_page = regular->copy_page_coverage(0);
        const auto bold_page = bold->copy_page_coverage(0);
        SFH_REQUIRE(regular_page && bold_page);
        std::array<double, text.size()> gain{};
        for (size_t i = 0; i < text.size(); ++i) {
            const auto cp = text[i];
            SFH_REQUIRE(regular_glyphs[i].glyph.codepoint == cp && bold_glyphs[i].glyph.codepoint == cp);
            const auto plain = gray_glyph(*regular, *regular_page, regular_glyphs[i].glyph);
            const auto heavier = gray_glyph(*bold, *bold_page, bold_glyphs[i].glyph);
            const int advance = physical_advance(*face.Get(), cp, em);
            require_physical_advance(regular_glyphs[i].glyph, uv, advance);
            require_physical_advance(bold_glyphs[i].glyph, uv, advance + (em >= 64.f ? 2 : 1));
            if (cp == U'·' || cp == U'…') continue;
            require_local_expansion(plain, heavier);
            if (cp == U'一') SFH_REQUIRE(stroke_peaks(heavier).size() == 1);
            gain[i] = static_cast<double>(heavier.ink) / plain.ink - 1.;
        }
        if (em == 22.f || em == 29.f || em == 48.f) {
            const double simple = (gain[0] + gain[1]) / 2;
            const double dense = (gain[2] + gain[3] + gain[4]) / 3;
            std::printf("S2 bold em=%.0f relative ink gain simple=%.3f dense=%.3f\n", em, simple, dense);
            SFH_REQUIRE(dense < .8 * simple);
        }
    }
}

SFH_TEST(dynamic_font_atlas_true_bold_keeps_freetype_coverage_and_advance) {
    const WesternFixture fixture(pixel_layout_em, pixel_fixture_uv);
    auto options = profile_options(release_profiles[5]);
    options.calibration = sfh::DynamicFontCalibration{raster_em, 0.0f};
    const auto face = open_face(options.primary.file);
    ComPtr<IDWriteFontFace3> styled;
    SFH_REQUIRE(SUCCEEDED(face.As(&styled)) && styled->GetWeight() >= DWRITE_FONT_WEIGHT_DEMI_BOLD);
    const ReferenceFace reference(options.primary.file);
    constexpr float em = 48.0f;
    constexpr float uv = em / pixel_layout_em;
    constexpr std::array<std::uint32_t, 4> text{0x85cf, 0x91cc, 0x4ed6, 0x00b7};
    for (const bool request_bold : {false, true}) {
        options.bold = request_bold;
        const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western(), uv);
        SFH_REQUIRE(atlas && atlas->uses_pixel_coverage());
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        SFH_REQUIRE(atlas->resolve_run(text, glyphs) == 0);
        const auto page = atlas->copy_page_coverage(0);
        SFH_REQUIRE(page);
        for (size_t i = 0; i < text.size(); ++i) {
            SFH_REQUIRE(glyphs[i].glyph.codepoint == text[i]);
            const auto expected = reference.raster(text[i], em, false);
            require_same_mask(gray_glyph(*atlas, *page, glyphs[i].glyph), expected);
            require_physical_advance(glyphs[i].glyph, uv, physical_advance(*face.Get(), text[i], em));
        }
    }
}

SFH_TEST(dynamic_font_atlas_pixel_coverage_combines_bold_with_italic_shear) {
    const WesternFixture fixture(pixel_layout_em, pixel_fixture_uv);
    auto options = profile_options(release_profiles.front());
    options.calibration = sfh::DynamicFontCalibration{raster_em, 0.0f};
    constexpr auto glyph_code = 0x80fd;
    std::array<size_t, 3> ink{};
    std::array<float, 3> right_bearing{};
    for (size_t i = 0; i < ink.size(); ++i) {
        options.italic = i > 0;
        options.bold = i > 1;
        const auto base = sfh::DynamicFontAtlas::create(options, fixture.western());
        SFH_REQUIRE(base);
        const auto atlas = base->create_pixel_atlas(*fixture.source.font, 27.0f / pixel_layout_em);
        SFH_REQUIRE(atlas);
        const auto glyph = atlas->resolve(glyph_code);
        const auto pixels = atlas->copy_page_coverage(0);
        SFH_REQUIRE(glyph && pixels);
        require_pixel_atlas(*atlas, *pixels, glyph->glyph);
        for (const auto a : *pixels) ink[i] += a;
        right_bearing[i] = glyph->metrics.rsb_em;
    }
    SFH_REQUIRE(right_bearing[1] < right_bearing[0]);
    SFH_REQUIRE(ink[2] > ink[1]);
}

SFH_TEST(dynamic_font_atlas_upload_releases_glyph_blocks_and_preserves_snapshot) {
    const auto game = sfh::test::game_directory();
    if (!std::filesystem::exists(game / L"libEGL.dll") ||
        !std::filesystem::exists(game / L"libGLESv2.dll")) {
        std::printf("SKIP H4 ANGLE readback: libEGL.dll/libGLESv2.dll unavailable\n");
        return;
    }
    const auto egl = LoadLibraryExW((game / L"libEGL.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    const auto gl = LoadLibraryExW((game / L"libGLESv2.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    SFH_REQUIRE(egl && gl);
    const auto get_display = graphics_function<void*(WINAPI*)(void*)>(egl, "eglGetDisplay");
    const auto get_proc = graphics_function<PROC(WINAPI*)(const char*)>(egl, "eglGetProcAddress");
    const auto initialize = graphics_function<unsigned(WINAPI*)(void*, int*, int*)>(egl, "eglInitialize");
    const auto choose_config = graphics_function<unsigned(WINAPI*)(void*, const int*, void**, int, int*)>(egl, "eglChooseConfig");
    const auto create_surface = graphics_function<void*(WINAPI*)(void*, void*, const int*)>(egl, "eglCreatePbufferSurface");
    const auto create_context = graphics_function<void*(WINAPI*)(void*, void*, void*, const int*)>(egl, "eglCreateContext");
    const auto make_current = graphics_function<unsigned(WINAPI*)(void*, void*, void*, void*)>(egl, "eglMakeCurrent");
    const auto destroy_context = graphics_function<unsigned(WINAPI*)(void*, void*)>(egl, "eglDestroyContext");
    const auto destroy_surface = graphics_function<unsigned(WINAPI*)(void*, void*)>(egl, "eglDestroySurface");
    const auto terminate = graphics_function<unsigned(WINAPI*)(void*)>(egl, "eglTerminate");
    const auto bind_texture = graphics_function<void(WINAPI*)(unsigned, unsigned)>(gl, "glBindTexture");
    const auto get_integer = graphics_function<void(WINAPI*)(unsigned, int*)>(gl, "glGetIntegerv");
    const auto get_parameter = graphics_function<void(WINAPI*)(unsigned, unsigned, int*)>(gl, "glGetTexParameteriv");
    const auto get_error = graphics_function<unsigned(WINAPI*)()>(gl, "glGetError");
    const auto pixel_store = graphics_function<void(WINAPI*)(unsigned, int)>(gl, "glPixelStorei");
    const auto viewport = graphics_function<decltype(&glViewport)>(gl, "glViewport");
    const auto gen_framebuffers = graphics_function<void(WINAPI*)(int, unsigned*)>(gl, "glGenFramebuffers");
    const auto bind_framebuffer = graphics_function<void(WINAPI*)(unsigned, unsigned)>(gl, "glBindFramebuffer");
    const auto attach_texture = graphics_function<void(WINAPI*)(unsigned, unsigned, unsigned, unsigned, int)>(
        gl, "glFramebufferTexture2D");
    const auto framebuffer_status = graphics_function<unsigned(WINAPI*)(unsigned)>(gl, "glCheckFramebufferStatus");
    const auto read_pixels = graphics_function<void(WINAPI*)(int, int, int, int, unsigned, unsigned, void*)>(
        gl, "glReadPixels");
    const auto delete_framebuffers = graphics_function<void(WINAPI*)(int, const unsigned*)>(gl, "glDeleteFramebuffers");
    const auto platform_entry = get_proc("eglGetPlatformDisplayEXT");
    constexpr int d3d11[]{0x3203, 0x3208, 0x3209, 0x320a, 0x3038};
    const auto display = platform_entry
        ? std::bit_cast<void*(WINAPI*)(unsigned, void*, const int*)>(platform_entry)(0x3202, nullptr, d3d11)
        : get_display(nullptr);
    SFH_REQUIRE(display && initialize(display, nullptr, nullptr));
    constexpr int config_attrs[]{0x3033, 1, 0x3040, 4, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038};
    constexpr int surface_attrs[]{0x3057, 1, 0x3056, 1, 0x3038};
    constexpr int context_attrs[]{0x3098, 2, 0x3038};
    void* config{};
    int count{};
    SFH_REQUIRE(choose_config(display, config_attrs, &config, 1, &count) && count == 1);
    const auto surface = create_surface(display, config, surface_attrs);
    const auto context = create_context(display, config, nullptr, context_attrs);
    SFH_REQUIRE(surface && context && make_current(display, surface, surface, context));

    const WesternFixture fixture(static_cast<std::uint16_t>(raster_em));
    const auto atlas = sfh::DynamicFontAtlas::create(atlas_options(), fixture.western());
    SFH_REQUIRE(atlas && atlas->pending_uploads(0) == 1);
    const auto western = atlas->resolve('A');
    SFH_REQUIRE(western);
    std::vector<sfh::Glyph> glyphs{western->glyph};
    Pixels readback(page_bytes);
    unsigned framebuffer{};
    gen_framebuffers(1, &framebuffer);
    SFH_REQUIRE(framebuffer);
    std::uint32_t texture{};
    for (const auto cp : {0x9f98u, 0x6587u}) {
        const auto glyph = atlas->resolve(cp);
        const auto before = atlas->copy_page_coverage(0);
        SFH_REQUIRE(glyph && glyph->page == 0 && before);
        glyphs.push_back(glyph->glyph);
        SFH_REQUIRE(atlas->pending_uploads(0) == (texture ? 1u : 2u));
        SFH_REQUIRE(atlas->pending_pixel_bytes(0) > 0);
        pixel_store(GL_UNPACK_ALIGNMENT, 8);
        const auto uploaded = atlas->upload_page(0);
        SFH_REQUIRE(uploaded && (!texture || uploaded == texture));
        texture = uploaded;
        SFH_REQUIRE(atlas->pending_uploads(0) == 0 && atlas->pending_pixel_bytes(0) == 0);
        SFH_REQUIRE(atlas->copy_page_coverage(0) == before);
        int alignment{}, binding{};
        get_integer(GL_UNPACK_ALIGNMENT, &alignment);
        get_integer(GL_TEXTURE_BINDING_2D, &binding);
        SFH_REQUIRE(alignment == 8 && binding == 0);
        bind_texture(GL_TEXTURE_2D, texture);
        for (const auto parameter : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) {
            int wrap{};
            get_parameter(GL_TEXTURE_2D, parameter, &wrap);
            SFH_REQUIRE(wrap == 0x812f); // GL_CLAMP_TO_EDGE
        }
        bind_texture(GL_TEXTURE_2D, 0);
        bind_framebuffer(0x8d40, framebuffer); // GL_FRAMEBUFFER
        attach_texture(0x8d40, 0x8ce0, GL_TEXTURE_2D, texture, 0); // GL_COLOR_ATTACHMENT0
        SFH_REQUIRE(framebuffer_status(0x8d40) == 0x8cd5); // GL_FRAMEBUFFER_COMPLETE
        viewport(0, 0, 1, 1);
        require_viewport(1, 1, false);
        pixel_store(GL_PACK_ALIGNMENT, 1);
        read_pixels(0, 0, page_size, page_size, GL_RGBA, GL_UNSIGNED_BYTE, readback.data());
        SFH_REQUIRE(get_error() == GL_NO_ERROR);
        require_readback(readback, *before, glyphs, atlas->header().uv_scale);
        bind_framebuffer(0x8d40, 0);
    }

    atlas->release_textures();
    SFH_REQUIRE(atlas->pending_uploads(0) == 3 && atlas->pending_pixel_bytes(0) == 0);
    const auto released = atlas->copy_page_coverage(0);
    SFH_REQUIRE(released && atlas->upload_page(0));
    SFH_REQUIRE(atlas->pending_uploads(0) == 0 && atlas->pending_pixel_bytes(0) == 0);
    SFH_REQUIRE(atlas->copy_page_coverage(0) == released);
    atlas->release_textures();

    const auto pixel = atlas->create_pixel_atlas(*fixture.source.font, 24.0f / fixture.source.font->header().units_per_em);
    SFH_REQUIRE(pixel && pixel->uses_pixel_coverage());
    const auto chinese = pixel->resolve(0x6587);
    const auto coverage = pixel->copy_page_coverage(0);
    SFH_REQUIRE(chinese && coverage);
    require_pixel_atlas(*pixel, *coverage, chinese->glyph);
    const auto pixel_texture = pixel->upload_page(0);
    SFH_REQUIRE(pixel_texture && !pixel->pending_pixel_bytes(0));
    int alignment{};
    get_integer(GL_UNPACK_ALIGNMENT, &alignment);
    SFH_REQUIRE(alignment == 8);

    // ES2 luminance textures are sampled into the RGBA pbuffer, not attached to an FBO.
    const auto create_shader = graphics_function<unsigned(WINAPI*)(unsigned)>(gl, "glCreateShader");
    const auto shader_source = graphics_function<void(WINAPI*)(unsigned, int, const char* const*, const int*)>(gl, "glShaderSource");
    const auto compile_shader = graphics_function<void(WINAPI*)(unsigned)>(gl, "glCompileShader");
    const auto get_shader = graphics_function<void(WINAPI*)(unsigned, unsigned, int*)>(gl, "glGetShaderiv");
    const auto delete_shader = graphics_function<void(WINAPI*)(unsigned)>(gl, "glDeleteShader");
    const auto create_program = graphics_function<unsigned(WINAPI*)()>(gl, "glCreateProgram");
    const auto attach_shader = graphics_function<void(WINAPI*)(unsigned, unsigned)>(gl, "glAttachShader");
    const auto link_program = graphics_function<void(WINAPI*)(unsigned)>(gl, "glLinkProgram");
    const auto get_program = graphics_function<void(WINAPI*)(unsigned, unsigned, int*)>(gl, "glGetProgramiv");
    const auto use_program = graphics_function<void(WINAPI*)(unsigned)>(gl, "glUseProgram");
    const auto delete_program = graphics_function<void(WINAPI*)(unsigned)>(gl, "glDeleteProgram");
    const auto uniform_location = graphics_function<int(WINAPI*)(unsigned, const char*)>(gl, "glGetUniformLocation");
    const auto uniform_2f = graphics_function<void(WINAPI*)(int, float, float)>(gl, "glUniform2f");
    const auto draw = graphics_function<void(WINAPI*)(unsigned, int, int)>(gl, "glDrawArrays");
    const auto make_shader = [&](unsigned type, const char* source) {
        const auto shader = create_shader(type);
        shader_source(shader, 1, &source, nullptr);
        compile_shader(shader);
        int compiled{};
        get_shader(shader, 0x8b81, &compiled); // GL_COMPILE_STATUS
        SFH_REQUIRE(compiled);
        return shader;
    };
    const auto vs = make_shader(0x8b31, "void main(){gl_Position=vec4(0.,0.,0.,1.);gl_PointSize=1.;}");
    const auto fs = make_shader(0x8b30, "precision highp float; uniform sampler2D tex; uniform vec2 uv;"
        "void main(){gl_FragColor=texture2D(tex,uv);}");
    const auto program = create_program();
    attach_shader(program, vs);
    attach_shader(program, fs);
    link_program(program);
    int linked{};
    get_program(program, 0x8b82, &linked); // GL_LINK_STATUS
    SFH_REQUIRE(linked);
    delete_shader(vs);
    delete_shader(fs);
    use_program(program);
    const auto uv = uniform_location(program, "uv");
    SFH_REQUIRE(uv >= 0);
    bind_texture(GL_TEXTURE_2D, pixel_texture);
    viewport(0, 0, 1, 1);
    require_viewport(1, 1, true);
    const auto check_pixel = [&](int x, int y) {
        uniform_2f(uv, (x + .5f) / page_size, (y + .5f) / page_size);
        draw(GL_POINTS, 0, 1);
        std::array<uint8_t, 4> actual{};
        read_pixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
        SFH_REQUIRE(get_error() == GL_NO_ERROR);
        const auto expected = (*coverage)[size_t(y) * page_size + x];
        SFH_REQUIRE(actual[0] == expected && actual[1] == expected && actual[2] == expected && actual[3] == 255);
    };
    const int x = chinese->glyph.texture_x % page_size;
    const int y = chinese->glyph.texture_y;
    const int width = static_cast<int>(std::ceil((chinese->glyph.box_right - chinese->glyph.offset_x) * pixel->header().uv_scale));
    const int height = static_cast<int>(std::ceil((chinese->glyph.box_bottom - chinese->glyph.offset_y) * pixel->header().uv_scale));
    for (int row = -1; row <= height; ++row)
        for (int col = -1; col <= width; ++col) check_pixel(x + col, y + row);
    for (int i = 1; i <= border; ++i) check_pixel(page_size - i, 0);
    use_program(0);
    delete_program(program);
    pixel->release_textures();
    delete_framebuffers(1, &framebuffer);
    SFH_REQUIRE(make_current(display, nullptr, nullptr, nullptr));
    SFH_REQUIRE(destroy_context(display, context) && destroy_surface(display, surface) && terminate(display));
}

SFH_TEST(dynamic_font_atlas_wgl_readback_preserves_pixels_and_unpack_state) {
    // The atlas caches the loaded entry points for the lifetime of the process.
    static const auto gl = LoadLibraryExW(L"opengl32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    SFH_REQUIRE(gl);
    const auto create_context = graphics_function<decltype(&wglCreateContext)>(gl, "wglCreateContext");
    const auto make_current = graphics_function<decltype(&wglMakeCurrent)>(gl, "wglMakeCurrent");
    const auto delete_context = graphics_function<decltype(&wglDeleteContext)>(gl, "wglDeleteContext");
    const auto get_error = graphics_function<decltype(&glGetError)>(gl, "glGetError");
    const auto get_integer = graphics_function<decltype(&glGetIntegerv)>(gl, "glGetIntegerv");
    const auto pixel_store = graphics_function<decltype(&glPixelStorei)>(gl, "glPixelStorei");
    const auto gen_textures = graphics_function<decltype(&glGenTextures)>(gl, "glGenTextures");
    const auto bind_texture = graphics_function<decltype(&glBindTexture)>(gl, "glBindTexture");
    const auto delete_textures = graphics_function<decltype(&glDeleteTextures)>(gl, "glDeleteTextures");
    const auto get_tex_image = graphics_function<decltype(&glGetTexImage)>(gl, "glGetTexImage");
    const auto get_tex_level = graphics_function<decltype(&glGetTexLevelParameteriv)>(gl, "glGetTexLevelParameteriv");
    const auto get_parameter = graphics_function<decltype(&glGetTexParameteriv)>(gl, "glGetTexParameteriv");

    const auto window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                        0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
    SFH_REQUIRE(window);
    const auto dc = GetDC(window);
    SFH_REQUIRE(dc);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    pfd.iLayerType = PFD_MAIN_PLANE;
    const auto format = ChoosePixelFormat(dc, &pfd);
    SFH_REQUIRE(format && SetPixelFormat(dc, format, &pfd));
    const auto context = create_context(dc);
    SFH_REQUIRE(context && make_current(dc, context));
    const auto wgl_proc = graphics_function<decltype(&wglGetProcAddress)>(gl, "wglGetProcAddress");
    const auto modern_entry = wgl_proc("wglCreateContextAttribsARB");
    const auto entry_value = reinterpret_cast<std::uintptr_t>(modern_entry);
    SFH_REQUIRE(entry_value > 3 && entry_value != ~std::uintptr_t{});
    const auto create_modern = std::bit_cast<HGLRC(WINAPI*)(HDC, HGLRC, const int*)>(modern_entry);
    constexpr int attributes[]{0x2091, 3, 0x2092, 2, 0x9126, 1, 0};
    const auto modern_context = create_modern(dc, nullptr, attributes);
    SFH_REQUIRE(modern_context && make_current(dc, modern_context) && delete_context(context));
    SFH_REQUIRE(sfh::DynamicFontAtlas::has_current_context());
    SFH_REQUIRE(sfh::DynamicFontAtlas::current_context() == modern_context);
    const auto viewport = graphics_function<decltype(&glViewport)>(gl, "glViewport");
    const auto gen_framebuffers = std::bit_cast<void(WINAPI*)(int, unsigned*)>(wgl_proc("glGenFramebuffers"));
    const auto bind_framebuffer = std::bit_cast<void(WINAPI*)(unsigned, unsigned)>(wgl_proc("glBindFramebuffer"));
    const auto delete_framebuffers = std::bit_cast<void(WINAPI*)(int, const unsigned*)>(wgl_proc("glDeleteFramebuffers"));
    SFH_REQUIRE(gen_framebuffers && bind_framebuffer && delete_framebuffers);
    constexpr unsigned framebuffer_target = 0x8d40; // GL_FRAMEBUFFER
    GLuint framebuffer{};
    gen_framebuffers(1, &framebuffer);
    SFH_REQUIRE(framebuffer);
    viewport(0, 0, 64, 64);
    require_viewport(64, 64, true);
    bind_framebuffer(framebuffer_target, framebuffer);
    require_viewport(64, 64, false);
    viewport(0, 0, 17, 29);
    require_viewport(17, 29, false);
    bind_framebuffer(framebuffer_target, 0);
    require_viewport(17, 29, false);
    viewport(0, 0, 64, 64);
    require_viewport(64, 64, true);
    delete_framebuffers(1, &framebuffer);
    SFH_REQUIRE(sfh::DynamicFontAtlas::display_scale() == 0.f);
    viewport(0, 0, 64, 0);
    for (int i = 0; i < 64; ++i) sfh::DynamicFontAtlas::viewport_info();
    require_viewport(64, 0, false);
    viewport(0, 0, 64, 64);
    require_viewport(64, 64, true);

    GLuint prior_binding{};
    gen_textures(1, &prior_binding);
    SFH_REQUIRE(prior_binding);
    bind_texture(GL_TEXTURE_2D, prior_binding);
    pixel_store(GL_PACK_ALIGNMENT, 1);

    const WesternFixture fixture(static_cast<std::uint16_t>(raster_em));
    const auto atlas = sfh::DynamicFontAtlas::create(atlas_options(), fixture.western());
    SFH_REQUIRE(atlas && atlas->header().uv_scale == 1.0f);
    const auto western = atlas->resolve('A');
    SFH_REQUIRE(western && western->page == 0);
    std::vector<sfh::Glyph> glyphs{western->glyph};
    Pixels readback(page_bytes);
    GLuint texture{};
    for (const auto cp : {0x9f98u, 0x6587u}) {
        const auto chinese = atlas->resolve(cp);
        SFH_REQUIRE(chinese && chinese->page == 0 && chinese->glyph.codepoint == cp);
        glyphs.push_back(chinese->glyph);
        const auto expected = atlas->copy_page_coverage(0);
        SFH_REQUIRE(expected && expected->size() == readback.size());
        SFH_REQUIRE(atlas->pending_uploads(0) == (texture ? 1u : 2u));
        const std::array<std::pair<GLenum, GLint>, 4> unpack{{
            {GL_UNPACK_ROW_LENGTH, 7}, {GL_UNPACK_SKIP_ROWS, 1},
            {GL_UNPACK_SKIP_PIXELS, 2}, {GL_UNPACK_ALIGNMENT, texture ? 8 : 4},
        }};
        for (const auto& [parameter, value] : unpack) pixel_store(parameter, value);
        SFH_REQUIRE(get_error() == GL_NO_ERROR);
        pixel_store(GL_UNPACK_ALIGNMENT, 3); // Leave GL_INVALID_VALUE pending for upload_page.
        const auto uploaded = atlas->upload_page(0);
        SFH_REQUIRE(uploaded && uploaded != prior_binding && (!texture || uploaded == texture));
        texture = uploaded;
        SFH_REQUIRE(get_error() == GL_NO_ERROR);
        SFH_REQUIRE(atlas->pending_uploads(0) == 0 && atlas->pending_pixel_bytes(0) == 0);

        GLint binding{};
        get_integer(GL_TEXTURE_BINDING_2D, &binding);
        SFH_REQUIRE(static_cast<GLuint>(binding) == prior_binding);
        for (const auto& [parameter, value] : unpack) {
            GLint actual{};
            get_integer(parameter, &actual);
            SFH_REQUIRE(actual == value);
        }

        bind_texture(GL_TEXTURE_2D, texture);
        GLint internal_format{};
        get_tex_level(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &internal_format);
        SFH_REQUIRE(internal_format == GL_RGBA8);
        for (const auto parameter : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) {
            GLint wrap{};
            get_parameter(GL_TEXTURE_2D, parameter, &wrap);
            SFH_REQUIRE(wrap == 0x812f); // GL_CLAMP_TO_EDGE
        }
        get_tex_image(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, readback.data());
        bind_texture(GL_TEXTURE_2D, prior_binding);
        SFH_REQUIRE(get_error() == GL_NO_ERROR);
        require_readback(readback, *expected, glyphs, atlas->header().uv_scale);
    }

    atlas->release_textures();
    const auto pixel = atlas->create_pixel_atlas(*fixture.source.font, 24.0f / fixture.source.font->header().units_per_em);
    SFH_REQUIRE(pixel);
    const auto glyph = pixel->resolve(0x6587);
    const auto pixel_snapshot = pixel->copy_page_coverage(0);
    SFH_REQUIRE(glyph && pixel_snapshot);
    require_pixel_atlas(*pixel, *pixel_snapshot, glyph->glyph);
    const auto pixel_texture = pixel->upload_page(0);
    SFH_REQUIRE(pixel_texture && !pixel->pending_pixel_bytes(0));
    bind_texture(GL_TEXTURE_2D, pixel_texture);
    GLint internal_format{};
    get_tex_level(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &internal_format);
    SFH_REQUIRE(internal_format == 0x8229); // GL_R8
    Pixels coverage(pixel_page_bytes);
    get_tex_image(GL_TEXTURE_2D, 0, 0x1903, GL_UNSIGNED_BYTE, coverage.data()); // GL_RED
    SFH_REQUIRE(get_error() == GL_NO_ERROR);
    require_pixel_atlas(*pixel, coverage, glyph->glyph);
    const int x = glyph->glyph.texture_x % page_size;
    const int y = glyph->glyph.texture_y;
    const int width = static_cast<int>(std::ceil((glyph->glyph.box_right - glyph->glyph.offset_x) * pixel->header().uv_scale));
    const int height = static_cast<int>(std::ceil((glyph->glyph.box_bottom - glyph->glyph.offset_y) * pixel->header().uv_scale));
    for (int row = -border; row < height + border; ++row) {
        const auto offset = size_t(y + row) * page_size + x - border;
        SFH_REQUIRE(std::equal(coverage.begin() + offset, coverage.begin() + offset + width + 2 * border,
            pixel_snapshot->begin() + offset));
    }
    for (size_t row = 0; row < page_size; ++row)
        for (size_t col = page_size - border; col < page_size; ++col)
            SFH_REQUIRE(coverage[row * page_size + col] == 0);
    pixel->release_textures();
    for (const auto mode : {sfh::FontSubpixel::rgb, sfh::FontSubpixel::bgr}) {
        auto options = atlas_options();
        options.subpixel = mode;
        const auto lcd = sfh::DynamicFontAtlas::create(options, fixture.western(), 24.f / raster_em);
        constexpr std::array<std::uint32_t, 2> text{'A', U'文'};
        std::array<sfh::DynamicAtlasGlyph, text.size()> mixed{};
        SFH_REQUIRE(lcd && lcd->resolve_run(text, mixed) == 0);
        const auto expected = lcd->copy_page_coverage(0);
        const auto uploaded = lcd->upload_page(0);
        SFH_REQUIRE(expected && uploaded && lcd->pending_pixel_bytes(0) == 0);
        SFH_REQUIRE(lcd->copy_page_coverage(0) == expected);
        bind_texture(GL_TEXTURE_2D, uploaded);
        get_tex_level(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &internal_format);
        SFH_REQUIRE(internal_format == GL_RGBA8);
        get_tex_image(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, readback.data());
        SFH_REQUIRE(get_error() == GL_NO_ERROR);
        const std::array copied{mixed[0].glyph, mixed[1].glyph};
        require_readback(readback, *expected, copied, lcd->header().uv_scale);
        lcd->release_textures();
    }
    delete_textures(1, &prior_binding);
    SFH_REQUIRE(make_current(nullptr, nullptr) && delete_context(modern_context));
    require_viewport(0, 0, false);
    SFH_REQUIRE(ReleaseDC(window, dc) && DestroyWindow(window));
}

SFH_TEST(dynamic_font_atlas_publishes_more_than_3600_unique_glyphs_across_pages) {
    if (!performance_enabled()) {
        std::printf("SKIP H4 capacity: set SFH_H4_PERF=1\n");
        return;
    }
    const WesternFixture fixture;
    auto options = atlas_options();
    const auto start = std::chrono::steady_clock::now();
    const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(atlas);
    std::vector<std::uint64_t> slots;
    std::vector<sfh::DynamicAtlasGlyph> edge_glyphs;
    std::vector<size_t> glyphs_per_page(atlas->page_limit());
    constexpr std::uint32_t first = 0x4e00;
    constexpr std::uint32_t count = 3650;
    size_t pages_at_3600{};
    bool near_bottom{};
    for (auto cp = first; cp < first + count; ++cp) {
        const auto glyph = atlas->resolve(cp);
        SFH_REQUIRE(glyph && glyph->glyph.codepoint == cp);
        SFH_REQUIRE(glyph->glyph.texture_x / page_size == 4);
        SFH_REQUIRE(glyph->page < glyphs_per_page.size());
        ++glyphs_per_page[glyph->page];
        slots.push_back((std::uint64_t{glyph->page} << 32) |
                        (std::uint32_t{glyph->glyph.texture_y} << 16) | glyph->glyph.texture_x);
        if (cp == first + 3599) pages_at_3600 = atlas->page_count();
        const int x = glyph->glyph.texture_x % page_size;
        const int y = glyph->glyph.texture_y % page_size;
        const int width = glyph->glyph.box_right - glyph->glyph.offset_x;
        const int height = glyph->glyph.box_bottom - glyph->glyph.offset_y;
        const bool bottom = y + height + border > page_size - 64;
        near_bottom |= bottom;
        if (x == border || y == border || x + width + border > page_size - 64 || bottom)
            edge_glyphs.push_back(*glyph);
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    SFH_REQUIRE(pages_at_3600 >= 4 && atlas->page_count() <= options.max_pages);
    SFH_REQUIRE(near_bottom);
    std::sort(slots.begin(), slots.end());
    SFH_REQUIRE(std::adjacent_find(slots.begin(), slots.end()) == slots.end());
    const auto face = open_face(options.primary.file);
    for (std::uint16_t page = 0; page < atlas->page_count(); ++page) {
        SFH_REQUIRE(atlas->pending_uploads(page) == glyphs_per_page[page] + 1);
        SFH_REQUIRE(atlas->pending_pixel_bytes(page) > 0);
        SFH_REQUIRE(atlas->pending_pixel_bytes(page) + atlas->western_template_bytes() <=
                    page_bytes);
        const auto pixels = atlas->copy_page_coverage(page);
        SFH_REQUIRE(pixels);
        for (const auto& entry : edge_glyphs) {
            if (entry.page != page) continue;
            const auto reference = sfh::generate_msdf(*face.Get(), glyph_index(*face.Get(), entry.glyph.codepoint),
                raster_em, false, border, pixel_range);
            SFH_REQUIRE(reference);
            require_tile(*pixels, entry.glyph, atlas->header().uv_scale, *reference);
        }
    }
    std::printf("H4 capacity font=ChillDuanHeiSongPro_Regular.otf glyphs=3600 pages=%zu "
        "glyphs=%u pages=%zu elapsed=%.3f ms\n", pages_at_3600, count, atlas->page_count(), elapsed);
}

SFH_TEST(dynamic_font_atlas_reports_cold_complex_glyph_latency) {
    if (!performance_enabled()) {
        std::printf("SKIP H4 latency: set SFH_H4_PERF=1\n");
        return;
    }
    std::array<std::uint32_t, 80> line{};
    std::copy(complex.begin(), complex.end(), line.begin());
    constexpr std::uint32_t extreme = 0x9f98; // Three dragons, 48 strokes.
    line[complex.size()] = extreme;
    for (size_t i = complex.size() + 1; i < line.size(); ++i) line[i] = 0x5b00 + static_cast<std::uint32_t>(i);
    std::vector<double> all_complex;
    const auto originals = sfh::load_original_western_fonts(sfh::test::game_directory());
    SFH_REQUIRE(originals);
    for (const auto& profile : release_profiles) {
        const auto& original = (*originals)[sfh::vector_font_profile_index(profile.name)];
        SFH_REQUIRE(original.master);
        auto options = profile_options(profile);
        std::vector<double> elapsed;
        std::vector<double> extremes;
        std::vector<double> batches;
        std::vector<double> prewarm;
        for (int sample = 0; sample < 3; ++sample) {
            const auto atlas = sfh::DynamicFontAtlas::create(options, {*original.master, original.coverage});
            SFH_REQUIRE(atlas);
            for (const auto cp : complex) {
                const auto start = std::chrono::steady_clock::now();
                const auto glyph = atlas->resolve(cp);
                const auto end = std::chrono::steady_clock::now();
                SFH_REQUIRE(glyph && glyph->glyph.codepoint == cp);
                elapsed.push_back(std::chrono::duration<double, std::milli>(end - start).count());
            }
            const auto start = std::chrono::steady_clock::now();
            const auto glyph = atlas->resolve(extreme);
            const auto end = std::chrono::steady_clock::now();
            SFH_REQUIRE(glyph && glyph->glyph.codepoint == extreme);
            extremes.push_back(std::chrono::duration<double, std::milli>(end - start).count());

            const auto cold_start = std::chrono::steady_clock::now();
            const auto cold = sfh::DynamicFontAtlas::create(options, {*original.master, original.coverage});
            SFH_REQUIRE(cold);
            std::array<sfh::DynamicAtlasGlyph, line.size()> glyphs{};
            const auto warm_start = std::chrono::steady_clock::now();
            const auto page = cold->resolve_run(line, glyphs);
            const auto cold_end = std::chrono::steady_clock::now();
            prewarm.push_back(std::chrono::duration<double, std::milli>(cold_end - warm_start).count());
            SFH_REQUIRE(page);
            for (size_t i = 0; i < line.size(); ++i) {
                SFH_REQUIRE(glyphs[i].page == *page && glyphs[i].glyph.codepoint == line[i]);
            }
            batches.push_back(std::chrono::duration<double, std::milli>(cold_end - cold_start).count());
        }
        all_complex.insert(all_complex.end(), elapsed.begin(), elapsed.end());
        std::sort(elapsed.begin(), elapsed.end());
        std::sort(extremes.begin(), extremes.end());
        std::sort(batches.begin(), batches.end());
        std::sort(prewarm.begin(), prewarm.end());
        std::printf("H4 profile=%s parallel prewarm 80 distinct glyphs p50=%.4f ms\n",
            profile.name, prewarm[prewarm.size() / 2]);
        const double median = 0.5 * (elapsed[(elapsed.size() - 1) / 2] + elapsed[elapsed.size() / 2]);
        std::printf("H4 profile=%s cold complex glyph n=%zu p50=%.4f ms p95=%.4f ms max=%.4f ms\n",
            profile.name, elapsed.size(), median,
            elapsed[(elapsed.size() * 95 + 99) / 100 - 1], elapsed.back());
        std::printf("H4 profile=%s extreme U+9F98 n=%zu p50=%.4f ms max=%.4f ms\n",
            profile.name, extremes.size(), extremes[extremes.size() / 2], extremes.back());
        std::printf("H4 profile=%s cold screen create+resolve 80 distinct glyphs n=%zu p50=%.4f ms max=%.4f ms\n",
            profile.name, batches.size(), batches[batches.size() / 2], batches.back());
    }
    std::sort(all_complex.begin(), all_complex.end());
    const auto middle = all_complex.size() / 2;
    std::printf("H4 all profiles cold complex glyph n=%zu p50=%.4f ms\n", all_complex.size(),
                (all_complex[middle-1] + all_complex[middle]) * 0.5);
}
