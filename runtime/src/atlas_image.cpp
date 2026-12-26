#include "sfh/atlas_image.h"
#include "sfh/native_archive_io.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <fstream>
#include <string_view>
#include <utility>

namespace {
constexpr std::array png_signature{
    std::byte{0x89}, std::byte{0x50}, std::byte{0x4e}, std::byte{0x47},
    std::byte{0x0d}, std::byte{0x0a}, std::byte{0x1a}, std::byte{0x0a},
};
constexpr std::size_t ihdr_chunk_size = 4 + 4 + 13 + 4;
constexpr std::size_t png_header_size = png_signature.size() + ihdr_chunk_size;
constexpr std::uint32_t max_atlas_dimension = 4096;

std::uint32_t read_big_endian_u32(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    return (std::to_integer<std::uint32_t>(bytes[offset]) << 24) |
        (std::to_integer<std::uint32_t>(bytes[offset + 1]) << 16) |
        (std::to_integer<std::uint32_t>(bytes[offset + 2]) << 8) |
        std::to_integer<std::uint32_t>(bytes[offset + 3]);
}

bool chunk_type_is(std::span<const std::byte> bytes, std::size_t offset, const char (&tag)[5]) noexcept {
    return bytes[offset] == static_cast<std::byte>(tag[0]) &&
        bytes[offset + 1] == static_cast<std::byte>(tag[1]) &&
        bytes[offset + 2] == static_cast<std::byte>(tag[2]) &&
        bytes[offset + 3] == static_cast<std::byte>(tag[3]);
}

constexpr std::uint32_t max_font_entry_size = 32 * 1024 * 1024;

std::vector<std::byte> read_obb_font_entry(std::ifstream& obb, const sfh::installer::ObbEntry& entry,
                                           HMODULE zlib) {
    if (!entry.packed_size || entry.packed_size > max_font_entry_size ||
        !entry.original_size || entry.original_size > max_font_entry_size) return {};
    std::vector<std::byte> packed(entry.packed_size);
    if (!obb.seekg(entry.data_offset) ||
        !obb.read(reinterpret_cast<char*>(packed.data()), packed.size())) return {};
    if (entry.packed_size == entry.original_size) return packed;
    std::vector<std::byte> decoded(entry.original_size);
    if (!sfh::zlib_decompress(packed, decoded, zlib)) return {};
    return decoded;
}

bool next_png_chunk(std::span<const std::byte> bytes, std::size_t& offset,
                    std::span<const std::byte>& data, bool& idat, bool& iend) noexcept {
    if (bytes.size() - offset < 12) return false;
    const auto length = read_big_endian_u32(bytes, offset);
    if (length > bytes.size() - offset - 12) return false;
    idat = chunk_type_is(bytes, offset + 4, "IDAT");
    iend = chunk_type_is(bytes, offset + 4, "IEND");
    data = bytes.subspan(offset + 8, length);
    offset += 12 + length;
    return !iend || (data.empty() && offset == bytes.size());
}

int paeth_gray(int left, int up, int corner) noexcept {
    const int dl = std::abs(up - corner);
    const int du = std::abs(left - corner);
    const int dc = std::abs(left + up - 2 * corner);
    if (dl <= du && dl <= dc) return left;
    return du <= dc ? up : corner;
}

bool undo_gray_filter(unsigned char filter, unsigned char* row, const unsigned char* prev,
                      std::size_t width) noexcept {
    switch (filter) {
        case 0: return true;
        case 1:
            for (std::size_t i = 1; i < width; ++i) row[i] += row[i - 1];
            return true;
        case 2:
            if (prev) for (std::size_t i = 0; i < width; ++i) row[i] += prev[i];
            return true;
        case 3:
        case 4:
            for (std::size_t i = 0; i < width; ++i) {
                const int left = i ? row[i - 1] : 0;
                const int up = prev ? prev[i] : 0;
                const int corner = i && prev ? prev[i - 1] : 0;
                row[i] += static_cast<unsigned char>(filter == 3 ? (left + up) / 2
                                                               : paeth_gray(left, up, corner));
            }
            return true;
        default: return false;
    }
}

std::vector<std::uint8_t> decode_gray_coverage(std::span<const std::byte> png,
                                                sfh::AtlasSize size, HMODULE zlib) {
    std::vector<std::byte> compressed;
    std::size_t offset = png_header_size;
    for (;;) {
        std::span<const std::byte> chunk;
        bool idat{}, iend{};
        if (!next_png_chunk(png, offset, chunk, idat, iend)) return {};
        if (iend) break;
        if (idat) compressed.insert(compressed.end(), chunk.begin(), chunk.end());
    }
    const auto [width, height] = size;
    std::vector<std::byte> scanlines((width + 1) * height);
    if (!sfh::zlib_decompress(compressed, scanlines, zlib)) return {};
    std::vector<std::uint8_t> coverage(width * height);
    for (std::size_t y = 0; y < height; ++y) {
        const auto line = y * (width + 1);
        auto* row = coverage.data() + y * width;
        std::memcpy(row, scanlines.data() + line + 1, width);
        if (!undo_gray_filter(std::to_integer<unsigned char>(scanlines[line]), row,
                              y ? row - width : nullptr, width)) return {};
    }
    return coverage;
}

std::optional<sfh::OriginalWesternFont> read_western_font(
    std::ifstream& obb, const sfh::installer::ObbResult& directory,
    std::string_view profile, HMODULE zlib) {
    const sfh::installer::ObbEntry* font_entry = nullptr;
    const sfh::installer::ObbEntry* atlas_entry = nullptr;
    for (const auto& entry : directory.entries) {
        const std::string_view name = entry.name;
        if (!name.starts_with(profile)) continue;
        const auto suffix = name.substr(profile.size());
        if (suffix == ".font") font_entry = &entry;
        if (suffix == ".ktx") atlas_entry = &entry;
        if (font_entry && atlas_entry) break;
    }
    if (!font_entry || !atlas_entry) return {};
    const auto font = read_obb_font_entry(obb, *font_entry, zlib);
    if (font.empty()) return {};
    const auto png = read_obb_font_entry(obb, *atlas_entry, zlib);
    const auto header = sfh::decode_png_atlas_header(png);
    if (!header || header->bit_depth != 8 || header->color_type != 0 ||
        header->size.width > max_atlas_dimension || header->size.height > max_atlas_dimension ||
        png[26] != std::byte{0} || png[27] != std::byte{0} || png[28] != std::byte{0}) return {};
    auto parsed = sfh::parse_font(font, header->size);
    if (!parsed.ok()) return {};
    auto coverage = decode_gray_coverage(png, header->size, zlib);
    if (coverage.empty()) return {};
    return sfh::OriginalWesternFont{std::move(parsed.font), std::move(coverage)};
}

struct WesternFontArchive {
    explicit WesternFontArchive(const std::filesystem::path& game_root)
        : path(std::filesystem::absolute(game_root) / L"common.obb"),
          file(path, std::ios::binary),
          directory(file ? sfh::installer::inspect_obb(path.native()) : sfh::installer::ObbResult{}),
          zlib(directory.ok ? LoadLibraryExW((path.parent_path() / L"zlib1.dll").c_str(),
                                             nullptr, LOAD_WITH_ALTERED_SEARCH_PATH) : nullptr,
               &FreeLibrary) {}

    const std::filesystem::path path;
    std::ifstream file;
    sfh::installer::ObbResult directory;
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> zlib;
};
}

namespace sfh {

std::optional<OriginalWesternFont> load_original_western_font(
    const std::filesystem::path& game_root, std::size_t profile_index) noexcept {
    if (profile_index >= vector_font_profiles.size()) return {};
    try {
        WesternFontArchive archive(game_root);
        if (!archive.zlib) return {};
        return read_western_font(archive.file, archive.directory, vector_font_profiles[profile_index],
                                 archive.zlib.get());
    } catch (...) {
        return {};
    }
}

std::optional<OriginalWesternFonts> load_original_western_fonts(const std::filesystem::path& game_root) noexcept {
    try {
        WesternFontArchive archive(game_root);
        if (!archive.zlib) return {};
        OriginalWesternFonts fonts;
        for (std::size_t i = 0; i < fonts.size(); ++i) {
            auto font = read_western_font(archive.file, archive.directory, vector_font_profiles[i],
                                          archive.zlib.get());
            if (!font) return {};
            fonts[i] = std::move(*font);
        }
        return fonts;
    } catch (...) {
        return {};
    }
}

std::optional<PngAtlasHeader> decode_png_atlas_header(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < png_header_size) {
        return std::nullopt;
    }
    for (std::size_t index = 0; index < png_signature.size(); ++index) {
        if (bytes[index] != png_signature[index]) {
            return std::nullopt;
        }
    }
    if (read_big_endian_u32(bytes, 8) != 13 ||
        bytes[12] != std::byte{0x49} || bytes[13] != std::byte{0x48} ||
        bytes[14] != std::byte{0x44} || bytes[15] != std::byte{0x52}) {
        return std::nullopt;
    }

    const AtlasSize size{read_big_endian_u32(bytes, 16), read_big_endian_u32(bytes, 20)};
    if (size.width == 0 || size.height == 0) {
        return std::nullopt;
    }
    return PngAtlasHeader{size, std::to_integer<std::uint8_t>(bytes[24]),
        std::to_integer<std::uint8_t>(bytes[25])};
}

}
