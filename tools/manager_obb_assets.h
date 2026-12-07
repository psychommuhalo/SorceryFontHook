#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

struct IWICImagingFactory;

namespace sfh::launcher {

// Decoded 32-bit BGRA image (straight alpha unless premultiplied == true).
struct DecodedImage {
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t display_width{};
    std::uint32_t display_height{};
    bool premultiplied{};
    std::vector<std::uint8_t> pixels;  // 4 bytes per pixel (B, G, R, A)

    [[nodiscard]] bool valid() const noexcept {
        return width > 0 && height > 0 && pixels.size() == static_cast<size_t>(width) * height * 4;
    }
};

struct MonsterRef {
    std::wstring obb_path;
    std::string ktx_entry;
    std::uint32_t ktx_offset{};
    std::uint32_t ktx_packed_size{};
    std::uint32_t ktx_original_size{};
    std::uint32_t display_width{};
    std::uint32_t display_height{};
};

struct ObbAssetBundle {
    DecodedImage flag_left;       // common.obb/choice-flag-left.ktx (PBGRA)
    DecodedImage flag_right;      // common.obb/choice-flag-right.ktx (PBGRA)
    DecodedImage linen_scrap;     // common.obb/canvas1.ktx (PBGRA)
    float linen_scrap_pad_x_ratio{};  // Padding on one side / original texture width
    float linen_scrap_pad_y_ratio{};  // Padding on one side / original texture height
    DecodedImage canvas_highlight;
    DecodedImage stitches;
    DecodedImage toggle_track;
    DecodedImage gem_blue;
    DecodedImage gem_red;
    DecodedImage gem_off;
    DecodedImage brass_ring;
    DecodedImage gold_medallion;
    DecodedImage red_seal;
    DecodedImage red_seal_hi;
    DecodedImage separator;       // common.obb/settings-menu-item-separator.png (PBGRA)
    std::array<DecodedImage, 6> spellbook_pages;  // common.obb pages 04L, 05R, 06L, 07R, 11L, 13R (PBGRA)
    DecodedImage feathered_map;   // s1.obb/S1_map.crn inked + Gaussian-blurred radial feather (PBGRA)
    std::vector<MonsterRef> monsters;  // All numeric illustrations in s1.obb & s2.obb
};

// Decode PNG/JPEG bytes via Windows WIC into premultiplied or straight BGRA32.
bool DecodeWicImage(std::span<const std::uint8_t> encoded, bool premultiply, DecodedImage& out,
                    IWICImagingFactory* factory = nullptr);

// Load an RCDATA resource from the current module into raw bytes.
bool LoadModuleRcData(unsigned int resource_id, std::span<const std::uint8_t>& out);

// Decode a Crunch (.ktx/.crn) blob at a requested mip level (0 = full, 1 = half, etc.) to straight BGRA32.
bool DecodeCrunchToBgra(std::span<const std::uint8_t> crn_bytes, std::uint32_t preferred_level,
                        DecodedImage& out);

// Convert straight BGRA32 in place to premultiplied BGRA32 (for Direct2D).
void PremultiplyBgraInPlace(DecodedImage& img);

// Add transparent padding and composite the image over its blurred alpha shadow in PBGRA.
// Display dimensions still describe the unpadded artwork.
void BakeSoftAlphaShadow(DecodedImage& img, int pad_px, int blur_radius,
                         int offset_x, int offset_y, float peak_alpha);

// Load runtime UI textures + monster catalog from the game's local OBB archives.
// Missing OBBs simply leave the corresponding images empty so the UI degrades gracefully.
void LoadObbAssetBundle(const std::wstring& game_root, ObbAssetBundle& bundle);

// Decode a single monster illustration (straight BGRA32 + true .img display dimensions).
bool LoadMonsterImage(const MonsterRef& ref, const std::wstring& game_root, DecodedImage& out);

// Render a 683x1024 premultiplied BGRA page with the book leaf + Linear-Burn un-squashed monster.
bool ComposeLinearBurnMonsterPage(const DecodedImage& leaf_right_straight, const DecodedImage& monster,
                                  bool is_left_page, DecodedImage& out_premultiplied);

// Fit upright spellbook artwork to the parchment and preserve the leaf alpha mask.
bool ComposeSpellbookLeafPage(const DecodedImage& leaf_right_straight, const DecodedImage& spell_page,
                              bool is_left_page, DecodedImage& out_premultiplied);

}  // namespace sfh::launcher
