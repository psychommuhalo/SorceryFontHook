#include "sfh/font_format.h"

#include <cstring>
#include <cmath>
#include <limits>
#include <utility>

namespace sfh {
namespace {

bool checked_mul(size_t left, size_t right, size_t& result) noexcept {
    if (left != 0 && right > std::numeric_limits<size_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

bool checked_add(size_t left, size_t right, size_t& result) noexcept {
    if (right > std::numeric_limits<size_t>::max() - left) {
        return false;
    }
    result = left + right;
    return true;
}

uint64_t pair_key(uint32_t left, uint32_t right) noexcept {
    return (uint64_t(left) << 32) | right;
}

ParseResult failure(ParseError error) noexcept {
    return {nullptr, error};
}

}

std::optional<uint32_t> MasterFont::index_for(uint32_t codepoint) const noexcept {
    const auto found = glyph_index_.find(codepoint);
    if (found == glyph_index_.end()) {
        return std::nullopt;
    }
    return found->second;
}

const Glyph* MasterFont::glyph_for(uint32_t codepoint) const noexcept {
    auto index = index_for(codepoint);
    if (!index) {
        index = missing_index_;
    }
    return index ? &glyphs_[*index] : nullptr;
}

const Ligature* MasterFont::ligature_for(uint32_t left, uint32_t right) const noexcept {
    const auto found = ligature_index_.find(pair_key(left, right));
    return found == ligature_index_.end() ? nullptr : &ligatures_[found->second];
}

const Kerning* MasterFont::kerning_for(uint32_t left, uint32_t right) const noexcept {
    const auto found = kerning_index_.find(pair_key(left, right));
    return found == kerning_index_.end() ? nullptr : &kernings_[found->second];
}

ParseResult parse_font(std::span<const std::byte> bytes, AtlasSize atlas) noexcept {
    try {
        if (bytes.size() < sizeof(DiskHeader)) return failure(ParseError::truncated_header);
        DiskHeader header{};
        std::memcpy(&header, bytes.data(), sizeof(header));
        const bool distance_field = std::memcmp(header.magic, "sfhsdf01", 8) == 0;
        if (!distance_field && std::memcmp(header.magic, "fontex02", 8) != 0)
            return failure(ParseError::bad_magic);
        if (distance_field && (header.atlas_size != 4096 ||
                !std::isfinite(header.uv_scale) || header.uv_scale <= 0.0f || header.uv_scale > 1.0f))
            return failure(ParseError::invalid_header);

        size_t glyph_bytes{}, ligature_bytes{}, kerning_bytes{}, expected{};
        if (!checked_mul(header.glyph_count, sizeof(DiskGlyph), glyph_bytes) ||
            !checked_mul(header.ligature_count, sizeof(DiskLigature), ligature_bytes) ||
            !checked_mul(header.kerning_count, sizeof(DiskKerning), kerning_bytes) ||
            !checked_add(sizeof(DiskHeader), glyph_bytes, expected) ||
            !checked_add(expected, ligature_bytes, expected) ||
            !checked_add(expected, kerning_bytes, expected) || expected != bytes.size()) {
            return failure(ParseError::bad_file_size);
        }

        if (header.units_per_em == 0) {
            return failure(ParseError::invalid_header);
        }
        if (atlas.width == 0 || atlas.height == 0 || atlas.width != atlas.height ||
            header.atlas_size != atlas.width) {
            return failure(ParseError::atlas_mismatch);
        }

        auto font = std::unique_ptr<MasterFont>(new MasterFont{});
        std::memcpy(&font->header_, &header, sizeof(header));
        font->distance_field_ = distance_field;
        if (distance_field) std::memcpy(font->header_.magic, "fontex02", 8);
        font->glyphs_.reserve(header.glyph_count);
        font->ligatures_.reserve(header.ligature_count);
        font->kernings_.reserve(header.kerning_count);
        font->glyph_index_.reserve(header.glyph_count);
        font->ligature_index_.reserve(header.ligature_count);
        font->kerning_index_.reserve(header.kerning_count);

        size_t offset = sizeof(DiskHeader);
        for (uint32_t index = 0; index < header.glyph_count; ++index) {
            DiskGlyph disk_glyph{};
            std::memcpy(&disk_glyph, bytes.data() + offset, sizeof(disk_glyph));
            offset += sizeof(disk_glyph);

            Glyph glyph{};
            std::memcpy(&glyph, &disk_glyph, sizeof(glyph));
            const int64_t width64 = int64_t(glyph.box_right) - glyph.offset_x;
            const int64_t height64 = int64_t(glyph.box_bottom) - glyph.offset_y;
            if (width64 < 0 || height64 < 0) return failure(ParseError::negative_rectangle);
            const uint64_t width = distance_field
                ? static_cast<uint64_t>(std::ceil(width64 * double(header.uv_scale)))
                : (uint64_t(width64) + 63u) / 64u;
            const uint64_t height = distance_field
                ? static_cast<uint64_t>(std::ceil(height64 * double(header.uv_scale)))
                : (uint64_t(height64) + 63u) / 64u;
            // sfhsdf01: native bitmap in [0,1), SDF R/G/B in [1,2)/[2,3)/[3,4).
            // Only this explicitly tagged format can carry encoded coordinates.
            const uint64_t texture_x = distance_field
                ? glyph.texture_x % atlas.width : glyph.texture_x;
            if ((distance_field && glyph.texture_x / atlas.width > 3) ||
                texture_x + width > atlas.width ||
                uint64_t(glyph.texture_y) + height > atlas.height) {
                return failure(ParseError::rectangle_outside_atlas);
            }
            if (!font->glyph_index_.emplace(glyph.codepoint, index).second) {
                return failure(ParseError::duplicate_glyph);
            }
            font->glyphs_.push_back(glyph);
        }

        for (uint32_t index = 0; index < header.ligature_count; ++index) {
            DiskLigature disk_ligature{};
            std::memcpy(&disk_ligature, bytes.data() + offset, sizeof(disk_ligature));
            offset += sizeof(disk_ligature);
            Ligature ligature{};
            std::memcpy(&ligature, &disk_ligature, sizeof(ligature));
            font->ligatures_.push_back(ligature);
            font->ligature_index_[pair_key(ligature.left, ligature.right)] = index;
        }

        for (uint32_t index = 0; index < header.kerning_count; ++index) {
            DiskKerning disk_kerning{};
            std::memcpy(&disk_kerning, bytes.data() + offset, sizeof(disk_kerning));
            offset += sizeof(disk_kerning);
            Kerning kerning{};
            std::memcpy(&kerning, &disk_kerning, sizeof(kerning));
            font->kernings_.push_back(kerning);
            font->kerning_index_[pair_key(kerning.left, kerning.right)] = index;
        }

        if (const auto replacement = font->index_for(0xFFFDu)) {
            font->missing_index_ = replacement;
        } else if (const auto question = font->index_for(0x3Fu)) {
            font->missing_index_ = question;
        } else if (!font->glyphs_.empty()) {
            font->missing_index_ = 0;
        }

        return {std::unique_ptr<const MasterFont>(std::move(font)), ParseError::none};
    } catch (...) {
        return failure(ParseError::allocation_failure);
    }
}

}
