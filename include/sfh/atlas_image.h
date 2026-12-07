#pragma once

#include "sfh/font_format.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace sfh {

struct PngAtlasHeader {
    AtlasSize size;
    std::uint8_t bit_depth;
    std::uint8_t color_type;
};

struct AtlasHeader {
    AtlasSize size;
    bool distance_field;
};

// Read dimensions and format from the first 68 bytes (or the entire shorter file).
std::optional<AtlasHeader> decode_atlas_header(std::span<const std::byte> header,
                                               std::uint64_t file_size) noexcept;
std::optional<PngAtlasHeader> decode_png_atlas_header(std::span<const std::byte> bytes) noexcept;
std::optional<AtlasSize> decode_rgb8_png_atlas_header(std::span<const std::byte> bytes) noexcept;
std::optional<std::vector<std::byte>> decode_rgb8_png_to_ktx(std::span<const std::byte> bytes) noexcept;

std::optional<AtlasSize> decode_rgb8_ktx_atlas_header(std::span<const std::byte> bytes) noexcept;
ParseResult parse_font_with_atlas(std::span<const std::byte> font,
                                 std::span<const std::byte> atlas) noexcept;
ParseResult parse_font_with_atlas_size(std::span<const std::byte> font,
                                      AtlasHeader atlas) noexcept;

}
