#include "sfh/atlas_image.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
constexpr std::array png_signature{
    std::byte{0x89}, std::byte{0x50}, std::byte{0x4e}, std::byte{0x47},
    std::byte{0x0d}, std::byte{0x0a}, std::byte{0x1a}, std::byte{0x0a},
};
constexpr std::array<unsigned char, 12> ktx_signature{
    0xab, 'K', 'T', 'X', ' ', '1', '1', 0xbb, 13, 10, 26, 10,
};
constexpr std::size_t ihdr_chunk_size = 4 + 4 + 13 + 4;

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

void write_little_endian_u32(std::byte* destination, std::uint32_t value) noexcept {
    destination[0] = static_cast<std::byte>(value & 0xffu);
    destination[1] = static_cast<std::byte>((value >> 8) & 0xffu);
    destination[2] = static_cast<std::byte>((value >> 16) & 0xffu);
    destination[3] = static_cast<std::byte>((value >> 24) & 0xffu);
}

bool chunk_type_is(std::span<const std::byte> bytes, std::size_t offset, const char (&tag)[5]) noexcept {
    return bytes[offset] == static_cast<std::byte>(tag[0]) &&
        bytes[offset + 1] == static_cast<std::byte>(tag[1]) &&
        bytes[offset + 2] == static_cast<std::byte>(tag[2]) &&
        bytes[offset + 3] == static_cast<std::byte>(tag[3]);
}

using ZlibUncompressFn = int(__cdecl*)(unsigned char*, unsigned long*,
                                       const unsigned char*, unsigned long);

struct ScopedZlib {
    HMODULE loaded = nullptr;
    ZlibUncompressFn uncompress = nullptr;

    ScopedZlib() noexcept {
        if (const HMODULE existing = GetModuleHandleW(L"zlib1.dll")) {
            uncompress = reinterpret_cast<ZlibUncompressFn>(GetProcAddress(existing, "uncompress"));
            if (uncompress) return;
        }
        auto try_load = [&](const wchar_t* path, DWORD flags) {
            if (uncompress) return;
            const HMODULE mod = LoadLibraryExW(path, nullptr, flags);
            if (!mod) return;
            const auto fn = reinterpret_cast<ZlibUncompressFn>(GetProcAddress(mod, "uncompress"));
            if (fn) {
                loaded = mod;
                uncompress = fn;
            } else {
                FreeLibrary(mod);
            }
        };
        try_load(L"zlib1.dll", 0);
        if (!uncompress) {
            std::wstring exe_path(MAX_PATH, L'\0');
            const DWORD len = GetModuleFileNameW(nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size()));
            if (len > 0 && len < exe_path.size()) {
                exe_path.resize(len);
                const auto slash = exe_path.find_last_of(L"\\/");
                if (slash != std::wstring::npos) {
                    const std::wstring candidate = exe_path.substr(0, slash + 1) + L"zlib1.dll";
                    try_load(candidate.c_str(), LOAD_WITH_ALTERED_SEARCH_PATH);
                }
            }
        }
        if (!uncompress) {
            wchar_t game_dir[MAX_PATH]{};
            const DWORD len = GetEnvironmentVariableW(L"SORCERY_GAME_DIR", game_dir, MAX_PATH);
            if (len > 0 && len < MAX_PATH) {
                std::wstring candidate(game_dir, len);
                if (!candidate.empty() && candidate.back() != L'\\' && candidate.back() != L'/') {
                    candidate.push_back(L'\\');
                }
                candidate += L"zlib1.dll";
                try_load(candidate.c_str(), LOAD_WITH_ALTERED_SEARCH_PATH);
            }
        }
    }

    ~ScopedZlib() noexcept {
        if (loaded) FreeLibrary(loaded);
    }
};

std::uint8_t paeth_predictor(int a, int b, int c) noexcept {
    const int p = a + b - c;
    const int pa = std::abs(p - a);
    const int pb = std::abs(p - b);
    const int pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) return static_cast<std::uint8_t>(a);
    if (pb <= pc) return static_cast<std::uint8_t>(b);
    return static_cast<std::uint8_t>(c);
}
}

namespace sfh {

std::optional<AtlasSize> decode_rgb8_png_atlas_header(std::span<const std::byte> bytes) noexcept {
    const auto header = decode_png_atlas_header(bytes);
    if (!header || header->bit_depth != 8 || header->color_type != 2 ||
        header->size.width == 0 || header->size.width > 4096 ||
        header->size.height == 0 || header->size.height > 4096) {
        return std::nullopt;
    }
    // Require standard deflate/adaptive/non-interlaced RGB8 PNG framing.
    if (bytes[26] != std::byte{0} || bytes[27] != std::byte{0} || bytes[28] != std::byte{0}) {
        return std::nullopt;
    }
    bool saw_idat = false;
    bool saw_iend = false;
    std::size_t offset = png_signature.size();
    while (offset < bytes.size()) {
        if (bytes.size() - offset < 12) return std::nullopt;
        const std::uint32_t length = read_big_endian_u32(bytes, offset);
        if (bytes.size() - offset - 12 < length) return std::nullopt;
        if (chunk_type_is(bytes, offset + 4, "IDAT")) {
            if (length > 0) saw_idat = true;
        } else if (chunk_type_is(bytes, offset + 4, "IEND")) {
            if (length != 0 || offset + 12 != bytes.size()) return std::nullopt;
            saw_iend = true;
            break;
        }
        offset += 12 + static_cast<std::size_t>(length);
    }
    if (!saw_idat || !saw_iend) return std::nullopt;
    return header->size;
}

std::optional<std::vector<std::byte>> decode_rgb8_png_to_ktx(std::span<const std::byte> bytes) noexcept {
    try {
        const auto size = decode_rgb8_png_atlas_header(bytes);
        if (!size) return std::nullopt;

        std::size_t total_idat = 0;
        std::size_t offset = png_signature.size();
        while (offset + 12 <= bytes.size()) {
            const std::uint32_t length = read_big_endian_u32(bytes, offset);
            if (chunk_type_is(bytes, offset + 4, "IDAT")) {
                total_idat += length;
            } else if (chunk_type_is(bytes, offset + 4, "IEND")) {
                break;
            }
            offset += 12 + static_cast<std::size_t>(length);
        }
        if (total_idat == 0 || total_idat > ULONG_MAX) return std::nullopt;

        std::vector<unsigned char> compressed;
        compressed.reserve(total_idat);
        offset = png_signature.size();
        while (offset + 12 <= bytes.size()) {
            const std::uint32_t length = read_big_endian_u32(bytes, offset);
            if (chunk_type_is(bytes, offset + 4, "IDAT") && length > 0) {
                const auto* begin = reinterpret_cast<const unsigned char*>(bytes.data() + offset + 8);
                compressed.insert(compressed.end(), begin, begin + length);
            } else if (chunk_type_is(bytes, offset + 4, "IEND")) {
                break;
            }
            offset += 12 + static_cast<std::size_t>(length);
        }

        const std::uint64_t row_bytes_u64 = static_cast<std::uint64_t>(size->width) * 3ull;
        const std::uint64_t raw_size_u64 = static_cast<std::uint64_t>(size->height) * (1ull + row_bytes_u64);
        if (raw_size_u64 == 0 || raw_size_u64 > ULONG_MAX) return std::nullopt;
        const std::size_t row_bytes = static_cast<std::size_t>(row_bytes_u64);
        const std::size_t raw_size = static_cast<std::size_t>(raw_size_u64);

        ScopedZlib zlib;
        if (!zlib.uncompress) return std::nullopt;

        std::vector<unsigned char> raw(raw_size);
        unsigned long decoded_size = static_cast<unsigned long>(raw_size);
        if (zlib.uncompress(raw.data(), &decoded_size, compressed.data(),
                            static_cast<unsigned long>(compressed.size())) != 0 ||
            decoded_size != raw_size) {
            return std::nullopt;
        }
        compressed.clear();
        compressed.shrink_to_fit();

        const std::uint32_t stride = (size->width * 3u + 3u) & ~3u;
        const std::uint32_t payload_size = stride * size->height;
        std::vector<std::byte> ktx(68ull + payload_size, std::byte{0});
        std::memcpy(ktx.data(), ktx_signature.data(), ktx_signature.size());
        const std::array<std::uint32_t, 14> fields{
            0x04030201u, 0x1401u, 1u, 0x1907u, 0x8051u, 0x1907u,
            size->width, size->height, 0u, 0u, 1u, 1u, 0u, payload_size,
        };
        for (std::size_t i = 0; i < fields.size(); ++i) {
            write_little_endian_u32(ktx.data() + 12 + i * 4, fields[i]);
        }

        auto* pixels = reinterpret_cast<unsigned char*>(ktx.data() + 68);
        for (std::uint32_t y = 0; y < size->height; ++y) {
            const unsigned char* scanline = raw.data() + static_cast<std::size_t>(y) * (1u + row_bytes);
            const unsigned char filter = scanline[0];
            const unsigned char* src = scanline + 1;
            unsigned char* dst = pixels + static_cast<std::size_t>(y) * stride;
            const unsigned char* prev = y > 0 ? (pixels + static_cast<std::size_t>(y - 1) * stride) : nullptr;
            switch (filter) {
                case 0:
                    std::memcpy(dst, src, row_bytes);
                    break;
                case 1:
                    for (std::size_t i = 0; i < row_bytes; ++i) {
                        const unsigned char left = i >= 3 ? dst[i - 3] : 0;
                        dst[i] = static_cast<unsigned char>(src[i] + left);
                    }
                    break;
                case 2:
                    if (prev) {
                        for (std::size_t i = 0; i < row_bytes; ++i) {
                            dst[i] = static_cast<unsigned char>(src[i] + prev[i]);
                        }
                    } else {
                        std::memcpy(dst, src, row_bytes);
                    }
                    break;
                case 3:
                    for (std::size_t i = 0; i < row_bytes; ++i) {
                        const int left = i >= 3 ? dst[i - 3] : 0;
                        const int up = prev ? prev[i] : 0;
                        dst[i] = static_cast<unsigned char>(src[i] + ((left + up) >> 1));
                    }
                    break;
                case 4:
                    for (std::size_t i = 0; i < row_bytes; ++i) {
                        const int left = i >= 3 ? dst[i - 3] : 0;
                        const int up = prev ? prev[i] : 0;
                        const int up_left = (prev && i >= 3) ? prev[i - 3] : 0;
                        dst[i] = static_cast<unsigned char>(src[i] + paeth_predictor(left, up, up_left));
                    }
                    break;
                default:
                    return std::nullopt;
            }
        }
        return ktx;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<AtlasSize> decode_rgb8_ktx_atlas_header(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < 68) return std::nullopt;
    for (std::size_t i = 0; i < ktx_signature.size(); ++i) {
        if (bytes[i] != static_cast<std::byte>(ktx_signature[i])) return std::nullopt;
    }
    const auto get = [&](std::size_t offset) { return read_little_endian_u32(bytes, offset); };
    const AtlasSize size{get(36), get(40)};
    // Only linear RGB8, one 2D face, one level, and no metadata. In particular
    // reject compressed/sRGB formats and automatic mip generation.
    if (get(12) != 0x04030201 || get(16) != 0x1401 || get(20) != 1 ||
        get(24) != 0x1907 || get(28) != 0x8051 || get(32) != 0x1907 ||
        size.width == 0 || size.width > 4096 || size.height == 0 || size.height > 4096 ||
        get(44) != 0 || get(48) != 0 || get(52) != 1 || get(56) != 1 || get(60) != 0) {
        return std::nullopt;
    }
    const std::uint32_t stride = (size.width * 3u + 3u) & ~3u;
    const std::uint32_t payload_size = stride * size.height;
    if (get(64) != payload_size || bytes.size() != 68ull + payload_size) return std::nullopt;
    return size;
}

ParseResult parse_font_with_atlas(std::span<const std::byte> font,
                                 std::span<const std::byte> atlas) noexcept {
    auto distance = decode_rgb8_ktx_atlas_header(atlas);
    if (!distance) distance = decode_rgb8_png_atlas_header(atlas);
    const auto bitmap = decode_png_atlas_header(atlas);
    if (!distance && (!bitmap || bitmap->bit_depth != 8 || bitmap->color_type != 0)) {
        return {nullptr, ParseError::atlas_mismatch};
    }
    auto parsed = parse_font(font, distance ? *distance : bitmap->size);
    if (parsed.ok() && parsed.font->distance_field() != distance.has_value()) {
        return {nullptr, ParseError::atlas_mismatch};
    }
    return parsed;
}

std::optional<PngAtlasHeader> decode_png_atlas_header(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < png_signature.size() + ihdr_chunk_size) {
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
