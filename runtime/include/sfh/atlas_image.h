#pragma once

#include "sfh/font_format.h"
#include "sfh/vector_font_binding.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sfh {

struct PngAtlasHeader {
    AtlasSize size;
    std::uint8_t bit_depth;
    std::uint8_t color_type;
};

struct OriginalWesternFont {
    std::shared_ptr<const MasterFont> master;
    // Top-to-bottom, one byte of coverage per atlas pixel.
    std::vector<std::uint8_t> coverage;
};

std::optional<OriginalWesternFont> load_original_western_font(const std::filesystem::path& game_root,
                                                              std::size_t profile) noexcept;
using OriginalWesternFonts = std::array<OriginalWesternFont, vector_font_profiles.size()>;
std::optional<OriginalWesternFonts> load_original_western_fonts(const std::filesystem::path& game_root) noexcept;
std::optional<PngAtlasHeader> decode_png_atlas_header(std::span<const std::byte> bytes) noexcept;

}
