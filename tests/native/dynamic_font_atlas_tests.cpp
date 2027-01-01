#include "sfh/dynamic_font_atlas.h"
#include "sfh/atlas_image.h"
#include "sfh/msdf_generator.h"
#include "../../runtime/src/outline_bold.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <set>
#include <tuple>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <GL/gl.h>
#pragma comment(lib, "opengl32.lib")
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

const auto font_directory = std::filesystem::path(__FILEW__).parent_path().parent_path().parent_path()
    / L"config" / L"font-shared";
const auto cjk_font = font_directory / L"ChillDuanHeiSongPro_Regular.otf";

using Atlas = sfh::DynamicFontAtlas;
using Mode = sfh::FontSubpixel;
constexpr std::uint16_t layout_em = 4096;

struct WesternFixture {
    static constexpr std::uint16_t side = 32;
    sfh::ParseResult source;
    Pixels coverage = Pixels(side * side, 255);

    explicit WesternFixture(std::uint16_t units = layout_em) {
        constexpr std::array<sfh::DiskGlyph, 3> glyphs{{
            {'A', 7, 1, -7, 5, -4, 5, 7, 0}, {' ', 4}, {0xa0, 4},
        }};
        sfh::DiskHeader header{{'f','o','n','t','e','x','0','2'}, 3, 0, 0, 16, 12, 2, units, side, raster_em / units};
        std::array<std::byte, sizeof(header) + sizeof(glyphs)> bytes{};
        std::memcpy(bytes.data(), &header, sizeof(header));
        std::memcpy(bytes.data() + sizeof(header), glyphs.data(), sizeof(glyphs));
        source = sfh::parse_font(bytes, {side, side});
        SFH_REQUIRE(source.ok());
        for (int y = 7; y < 10; ++y) std::fill_n(coverage.begin() + y * side + 5, 4, uint8_t{64});
    }

    sfh::DynamicWesternFont western() const { return {*source.font, coverage}; }
};

sfh::DynamicFontAtlasOptions atlas_options() {
    sfh::DynamicFontAtlasOptions options;
    options.primary.file = cjk_font;
    options.calibration = sfh::DynamicFontCalibration{raster_em, 0.0f};
    return options;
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

// Both the shader and the native run extend past the ink rectangle.
Pixels tile(const Pixels& page, const sfh::Glyph& glyph, float uv, int padding = 0) {
    const auto channels = page.size() / pixel_page_bytes;
    const int x = glyph.texture_x % page_size;
    const int y = glyph.texture_y;
    const int width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv));
    const int height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv));
    SFH_REQUIRE(width > 0 && height > 0 && x >= border && y >= border);
    SFH_REQUIRE(x + width + border <= page_size && y + height + border <= page_size);
    Pixels result;
    for (int row = -padding; row < height + padding; ++row) {
        const auto first = page.begin() + (size_t(y + row) * page_size + x - padding) * channels;
        result.insert(result.end(), first, first + (width + 2 * padding) * channels);
    }
    return result;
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
    wchar_t fonts[MAX_PATH]{};
    if (!std::filesystem::is_regular_file(options.primary.file) && GetEnvironmentVariableW(L"SFH_H4_FONT_DIR", fonts, MAX_PATH))
        options.primary.file = std::filesystem::path(fonts) / options.primary.file.filename();
    options.calibration = profile.calibration;
    options.bold = profile.bold;
    options.italic = profile.italic;
    options.official_fallback.file = cjk_font;
    options.additional_fallbacks.push_back({font_directory / L"SorceryFallbackSymbols.ttf"});
    return options;
}

// FreeType 2.13.3 (FreeType License). Compare atlas glyphs to an independent
// face using light hinting and horizontal stroke support.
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

    Pixels raster(std::uint32_t cp, float em, Mode mode = Mode::off) const {
        SFH_REQUIRE(!FT_Set_Char_Size(face, 0, std::lround(em * 64.f), 72, 72));
        const auto index = FT_Get_Char_Index(face, cp);
        SFH_REQUIRE(index);
        SFH_REQUIRE(!FT_Load_Glyph(face, index, FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT));
        const auto slot = face->glyph;
        if (slot->outline.n_points) {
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
        Pixels result;
        for (unsigned y = 0; y < bitmap.rows; ++y) {
            const auto* row = bitmap.buffer + y * bitmap.pitch;
            for (unsigned x = 0; x < bitmap.width; x += 3) {
                const auto* rgb = row + x;
                if (mode != Mode::off) {
                    result.push_back(rgb[mode == Mode::rgb ? 0 : 2]);
                    result.push_back(rgb[1]);
                    result.push_back(rgb[mode == Mode::rgb ? 2 : 0]);
                }
                result.push_back(static_cast<std::uint8_t>((rgb[0] + rgb[1] + rgb[2] + 1) / 3));
            }
        }
        return result;
    }
};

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

}

SFH_TEST(dynamic_font_atlas_msdf_generates_ttf_otf_and_ttc_outlines) {
    const WesternFixture fixture(64);
    wchar_t windows[MAX_PATH]{};
    SFH_REQUIRE(GetWindowsDirectoryW(windows, MAX_PATH));
    const auto collection = std::filesystem::path(windows) / L"Fonts" / L"simsun.ttc";
    for (const auto& path : {font_directory / L"京華老宋体GB.ttf", cjk_font, collection}) {
        auto options = atlas_options();
        options.primary = {path, {}, path == collection ? 1u : 0u};
        const auto face = open_face(path, options.primary.face_index);
        const auto index = glyph_index(*face.Get(), 0x6587);
        const auto empty = sfh::generate_msdf(*face.Get(), glyph_index(*face.Get(), ' '),
            raster_em, false, border, pixel_range);
        SFH_REQUIRE(empty && empty->left == 0 && empty->top == 0);
        SFH_REQUIRE(empty->width == 0 && empty->height == 0 && empty->rgba.empty());
        for (const bool italic : {false, true}) {
            const auto bitmap = sfh::generate_msdf(*face.Get(), index, raster_em, italic, border, pixel_range);
            SFH_REQUIRE(bitmap);
            require_msdf(*bitmap);
            options.italic = italic;
            const auto atlas = Atlas::create(options, fixture.western());
            SFH_REQUIRE(atlas);
            const auto glyph = atlas->resolve(U'文');
            const auto page = atlas->copy_page_coverage(0);
            SFH_REQUIRE(glyph && glyph->glyph.texture_x / page_size == 4 && page && page->size() == page_bytes);
            SFH_REQUIRE(tile(*page, glyph->glyph, atlas->header().uv_scale, border) == bitmap->rgba);
        }
    }
}

SFH_TEST(dynamic_font_atlas_msdf_nine_release_profiles_keep_western_layout_and_footprints) {
    const auto originals = sfh::load_original_western_fonts(sfh::test::game_directory());
    SFH_REQUIRE(originals);
    for (const auto& profile : release_profiles) {
        const auto& original = (*originals)[sfh::vector_font_profile_index(profile.name)];
        SFH_REQUIRE(original.master);
        auto options = profile_options(profile);
        const auto atlas = Atlas::create(options, {*original.master, original.coverage});
        SFH_REQUIRE(atlas);
        const auto& before = original.master->header();
        const auto& after = atlas->header();
        const float expected_uv = raster_em / (options.calibration->pixel_size * options.scale) * before.uv_scale;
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
        const auto chinese = atlas->resolve(U'文');
        SFH_REQUIRE(chinese && chinese->glyph.texture_x / page_size == 4);
        if (std::string_view(profile.name) != "Baskerville") continue;
        const auto pixel = atlas->create_pixel_atlas(*original.master, 24.f / before.units_per_em);
        SFH_REQUIRE(pixel);
        for (const auto cp : cjk_punctuation) {
            const auto msdf = atlas->resolve(cp);
            const auto gray = pixel->resolve(cp);
            SFH_REQUIRE(msdf && msdf->glyph.texture_x / page_size == 4);
            SFH_REQUIRE(gray && gray->glyph.texture_x / page_size == 1);
            SFH_REQUIRE(msdf->metrics.em_units == gray->metrics.em_units);
        }
        const auto large = atlas->create_pixel_atlas(*original.master, max_pixel_em / before.units_per_em);
        SFH_REQUIRE(large && large->western_template_bytes() < pixel_page_bytes);
        const auto western = large->resolve('A');
        SFH_REQUIRE(western && western->glyph.texture_x / page_size == 1);
        require_layout(western->glyph, *original.master->glyph_for('A'));
    }
}

SFH_TEST(dynamic_font_atlas_copies_western_coverage_and_uses_official_fallback) {
    const WesternFixture fixture(64);
    auto options = atlas_options();
    options.official_fallback = options.primary;
    options.primary.file = font_directory / L"SorceryFallbackSymbols.ttf";
    const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(atlas && atlas->pending_uploads(0) == 1);
    constexpr std::array<uint32_t, 4> text{'A', U'龘', U'文', U'文'};
    std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
    SFH_REQUIRE(atlas->resolve_run(text, glyphs) == 0);
    SFH_REQUIRE(glyphs[1].glyph.codepoint == text[1] && glyphs[1].glyph.texture_x / page_size == 4);
    SFH_REQUIRE(glyphs[2].glyph.texture_x == glyphs[3].glyph.texture_x);
    SFH_REQUIRE(glyphs[2].glyph.texture_y == glyphs[3].glyph.texture_y);
    const auto page = atlas->copy_page_coverage(0);
    SFH_REQUIRE(page && page->size() == page_bytes);
    const auto western = tile(*page, glyphs.front().glyph, 1.f);
    SFH_REQUIRE(western.size() == 48 && std::count(western.begin(), western.end(), 64) == 12);
    SFH_REQUIRE(atlas->pending_uploads(0) == 3 && atlas->pending_pixel_bytes(0) > 0);
    SFH_REQUIRE(atlas->resolve(text[1]) && atlas->pending_uploads(0) == 3);

    const auto bytes = atlas->pending_pixel_bytes(0);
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
        SFH_REQUIRE(atlas->page_count() == 1 && atlas->pending_uploads(0) == 3);
        SFH_REQUIRE(atlas->pending_pixel_bytes(0) == bytes && atlas->copy_page_coverage(0) == page);
    }
    SFH_REQUIRE(!atlas->copy_page_coverage(1));
}

SFH_TEST(dynamic_font_atlas_freetype_pixel_sizes_preserve_float_uv_and_blank_planes) {
    const WesternFixture fixture;
    const auto options = atlas_options();
    const auto base = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(base && !base->uses_pixel_coverage());
    SFH_REQUIRE(!base->create_pixel_atlas(*fixture.source.font, .49f / layout_em));
    SFH_REQUIRE(base->create_pixel_atlas(*fixture.source.font, .5f / layout_em));
    SFH_REQUIRE(!base->create_pixel_atlas(*fixture.source.font, (max_pixel_em + 1) / layout_em));
    const auto reference_face = open_face(options.primary.file);
    const ReferenceFace reference(options.primary.file);
    for (const float em : {20.375f, max_pixel_em}) {
        const float uv = em / layout_em;
        const auto atlas = base->create_pixel_atlas(*fixture.source.font, uv);
        SFH_REQUIRE(atlas && atlas->uses_pixel_coverage() && atlas->header().uv_scale == uv);
        SFH_REQUIRE(std::abs(atlas->header().uv_scale * atlas->header().units_per_em - em) < 1e-5f);
        constexpr std::array<std::uint32_t, 7> text{'A', 0x6587, ' ', 0x00a0, 0x200b, '\r', '\n'};
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        SFH_REQUIRE(atlas->resolve_run(text, glyphs) == 0);
        const auto pixels = atlas->copy_page_coverage(0);
        SFH_REQUIRE(pixels);
        const auto& glyph = glyphs[1].glyph;
        SFH_REQUIRE(tile(*pixels, glyph, uv) == reference.raster(text[1], em));
        require_physical_advance(glyph, uv, physical_advance(*reference_face.Get(), text[1], em));
        SFH_REQUIRE(glyphs[2].glyph.x_advance == 4 && glyphs[3].glyph.x_advance == 4);
        for (size_t i = 2; i < glyphs.size(); ++i) {
            const auto& blank = glyphs[i].glyph;
            SFH_REQUIRE(blank.texture_x == sfh::DynamicFontAtlas::blank_texture_x && blank.texture_y == 0);
            SFH_REQUIRE(blank.box_right == blank.offset_x && blank.box_bottom == blank.offset_y);
        }
    }
}

SFH_TEST(dynamic_font_atlas_parallel_lcd_and_gray_match_freetype) {
    const WesternFixture fixture(64);
    auto options = atlas_options();
    const ReferenceFace reference(cjk_font);
    std::array<uint32_t, 81> text{};
    std::iota(text.begin() + 1, text.end(), 0x4e00u);
    text[0] = 'A';
    for (const auto mode : {Mode::off, Mode::rgb, Mode::bgr}) {
        options.subpixel = mode;
        const auto base = Atlas::create(options, fixture.western());
        SFH_REQUIRE(base && base->subpixel() == Mode::off);
        const auto atlas = base->create_pixel_atlas(*fixture.source.font, 24.f / raster_em);
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        SFH_REQUIRE(atlas && atlas->subpixel() == mode && atlas->resolve_run(text, glyphs) == 0);
        SFH_REQUIRE(atlas->pending_uploads(0) == text.size());
        const auto page = atlas->copy_page_coverage(0);
        SFH_REQUIRE(page && page->size() == (mode == Mode::off ? pixel_page_bytes : page_bytes));
        const auto uv = atlas->header().uv_scale;
        const auto western = tile(*page, glyphs[0].glyph, uv);
        SFH_REQUIRE(std::ranges::all_of(western, [](auto value) { return value == 64; }));
        for (size_t i = 1; i < text.size(); ++i) {
            const auto& glyph = glyphs[i].glyph;
            SFH_REQUIRE(glyph.codepoint == text[i] && glyph.texture_x / page_size == 1);
            SFH_REQUIRE(tile(*page, glyph, uv) == reference.raster(text[i], 24.f, mode));
        }
    }
}

SFH_TEST(dynamic_font_atlas_outline_bold_preserves_real_weight_and_limits_dense_strokes) {
    const WesternFixture fixture;
    constexpr std::array<uint32_t, 5> text{U'一', U'永', U'藏', U'囊', U'鬱'};
    for (const auto index : {0, 5}) {
        auto options = profile_options(release_profiles[index]);
        options.calibration = sfh::DynamicFontCalibration{raster_em, 0.f};
        const auto face = open_face(options.primary.file);
        const float ratio = sfh::measure_stem_ratio(*face.Get());
        SFH_REQUIRE(std::abs(ratio - (index == 0 ? .34f : .78f)) < .12f);
        const ReferenceFace reference(options.primary.file);
        for (const float em : {29.f, 48.f, 64.f}) {
            const auto uv = em / layout_em;
            options.bold = true;
            const auto atlas = Atlas::create(options, fixture.western(), uv);
            std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
            SFH_REQUIRE(atlas && atlas->resolve_run(text, glyphs) == 0);
            const auto page = atlas->copy_page_coverage(0);
            SFH_REQUIRE(page);
            std::array<double, text.size()> gain{};
            for (size_t i = 0; i < text.size(); ++i) {
                const auto& glyph = glyphs[i].glyph;
                const auto mask = tile(*page, glyph, uv);
                const auto plain = reference.raster(text[i], em);
                const int advance = physical_advance(*face.Get(), text[i], em);
                if (index == 5) {
                    SFH_REQUIRE(mask == plain);
                    require_physical_advance(glyph, uv, advance);
                    continue;
                }
                require_physical_advance(glyph, uv, advance + (em >= 64.f ? 2 : 1));
                const auto ink = std::accumulate(mask.begin(), mask.end(), 0.);
                gain[i] = ink / std::accumulate(plain.begin(), plain.end(), 0.) - 1.;
                SFH_REQUIRE(gain[i] > 0);
            }
            if (index == 0 && em < 64.f) {
                const auto dense = (gain[2] + gain[3] + gain[4]) / 3;
                SFH_REQUIRE(dense < .8 * (gain[0] + gain[1]) / 2);
            }
        }
    }
}

SFH_TEST(dynamic_font_atlas_publishes_more_than_3600_unique_glyphs_across_pages) {
    const WesternFixture fixture(64);
    const auto atlas = Atlas::create(atlas_options(), fixture.western());
    SFH_REQUIRE(atlas);
    std::set<std::tuple<uint16_t, uint16_t, uint16_t>> slots;
    std::vector<size_t> counts(atlas->page_limit());
    for (uint32_t cp = 0x4e00; cp < 0x4e00 + 3650; ++cp) {
        const auto glyph = atlas->resolve(cp);
        SFH_REQUIRE(glyph && glyph->glyph.codepoint == cp && glyph->page < counts.size());
        SFH_REQUIRE(glyph->glyph.texture_x / page_size == 4);
        SFH_REQUIRE(slots.emplace(glyph->page, glyph->glyph.texture_x, glyph->glyph.texture_y).second);
        ++counts[glyph->page];
        if (slots.size() == 3600) SFH_REQUIRE(atlas->page_count() >= 4);
    }
    for (uint16_t page = 0; page < atlas->page_count(); ++page) {
        SFH_REQUIRE(atlas->pending_uploads(page) == counts[page] + 1);
        SFH_REQUIRE(atlas->pending_pixel_bytes(page) > 0);
        SFH_REQUIRE(atlas->pending_pixel_bytes(page) + atlas->western_template_bytes() <= page_bytes);
    }
}

SFH_TEST(dynamic_font_atlas_wgl_readback_preserves_pixels_and_unpack_state) {
    const auto window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                        0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
    SFH_REQUIRE(window);
    const auto dc = GetDC(window);
    SFH_REQUIRE(dc);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
    pfd.cColorBits = 24;
    const auto format = ChoosePixelFormat(dc, &pfd);
    SFH_REQUIRE(format && SetPixelFormat(dc, format, &pfd));
    const auto context = wglCreateContext(dc);
    SFH_REQUIRE(context && wglMakeCurrent(dc, context));
    const auto modern_entry = wglGetProcAddress("wglCreateContextAttribsARB");
    const auto entry_value = reinterpret_cast<std::uintptr_t>(modern_entry);
    SFH_REQUIRE(entry_value > 3 && entry_value != ~std::uintptr_t{});
    const auto create_modern = std::bit_cast<HGLRC(WINAPI*)(HDC, HGLRC, const int*)>(modern_entry);
    constexpr int attributes[]{0x2091, 3, 0x2092, 2, 0x9126, 1, 0};
    const auto modern_context = create_modern(dc, nullptr, attributes);
    SFH_REQUIRE(modern_context && wglMakeCurrent(dc, modern_context) && wglDeleteContext(context));
    SFH_REQUIRE(sfh::DynamicFontAtlas::current_context() == modern_context);
    const WesternFixture fixture(64);
    for (const auto em : {0.f, 24.f}) {
        const auto atlas = Atlas::create(atlas_options(), fixture.western(),
                                         em > 0 ? std::optional{em / raster_em} : std::nullopt);
        SFH_REQUIRE(atlas);
        GLuint texture{};
        for (auto cp : {U'文', U'永'}) {
            const auto glyph = atlas->resolve(cp);
            const auto expected = atlas->copy_page_coverage(0);
            SFH_REQUIRE(glyph && expected && atlas->pending_pixel_bytes(0));
            glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 7);
            const auto uploaded = atlas->upload_page(0);
            SFH_REQUIRE(uploaded && (!texture || uploaded == texture));
            texture = uploaded;
            GLint value{};
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &value);
            SFH_REQUIRE(value == 8);
            glGetIntegerv(GL_UNPACK_ROW_LENGTH, &value);
            SFH_REQUIRE(value == 7);
            SFH_REQUIRE(!atlas->pending_uploads(0) && !atlas->pending_pixel_bytes(0));
            SFH_REQUIRE(atlas->copy_page_coverage(0) == expected);
            Atlas::bind_texture_2d(texture);
            Pixels actual(expected->size());
            glGetTexImage(GL_TEXTURE_2D, 0, em > 0 ? GL_RED : GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
            SFH_REQUIRE(glGetError() == GL_NO_ERROR);
            const auto uv = atlas->header().uv_scale;
            SFH_REQUIRE(tile(actual, glyph->glyph, uv, border) == tile(*expected, glyph->glyph, uv, border));
        }
        atlas->release_textures();
    }
    SFH_REQUIRE(wglMakeCurrent(nullptr, nullptr) && wglDeleteContext(modern_context));
    SFH_REQUIRE(ReleaseDC(window, dc) && DestroyWindow(window));
}
