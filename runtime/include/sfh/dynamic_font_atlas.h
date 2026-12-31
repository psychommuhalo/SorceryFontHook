#pragma once

#include "sfh/font_format.h"
#include "sfh/typography_engine.h"

#include <filesystem>
#include <string>

namespace sfh {

class Logger;
struct ProxyState;

class KerningScope {
public:
    // Includes native pair kerning, indexed by the left position.
    // The plan and adjustment span must outlive this scope.
    KerningScope(const RunPlan& plan, std::span<const int16_t> kern_after, const ProxyState* state) noexcept;
    ~KerningScope() noexcept;
    KerningScope(const KerningScope&) = delete;
    KerningScope& operator=(const KerningScope&) = delete;

    static const int16_t* lookup(const RunPlan& plan, size_t left) noexcept;
    static const ProxyState* pinned_state(const RunPlan& plan) noexcept;

private:
    static thread_local KerningScope* active_;
    const RunPlan* plan_;
    std::span<const int16_t> kern_after_;
    const ProxyState* state_;
    KerningScope* previous_;
};

struct DynamicFontFace {
    std::filesystem::path file;
    std::wstring family;
    uint32_t face_index{};
};

struct DynamicFontCalibration {
    // Expressed in original Western atlas texels. The native UV scale maps
    // these measurements to game layout units.
    float pixel_size{};
    float baseline_shift_px{};
};

enum class FontSubpixel { off, rgb, bgr };

struct DynamicFontAtlasOptions {
    DynamicFontFace primary;
    DynamicFontFace official_fallback;
    std::vector<DynamicFontFace> additional_fallbacks;
    std::optional<DynamicFontCalibration> calibration;
    uint16_t max_pages{64};
    bool bold{};
    bool italic{};
    float scale{1.0f};
    float baseline_shift_px{};
    FontSubpixel subpixel{};
};

struct DynamicWesternFont {
    const MasterFont& font;
    // Red-channel coverage, one byte per pixel, in the original atlas row order.
    std::span<const uint8_t> coverage;
};

struct DynamicAtlasGlyph {
    uint16_t page{};
    Glyph glyph{};
    GlyphMetricsCache metrics{};
};

struct DynamicSystemFont {
    std::wstring family;
    bool has_cjk{};
};

std::vector<DynamicSystemFont> enumerate_dynamic_system_fonts() noexcept;

class DynamicFontAtlas {
public:
    static constexpr uint16_t page_size = 2048;
    static constexpr uint16_t blank_texture_x = 2 * page_size;
    static constexpr float max_pixel_em = 128.0f;
    static constexpr int raster_em = 64;
    static constexpr float distance_range = 8.0f;
    struct ViewportInfo {
        int width{};
        int height{};
        bool main_framebuffer{};
    };
    static std::unique_ptr<DynamicFontAtlas> create(const DynamicFontAtlasOptions& options,
        DynamicWesternFont western, std::optional<float> pixel_uv = {}, Logger* logger = nullptr) noexcept;
    // Shares the original Western template. Pass physical pixels per layout unit.
    std::unique_ptr<DynamicFontAtlas> create_pixel_atlas(const MasterFont& western,
                                                        float physical_uv_scale) const noexcept;
    std::unique_ptr<DynamicFontAtlas> create_variant_atlas(const MasterFont& western,
        std::optional<float> pixel_uv, Logger* logger = nullptr) const noexcept;
    ~DynamicFontAtlas();

    const Header& header() const noexcept;
    bool uses_pixel_coverage() const noexcept;
    FontSubpixel subpixel() const noexcept;
    std::optional<DynamicAtlasGlyph> resolve(uint32_t codepoint) noexcept;
    // Resolves every position on one page, or leaves glyphs untouched on failure.
    std::optional<uint16_t> resolve_run(std::span<const uint32_t> codepoints,
                                       std::span<DynamicAtlasGlyph> glyphs) noexcept;
    size_t page_count() const noexcept;
    uint16_t page_limit() const noexcept;
    size_t pending_uploads(uint16_t page) const noexcept;
    // Page-local staged pixels, excluding the single shared Western template.
    size_t pending_pixel_bytes(uint16_t page) const noexcept;
    size_t western_template_bytes() const noexcept;
    // Grayscale pages use one byte. LCD pages store ordered coverage in RGB and gray in A.
    std::optional<std::vector<uint8_t>> copy_page_coverage(uint16_t page) const noexcept;

    static void* current_context() noexcept;
    static bool has_current_context() noexcept;
    static ViewportInfo viewport_info() noexcept;
    static int viewport_height() noexcept;
    static float display_scale() noexcept;
    static uint32_t bound_texture_2d() noexcept;
    static void bind_texture_2d(uint32_t texture) noexcept;
    // A nonzero texture is owned by the caller. On failure, retry with the same
    // texture and owning context. Successfully submitted blocks are released.
    uint32_t upload_page(uint16_t page, uint32_t existing_texture = 0) noexcept;
    // Call while the owning GL context is current, before it is torn down.
    void release_textures() noexcept;

private:
    struct State;
    static std::unique_ptr<DynamicFontAtlas> create_atlas(const DynamicFontAtlasOptions& options,
        DynamicWesternFont western, std::optional<float> pixel_uv, Logger* logger) noexcept;
    explicit DynamicFontAtlas(std::unique_ptr<State> state) noexcept;
    std::unique_ptr<State> state_;
};

}
