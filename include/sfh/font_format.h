#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace sfh {

#pragma pack(push, 1)
struct DiskHeader {
    char magic[8];
    uint16_t glyph_count, ligature_count, kerning_count;
    int16_t line_height, baseline;
    uint16_t padding, units_per_em, atlas_size;
    float uv_scale;
    int16_t missing[2];
};
struct DiskGlyph {
    uint32_t codepoint;
    int16_t x_advance, offset_x, offset_y, box_right, box_bottom;
    uint16_t texture_x, texture_y, tail;
};
struct DiskLigature { uint32_t left, right; uint16_t result, tail; };
struct DiskKerning { uint32_t left, right; int16_t amount; uint16_t tail; };
#pragma pack(pop)
static_assert(sizeof(DiskHeader) == 32);
static_assert(sizeof(DiskGlyph) == 20);
static_assert(sizeof(DiskLigature) == 12);
static_assert(sizeof(DiskKerning) == 12);

struct alignas(4) Header {
    char magic[8];
    uint16_t glyph_count, ligature_count, kerning_count;
    int16_t line_height, baseline;
    uint16_t padding, units_per_em, atlas_size;
    float uv_scale;
    int16_t missing[2];
};
struct alignas(4) Glyph {
    uint32_t codepoint;
    int16_t x_advance, offset_x, offset_y, box_right, box_bottom;
    uint16_t texture_x, texture_y, tail;
};
struct alignas(4) Ligature { uint32_t left, right; uint16_t result, tail; };
struct alignas(4) Kerning { uint32_t left, right; int16_t amount; uint16_t tail; };
static_assert(sizeof(Header) == 32 && alignof(Header) == 4);
static_assert(sizeof(Glyph) == 20 && alignof(Glyph) == 4);
static_assert(sizeof(Ligature) == 12 && alignof(Ligature) == 4);
static_assert(sizeof(Kerning) == 12 && alignof(Kerning) == 4);

struct AtlasSize {
    uint32_t width;
    uint32_t height;
};

enum class ParseError {
    none,
    truncated_header,
    bad_magic,
    bad_file_size,
    duplicate_glyph,
    negative_rectangle,
    rectangle_outside_atlas,
    allocation_failure,
    invalid_header,
    atlas_mismatch,
};

struct ParseResult;

class MasterFont {
public:
    const Header& header() const noexcept { return header_; }
    bool distance_field() const noexcept { return distance_field_; }
    std::span<const Glyph> glyphs() const noexcept { return glyphs_; }
    std::span<const Ligature> ligatures() const noexcept { return ligatures_; }
    std::span<const Kerning> kernings() const noexcept { return kernings_; }
    uint32_t max_kerning_codepoint() const noexcept { return max_kerning_codepoint_; }

    std::optional<uint32_t> index_for(uint32_t codepoint) const noexcept;
    const Glyph* glyph_for(uint32_t codepoint) const noexcept;
    const Glyph* missing_glyph() const noexcept;
    const Ligature* ligature_for(uint32_t left, uint32_t right) const noexcept;
    const Kerning* kerning_for(uint32_t left, uint32_t right) const noexcept;

private:
    friend ParseResult parse_font(std::span<const std::byte>, AtlasSize) noexcept;

    MasterFont() = default;

    Header header_{};
    bool distance_field_{};
    std::vector<Glyph> glyphs_;
    std::vector<Ligature> ligatures_;
    std::vector<Kerning> kernings_;
    std::array<uint16_t, 65536> bmp_index_;
    std::unordered_map<uint32_t, uint16_t> supplementary_index_;
    std::vector<std::pair<uint64_t, uint16_t>> kerning_index_;
    uint32_t max_kerning_codepoint_{};
    std::optional<uint32_t> missing_index_;
};

struct ParseResult {
    std::unique_ptr<const MasterFont> font;
    ParseError error{ParseError::none};

    bool ok() const noexcept { return font != nullptr; }
};

ParseResult parse_font(std::span<const std::byte> bytes, AtlasSize atlas) noexcept;

}
