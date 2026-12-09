#include "sfh/dynamic_font_atlas.h"
#include "sfh/sdf_edt.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <GL/gl.h>
#include "native_test_paths.h"

namespace {

using Pixels = std::vector<std::uint8_t>;
using Backend = sfh::SdfEdtBackend;
constexpr auto page_size = sfh::DynamicFontAtlas::page_size;
constexpr float pixel_range = 6.0f;
static_assert(sfh::DynamicFontAtlas::raster_em == 48 && sfh::DynamicFontAtlas::distance_range == pixel_range);
constexpr std::array<std::uint32_t, 8> complex{0x8d62, 0x66e6, 0x9b13, 0x9e9f, 0x9e70, 0x99a8, 0x56ca, 0x61ff};

Pixels exhaustive_sdf(const Pixels& coverage, int width, int height, float range) {
    std::vector<double> signed_distances(coverage.size());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            double to_ink = std::numeric_limits<double>::infinity();
            double to_paper = to_ink;
            for (int sy = 0; sy < height; ++sy) {
                for (int sx = 0; sx < width; ++sx) {
                    const int dx = sx - x;
                    const int dy = sy - y;
                    const double d = dx * dx + dy * dy;
                    const auto value = coverage[static_cast<size_t>(sy) * width + sx];
                    const double alpha = value / 255.0;
                    const double ink_edge = std::max(0.0, 0.5 - alpha);
                    const double paper_edge = std::max(0.0, alpha - 0.5);
                    if (value) to_ink = std::min(to_ink, d + ink_edge * ink_edge);
                    if (value < 255) to_paper = std::min(to_paper, d + paper_edge * paper_edge);
                }
            }
            signed_distances[static_cast<size_t>(y) * width + x] = std::sqrt(to_paper) - std::sqrt(to_ink);
        }
    }
    Pixels output;
    for (int y = 0; y < height; y += 2) {
        for (int x = 0; x < width; x += 2) {
            const auto i = static_cast<size_t>(y) * width + x;
            const auto d = (signed_distances[i] + signed_distances[i + width]) +
                (signed_distances[i + 1] + signed_distances[i + width + 1]);
            output.push_back(static_cast<std::uint8_t>(std::clamp(128.0 + d * (31.875 / range), 0.0, 255.0)));
        }
    }
    return output;
}

const auto font_directory = std::filesystem::path(__FILEW__).parent_path().parent_path().parent_path()
    / L"config" / L"font-shared";
const auto cjk_font = font_directory / L"ChillDuanHeiSongPro_Regular.otf";

struct WesternFixture {
    static constexpr std::uint16_t side = 32;
    static constexpr sfh::DiskGlyph a{'A', 7, 1, -7, 5, -4, 5, 7, 0};
    sfh::ParseResult source;
    Pixels coverage;

    WesternFixture() : coverage(side * side, 0) {
        sfh::DiskHeader header{};
        std::memcpy(header.magic, "fontex02", 8);
        header.glyph_count = 1;
        header.line_height = 16;
        header.baseline = 12;
        header.padding = 2;
        header.units_per_em = 16;
        header.atlas_size = side;
        header.uv_scale = 1.0f;
        std::array<std::byte, sizeof(header) + sizeof(a)> bytes{};
        std::memcpy(bytes.data(), &header, sizeof(header));
        std::memcpy(bytes.data() + sizeof(header), &a, sizeof(a));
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

sfh::DynamicFontAtlasOptions atlas_options() {
    sfh::DynamicFontAtlasOptions options;
    options.primary.file = cjk_font;
    options.calibration = sfh::DynamicFontCalibration{48.0f, 0.0f};
    return options;
}

template <class T>
std::vector<T> read_bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::ate | std::ios::binary);
    SFH_REQUIRE(input);
    const auto size = static_cast<std::streamoff>(input.tellg());
    SFH_REQUIRE(size > 0 && size <= 16 * 1024 * 1024);
    std::vector<T> bytes(static_cast<size_t>(size));
    input.seekg(0, std::ios::beg);
    SFH_REQUIRE(input.read(reinterpret_cast<char*>(bytes.data()), size));
    return bytes;
}

template <class Function>
Function graphics_function(HMODULE module, const char* name) {
    const auto function = GetProcAddress(module, name);
    SFH_REQUIRE(function);
    return std::bit_cast<Function>(function);
}

}

SFH_TEST(dynamic_font_atlas_edt_matches_exhaustive_signed_distances) {
    std::uint32_t state = 117;
    for (const auto size : {std::array{2, 2}, std::array{14, 10}, std::array{18, 32}, std::array{22, 34}}) {
        const auto [width, height] = size;
        Pixels coverage(static_cast<size_t>(width) * height);
        for (int shape = 0; shape < 4; ++shape) {
            for (auto& p : coverage) {
                state = 1664525u * state + 1013904223u;
                const auto alpha = static_cast<std::uint8_t>(state >> 24);
                if (shape == 0) p = 0;
                if (shape == 1) p = 255;
                if (shape == 2) p = alpha > 235 ? 255 : 0;
                if (shape == 3) p = alpha < 140 ? 0 : alpha;
            }
            const auto expected = exhaustive_sdf(coverage, width, height, pixel_range);
            const auto scalar = sfh::make_sdf_edt(coverage, width, height, pixel_range, Backend::scalar);
            SFH_REQUIRE(scalar.size() == expected.size());
            for (size_t i = 0; i < expected.size(); ++i) {
                SFH_REQUIRE(std::abs(int(scalar[i]) - int(expected[i])) <= 1);
            }
            for (const auto backend : {Backend::sse2, Backend::avx2, Backend::automatic}) {
                SFH_REQUIRE(sfh::make_sdf_edt(coverage, width, height, pixel_range, backend) == scalar);
            }
        }
    }
}

SFH_TEST(dynamic_font_atlas_edt_keeps_antialiased_subpixel_edges) {
    constexpr int width = 12;
    constexpr int height = 18;
    Pixels coverage(width * height, 0);
    const auto stroke = [&](std::uint8_t alpha) {
        for (int y = 1; y < height - 1; ++y) coverage[static_cast<size_t>(y) * width + 6] = alpha;
        return sfh::make_sdf_edt(coverage, width, height);
    };
    const auto faint = stroke(30);
    const auto dark = stroke(220);
    SFH_REQUIRE(faint[4 * 6 + 3] < dark[4 * 6 + 3]);
    SFH_REQUIRE(dark[4 * 6 + 5] < dark[4 * 6 + 3]);
    SFH_REQUIRE(sfh::make_sdf_edt(coverage, 11, height).empty());
    SFH_REQUIRE(sfh::make_sdf_edt(coverage, width, height, 0.0f).empty());
}

SFH_TEST(dynamic_font_atlas_edt_preserves_saturation_and_reuses_scratch_across_sizes) {
    for (const auto size : {std::array{32, 514}, std::array{76, 54}, std::array{4, 8}, std::array{32, 516}}) {
        const auto [width, height] = size;
        Pixels coverage(static_cast<size_t>(width) * height, 0);
        for (int y = 3; y < 20 && y < height; ++y) {
            for (int x = 2; x < 20 && x < width; ++x) {
                coverage[static_cast<size_t>(y) * width + x] = x == 2 ? 91 : 255;
            }
        }
        for (const float range : {3.0f, pixel_range, 8.0f}) {
            const auto expected = sfh::make_sdf_edt(coverage, width, height, range, Backend::scalar);
            SFH_REQUIRE(sfh::make_sdf_edt(coverage, width, height, range) == expected);
            SFH_REQUIRE(sfh::make_sdf_edt(coverage, width, height, range, Backend::sse2) == expected);
        }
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
    SFH_REQUIRE(template_bytes > 0 && template_bytes < size_t(page_size) * page_size);
    SFH_REQUIRE(atlas->pending_pixel_bytes(0) == 0);
    const auto western = atlas->resolve('A');
    SFH_REQUIRE(western && western->page == 0);
    const auto original = WesternFixture::a;
    SFH_REQUIRE(western->glyph.x_advance == original.x_advance);
    SFH_REQUIRE(western->glyph.offset_x == original.offset_x && western->glyph.offset_y == original.offset_y);
    SFH_REQUIRE(western->glyph.box_right == original.box_right && western->glyph.box_bottom == original.box_bottom);
    const auto page = atlas->copy_page_coverage(western->page);
    SFH_REQUIRE(page && page->size() == static_cast<size_t>(page_size) * page_size);
    SFH_REQUIRE(atlas->pending_uploads(0) == 1);
    for (size_t y = 0; y < 3; ++y) {
        for (size_t x = 0; x < 4; ++x) {
            const auto before = (y + original.texture_y) * WesternFixture::side + x + original.texture_x;
            const auto after = (y + western->glyph.texture_y) * page_size + x + western->glyph.texture_x;
            SFH_REQUIRE((*page)[after] == fixture.coverage[before]);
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
    SFH_REQUIRE(pending_bytes > dragon_bytes && pending_bytes < size_t(page_size) * page_size);
    const auto snapshot = atlas->copy_page_coverage(0);
    SFH_REQUIRE(snapshot && *snapshot != *page);
    SFH_REQUIRE(atlas->pending_uploads(0) == 3);
    SFH_REQUIRE(atlas->upload_page(0) == 0);
    SFH_REQUIRE(atlas->pending_uploads(0) == 3);
    SFH_REQUIRE(atlas->pending_pixel_bytes(0) == pending_bytes);
    SFH_REQUIRE(atlas->western_template_bytes() == template_bytes);
}

SFH_TEST(dynamic_font_atlas_upload_releases_glyph_blocks_and_preserves_snapshot) {
    const auto game = sfh::test::game_directory();
    if (!std::filesystem::exists(game / L"libEGL.dll") ||
        !std::filesystem::exists(game / L"libGLESv2.dll")) return;
    const auto egl = LoadLibraryExW((game / L"libEGL.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    const auto gl = LoadLibraryExW((game / L"libGLESv2.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    SFH_REQUIRE(egl && gl);
    const auto get_display = graphics_function<void*(WINAPI*)(void*)>(egl, "eglGetDisplay");
    const auto initialize = graphics_function<unsigned(WINAPI*)(void*, int*, int*)>(egl, "eglInitialize");
    const auto choose_config = graphics_function<unsigned(WINAPI*)(void*, const int*, void**, int, int*)>(egl, "eglChooseConfig");
    const auto create_surface = graphics_function<void*(WINAPI*)(void*, void*, const int*)>(egl, "eglCreatePbufferSurface");
    const auto create_context = graphics_function<void*(WINAPI*)(void*, void*, void*, const int*)>(egl, "eglCreateContext");
    const auto make_current = graphics_function<unsigned(WINAPI*)(void*, void*, void*, void*)>(egl, "eglMakeCurrent");
    const auto destroy_context = graphics_function<unsigned(WINAPI*)(void*, void*)>(egl, "eglDestroyContext");
    const auto destroy_surface = graphics_function<unsigned(WINAPI*)(void*, void*)>(egl, "eglDestroySurface");
    const auto terminate = graphics_function<unsigned(WINAPI*)(void*)>(egl, "eglTerminate");
    const auto display = get_display(nullptr);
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

    const WesternFixture fixture;
    const auto atlas = sfh::DynamicFontAtlas::create(atlas_options(), fixture.western());
    SFH_REQUIRE(atlas && atlas->pending_uploads(0) == 1);
    std::uint32_t texture{};
    for (const auto cp : {0x9f98u, 0x6587u}) {
        const auto glyph = atlas->resolve(cp);
        const auto before = atlas->copy_page_coverage(0);
        SFH_REQUIRE(glyph && glyph->page == 0 && before);
        SFH_REQUIRE(atlas->pending_uploads(0) == (texture ? 1u : 2u));
        SFH_REQUIRE(atlas->pending_pixel_bytes(0) > 0);
        const auto uploaded = atlas->upload_page(0);
        SFH_REQUIRE(uploaded && (!texture || uploaded == texture));
        texture = uploaded;
        SFH_REQUIRE(atlas->pending_uploads(0) == 0 && atlas->pending_pixel_bytes(0) == 0);
        SFH_REQUIRE(atlas->copy_page_coverage(0) == before);
    }

    atlas->release_textures();
    SFH_REQUIRE(atlas->pending_uploads(0) == 3 && atlas->pending_pixel_bytes(0) == 0);
    const auto released = atlas->copy_page_coverage(0);
    SFH_REQUIRE(released && atlas->upload_page(0));
    SFH_REQUIRE(atlas->pending_uploads(0) == 0 && atlas->pending_pixel_bytes(0) == 0);
    SFH_REQUIRE(atlas->copy_page_coverage(0) == released);
    atlas->release_textures();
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

    const auto window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                        0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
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
    SFH_REQUIRE(sfh::DynamicFontAtlas::has_current_context());
    SFH_REQUIRE(sfh::DynamicFontAtlas::current_context() == context);

    GLuint prior_binding{};
    gen_textures(1, &prior_binding);
    SFH_REQUIRE(prior_binding);
    bind_texture(GL_TEXTURE_2D, prior_binding);
    pixel_store(GL_PACK_ALIGNMENT, 1);

    const WesternFixture fixture;
    const auto atlas = sfh::DynamicFontAtlas::create(atlas_options(), fixture.western());
    SFH_REQUIRE(atlas && atlas->header().uv_scale == 1.0f);
    const auto western = atlas->resolve('A');
    SFH_REQUIRE(western && western->page == 0);
    std::vector<sfh::Glyph> glyphs{western->glyph};
    Pixels readback(size_t(page_size) * page_size);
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
        get_tex_image(GL_TEXTURE_2D, 0, GL_RED, GL_UNSIGNED_BYTE, readback.data());
        bind_texture(GL_TEXTURE_2D, prior_binding);
        SFH_REQUIRE(get_error() == GL_NO_ERROR);
        for (const auto& glyph : glyphs) {
            const auto x = glyph.texture_x % page_size;
            const auto y = glyph.texture_y % page_size;
            const auto width = glyph.box_right - glyph.offset_x;
            const auto height = glyph.box_bottom - glyph.offset_y;
            SFH_REQUIRE(width > 0 && height > 0 && x + width <= page_size && y + height <= page_size);
            bool has_coverage{};
            for (int row = 0; row < height; ++row) {
                for (int column = 0; column < width; ++column) {
                    const auto pixel = size_t(y + row) * page_size + x + column;
                    has_coverage |= (*expected)[pixel] != 0;
                    SFH_REQUIRE(readback[pixel] == (*expected)[pixel]);
                }
            }
            SFH_REQUIRE(has_coverage);
        }
    }

    atlas->release_textures();
    delete_textures(1, &prior_binding);
    SFH_REQUIRE(make_current(nullptr, nullptr) && delete_context(context));
    SFH_REQUIRE(ReleaseDC(window, dc) && DestroyWindow(window));
}

SFH_TEST(dynamic_font_atlas_publishes_more_than_3600_unique_glyphs_across_pages) {
    const WesternFixture fixture;
    auto options = atlas_options();
    const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
    SFH_REQUIRE(atlas);
    std::vector<std::uint64_t> slots;
    std::vector<size_t> glyphs_per_page(atlas->page_limit());
    constexpr std::uint32_t first = 0x4e00;
    constexpr std::uint32_t count = 3650;
    for (auto cp = first; cp < first + count; ++cp) {
        const auto glyph = atlas->resolve(cp);
        SFH_REQUIRE(glyph && glyph->glyph.codepoint == cp);
        SFH_REQUIRE(glyph->glyph.texture_x / page_size == 4);
        SFH_REQUIRE(glyph->page < glyphs_per_page.size());
        ++glyphs_per_page[glyph->page];
        slots.push_back((std::uint64_t{glyph->page} << 32) |
                        (std::uint32_t{glyph->glyph.texture_y} << 16) | glyph->glyph.texture_x);
    }
    SFH_REQUIRE(atlas->page_count() > 1 && atlas->page_count() <= options.max_pages);
    std::sort(slots.begin(), slots.end());
    SFH_REQUIRE(std::adjacent_find(slots.begin(), slots.end()) == slots.end());
    for (std::uint16_t page = 0; page < atlas->page_count(); ++page) {
        SFH_REQUIRE(atlas->pending_uploads(page) == glyphs_per_page[page] + 1);
        SFH_REQUIRE(atlas->pending_pixel_bytes(page) > 0);
        SFH_REQUIRE(atlas->pending_pixel_bytes(page) + atlas->western_template_bytes() <=
                    size_t(page_size) * page_size);
    }
    std::printf("G3 atlas glyphs=%u pages=%zu\n", count, atlas->page_count());
}

SFH_TEST(dynamic_font_atlas_reports_cold_complex_glyph_latency) {
    const WesternFixture fixture;
    const auto options = atlas_options();
    std::vector<double> elapsed;
    std::vector<double> batches;
    std::array<std::uint32_t, 80> line{};
    std::copy(complex.begin(), complex.end(), line.begin());
    for (size_t i = complex.size(); i < line.size(); ++i) line[i] = 0x5b00 + static_cast<std::uint32_t>(i);
    for (int sample = 0; sample < 9; ++sample) {
        const auto atlas = sfh::DynamicFontAtlas::create(options, fixture.western());
        SFH_REQUIRE(atlas);
        SFH_REQUIRE(atlas->resolve(0x5bff));
        for (const auto cp : complex) {
            const auto start = std::chrono::steady_clock::now();
            const auto glyph = atlas->resolve(cp);
            const auto end = std::chrono::steady_clock::now();
            SFH_REQUIRE(glyph);
            elapsed.push_back(std::chrono::duration<double, std::milli>(end - start).count());
        }

        const auto cold = sfh::DynamicFontAtlas::create(options, fixture.western());
        SFH_REQUIRE(cold && cold->resolve(0x5bff));
        std::array<sfh::DynamicAtlasGlyph, line.size()> glyphs{};
        const auto start = std::chrono::steady_clock::now();
        const auto page = cold->resolve_run(line, glyphs);
        const auto end = std::chrono::steady_clock::now();
        SFH_REQUIRE(page);
        for (size_t i = 0; i < line.size(); ++i) {
            SFH_REQUIRE(glyphs[i].page == *page && glyphs[i].glyph.codepoint == line[i]);
        }
        batches.push_back(std::chrono::duration<double, std::milli>(end - start).count());
    }
    std::sort(elapsed.begin(), elapsed.end());
    std::sort(batches.begin(), batches.end());
    std::printf("G3 cold complex glyph n=%zu p50=%.4f ms p95=%.4f ms max=%.4f ms\n", elapsed.size(),
                elapsed[elapsed.size() / 2], elapsed[(elapsed.size() * 95 + 99) / 100 - 1], elapsed.back());
    std::printf("G3 cold 80 distinct glyph run n=%zu p50=%.4f ms max=%.4f ms\n", batches.size(),
                batches[batches.size() / 2], batches.back());
}

SFH_TEST(dynamic_font_atlas_exports_actual_baskerville_reference_candidate) {
    const auto length = GetEnvironmentVariableW(L"SFH_G3_REFERENCE_DIR", nullptr, 0);
    if (!length) return;
    std::wstring value(length, L'\0');
    const auto written = GetEnvironmentVariableW(L"SFH_G3_REFERENCE_DIR", value.data(), length);
    SFH_REQUIRE(written > 0 && written < length);
    value.resize(written);
    const std::filesystem::path directory(value);

    const auto original = read_bytes<std::byte>(directory / L"native.font");
    const auto coverage = read_bytes<std::uint8_t>(directory / L"native.raw");
    sfh::DiskHeader disk{};
    SFH_REQUIRE(original.size() >= sizeof(disk));
    std::memcpy(&disk, original.data(), sizeof(disk));
    const auto parsed = sfh::parse_font(original, {disk.atlas_size, disk.atlas_size});
    SFH_REQUIRE(parsed.ok());
    auto options = atlas_options();
    options.primary.file = font_directory / L"京華老宋体GB.ttf";
    // Use the released Baskerville source and its original calibrated metrics.
    options.calibration = sfh::DynamicFontCalibration{86.0f, -7.4660404f};
    const auto atlas = sfh::DynamicFontAtlas::create(options, {*parsed.font, coverage});
    SFH_REQUIRE(atlas);
    std::array<sfh::DynamicAtlasGlyph, complex.size()> glyphs{};
    const auto page = atlas->resolve_run(complex, glyphs);
    SFH_REQUIRE(page);
    const auto pixels = atlas->copy_page_coverage(*page);
    SFH_REQUIRE(pixels && pixels->size() == size_t(page_size) * page_size);
    const auto& header = atlas->header();
    static_assert(sizeof(disk) == sizeof(header));
    std::memcpy(&disk, &header, sizeof(disk));
    disk.glyph_count = static_cast<std::uint16_t>(glyphs.size());
    disk.ligature_count = 0;
    disk.kerning_count = 0;
    std::ofstream font(directory / L"dynamic.font", std::ios::binary);
    std::ofstream raw(directory / L"dynamic.raw", std::ios::binary);
    font.write(reinterpret_cast<const char*>(&disk), sizeof(disk));
    for (const auto& entry : glyphs) {
        SFH_REQUIRE(entry.page == *page && entry.glyph.texture_x / page_size == 4);
        static_assert(sizeof(sfh::DiskGlyph) == sizeof(entry.glyph));
        font.write(reinterpret_cast<const char*>(&entry.glyph), sizeof(entry.glyph));
    }
    raw.write(reinterpret_cast<const char*>(pixels->data()), pixels->size());
    SFH_REQUIRE(font && raw);
    std::printf("G3 reference exported %zu actual glyphs on page %u\n", glyphs.size(), *page);
}
