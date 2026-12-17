#include "sfh/atlas_image.h"
#include "sfh/utf8.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <bit>
#include <limits>
#include <type_traits>
#include <fstream>
#include <string>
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

std::uint32_t read_little_endian_u32(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    return std::to_integer<std::uint32_t>(bytes[offset]) |
        (std::to_integer<std::uint32_t>(bytes[offset + 1]) << 8) |
        (std::to_integer<std::uint32_t>(bytes[offset + 2]) << 16) |
        (std::to_integer<std::uint32_t>(bytes[offset + 3]) << 24);
}

bool chunk_type_is(std::span<const std::byte> bytes, std::size_t offset, const char (&tag)[5]) noexcept {
    return bytes[offset] == static_cast<std::byte>(tag[0]) &&
        bytes[offset + 1] == static_cast<std::byte>(tag[1]) &&
        bytes[offset + 2] == static_cast<std::byte>(tag[2]) &&
        bytes[offset + 3] == static_cast<std::byte>(tag[3]);
}

// Win32 z_stream ABI, also used by native_archive_io.cpp for raw deflate.
struct ZStream {
    const unsigned char* next_in;
    unsigned int avail_in;
    unsigned long total_in;
    unsigned char* next_out;
    unsigned int avail_out;
    unsigned long total_out;
    const char* msg;
    void* state;
    void* zalloc;
    void* zfree;
    void* opaque;
    int data_type;
    unsigned long adler;
    unsigned long reserved;
};

constexpr std::uint32_t obb_header_size = 16;
constexpr std::uint32_t obb_record_size = 20;
constexpr std::uint32_t max_obb_entries = 1'000'000;
constexpr std::uint32_t max_font_entry_size = 32 * 1024 * 1024;

struct ObbFontEntry {
    std::uint32_t offset{};
    std::uint32_t packed{};
    std::uint32_t decoded{};
};

bool read_obb_bytes(std::ifstream& obb, std::uint32_t offset, void* data, std::size_t size) {
    return obb.seekg(offset) && obb.read(static_cast<char*>(data), size);
}

using WesternEntries = std::array<std::array<ObbFontEntry, 2>, sfh::vector_font_profiles.size()>;

std::optional<WesternEntries> find_obb_fonts(std::ifstream& obb) {
    const std::streamoff file_size = obb.tellg();
    std::array<std::byte, obb_header_size> header;
    if (!read_obb_bytes(obb, 0, header.data(), header.size()) ||
        std::memcmp(header.data(), "AP_Pack!", 8) != 0) return {};
    const auto size = read_little_endian_u32(header, 8);
    const auto table_offset = read_little_endian_u32(header, 12);
    if (size != file_size || table_offset < obb_header_size || table_offset > size ||
        (size - table_offset) % obb_record_size ||
        (size - table_offset) / obb_record_size > max_obb_entries) return {};

    std::vector<std::byte> table(size - table_offset);
    if (!read_obb_bytes(obb, table_offset, table.data(), table.size())) return {};
    const auto in_payload = [&](std::uint32_t offset, std::uint32_t length) {
        return offset >= obb_header_size && offset <= table_offset && length <= table_offset - offset;
    };
    WesternEntries entries{};
    std::array<char, 64> name;
    for (std::size_t offset = 0; offset < table.size(); offset += obb_record_size) {
        const auto name_size = read_little_endian_u32(table, offset + 4);
        if (!name_size || name_size > name.size()) continue;
        const auto name_offset = read_little_endian_u32(table, offset);
        if (!in_payload(name_offset, name_size) ||
            !read_obb_bytes(obb, name_offset, name.data(), name_size)) return {};
        const std::string_view member{name.data(), name_size};
        const auto dot = member.rfind('.');
        if (dot == member.npos) continue;
        const auto profile = sfh::vector_font_profile_index(member.substr(0, dot));
        const auto suffix = member.substr(dot);
        if (profile == entries.size() || (suffix != ".font" && suffix != ".ktx")) continue;
        auto& entry = entries[profile][suffix == ".ktx"];
        if (entry.packed) return {};
        entry = {read_little_endian_u32(table, offset + 8), read_little_endian_u32(table, offset + 12),
                 read_little_endian_u32(table, offset + 16)};
        if (!entry.packed || !entry.decoded || entry.packed > max_font_entry_size ||
            entry.decoded > max_font_entry_size || !in_payload(entry.offset, entry.packed)) return {};
    }
    return entries;
}

std::vector<std::byte> read_obb_font_entry(std::ifstream& obb, ObbFontEntry entry, HMODULE zlib) {
    if (!entry.packed) return {};
    std::vector<std::byte> packed(entry.packed);
    if (!read_obb_bytes(obb, entry.offset, packed.data(), packed.size())) return {};
    if (entry.packed == entry.decoded) return packed;
    std::vector<std::byte> decoded(entry.decoded);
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
}

namespace sfh {

bool zlib_decompress(std::span<const std::byte> input, std::span<std::byte> output,
                     void* module) noexcept {
    const auto limit = (std::numeric_limits<unsigned int>::max)();
    if (input.empty() || output.empty() || input.size() > limit || output.size() > limit) return false;
    const auto zlib = module ? static_cast<HMODULE>(module) : GetModuleHandleW(L"zlib1.dll");
    if (!zlib) return false;
    using Init = int(__cdecl*)(ZStream*, const char*, int);
    using Inflate = int(__cdecl*)(ZStream*, int);
    using End = int(__cdecl*)(ZStream*);
    using Version = const char*(__cdecl*)();
    const auto init = std::bit_cast<Init>(GetProcAddress(zlib, "inflateInit_"));
    const auto inflate = std::bit_cast<Inflate>(GetProcAddress(zlib, "inflate"));
    const auto end = std::bit_cast<End>(GetProcAddress(zlib, "inflateEnd"));
    const auto version = std::bit_cast<Version>(GetProcAddress(zlib, "zlibVersion"));
    if (!init || !inflate || !end || !version) return false;
    ZStream stream{};
    if (init(&stream, version(), sizeof(stream)) != 0) return false;
    stream.next_in = reinterpret_cast<const unsigned char*>(input.data());
    stream.avail_in = static_cast<unsigned int>(input.size());
    stream.next_out = reinterpret_cast<unsigned char*>(output.data());
    stream.avail_out = static_cast<unsigned int>(output.size());
    constexpr int z_finish = 4, z_stream_end = 1;
    const bool ok = inflate(&stream, z_finish) == z_stream_end && !stream.avail_in && !stream.avail_out;
    end(&stream);
    return ok;
}

std::optional<OriginalWesternFonts> load_original_western_fonts(const std::filesystem::path& game_root) noexcept {
    try {
        std::ifstream obb(game_root / L"common.obb", std::ios::binary | std::ios::ate);
        const auto entries = find_obb_fonts(obb);
        if (!entries) return {};
        const auto dll = std::filesystem::absolute(game_root / L"zlib1.dll");
        const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> zlib{
            LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH), &FreeLibrary};
        if (!zlib) return {};
        OriginalWesternFonts fonts;
        for (std::size_t i = 0; i < fonts.size(); ++i) {
            const auto font = read_obb_font_entry(obb, (*entries)[i][0], zlib.get());
            const auto png = read_obb_font_entry(obb, (*entries)[i][1], zlib.get());
            const auto header = decode_png_atlas_header(png);
            if (!header || header->bit_depth != 8 || header->color_type != 0 ||
                header->size.width > max_atlas_dimension || header->size.height > max_atlas_dimension ||
                png[26] != std::byte{0} || png[27] != std::byte{0} || png[28] != std::byte{0}) return {};
            auto parsed = parse_font(font, header->size);
            if (!parsed.ok()) return {};
            auto coverage = decode_gray_coverage(png, header->size, zlib.get());
            if (coverage.empty()) return {};
            fonts[i] = {std::move(parsed.font), std::move(coverage)};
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
