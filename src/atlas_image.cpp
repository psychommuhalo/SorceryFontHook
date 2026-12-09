#include "sfh/atlas_image.h"
#include "sfh/config.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <emmintrin.h>
#include <fstream>
#include <string>
#include <utility>

namespace {
constexpr std::array png_signature{
    std::byte{0x89}, std::byte{0x50}, std::byte{0x4e}, std::byte{0x47},
    std::byte{0x0d}, std::byte{0x0a}, std::byte{0x1a}, std::byte{0x0a},
};
constexpr std::array<unsigned char, 12> ktx_signature{
    0xab, 'K', 'T', 'X', ' ', '1', '1', 0xbb, 13, 10, 26, 10,
};
constexpr std::size_t ihdr_chunk_size = 4 + 4 + 13 + 4;
constexpr std::size_t png_header_size = png_signature.size() + ihdr_chunk_size;
constexpr std::size_t ktx_header_size = 68;
constexpr std::uint32_t max_rgb_dimension = 4096;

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

struct Zlib {
    using Init = int(__cdecl*)(ZStream*, const char*, int);
    using Inflate = int(__cdecl*)(ZStream*, int);
    using End = int(__cdecl*)(ZStream*);
    using Version = const char*(__cdecl*)();

    Init init{};
    Inflate inflate{};
    End end{};
    const char* version{};

    explicit Zlib(HMODULE module) noexcept {
        if (!module) return;
        const auto init_fn = reinterpret_cast<Init>(GetProcAddress(module, "inflateInit_"));
        const auto inflate_fn = reinterpret_cast<Inflate>(GetProcAddress(module, "inflate"));
        const auto end_fn = reinterpret_cast<End>(GetProcAddress(module, "inflateEnd"));
        const auto version_fn = reinterpret_cast<Version>(GetProcAddress(module, "zlibVersion"));
        if (!init_fn || !inflate_fn || !end_fn || !version_fn) return;
        init = init_fn;
        inflate = inflate_fn;
        end = end_fn;
        version = version_fn();
    }
};

struct ScopedZlib {
    HMODULE loaded{};
    Zlib api{nullptr};

    explicit ScopedZlib(const std::filesystem::path& library = {}) {
        auto try_load = [&](const wchar_t* path, DWORD flags) {
            const HMODULE mod = LoadLibraryExW(path, nullptr, flags);
            if (!mod) return;
            api = Zlib(mod);
            if (api.init) {
                loaded = mod;
            } else {
                FreeLibrary(mod);
            }
        };
        if (!library.empty()) try_load(library.c_str(), LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!loaded) try_load(L"zlib1.dll", 0);
        if (!loaded) {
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
        if (!loaded) {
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

    ~ScopedZlib() {
        if (loaded) FreeLibrary(loaded);
    }
};

struct InflateStream {
    const Zlib& zlib;
    ZStream stream{};
    ~InflateStream() { if (stream.state) zlib.end(&stream); }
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

std::optional<std::array<ObbFontEntry, 2>> find_obb_fonts(std::ifstream& obb, std::string_view profile) {
    const std::streamoff file_size = obb.tellg();
    std::array<std::byte, obb_header_size> header;
    if (!read_obb_bytes(obb, 0, header.data(), header.size()) ||
        std::memcmp(header.data(), "AP_Pack!", 8) != 0) return std::nullopt;
    const auto size = read_little_endian_u32(header, 8);
    const auto table_offset = read_little_endian_u32(header, 12);
    if (size != file_size || table_offset < obb_header_size || table_offset > size ||
        (size - table_offset) % obb_record_size ||
        (size - table_offset) / obb_record_size > max_obb_entries) return std::nullopt;

    std::vector<std::byte> table(size - table_offset);
    if (!read_obb_bytes(obb, table_offset, table.data(), table.size())) return std::nullopt;
    const std::string stem(profile);
    const std::array names{stem + ".font", stem + ".ktx"};
    std::string name(names[0].size(), '\0');
    std::array<ObbFontEntry, 2> entries{};
    const auto in_payload = [&](std::uint32_t offset, std::uint32_t length) {
        return offset >= obb_header_size && offset <= table_offset && length <= table_offset - offset;
    };
    for (std::size_t offset = 0; offset < table.size(); offset += obb_record_size) {
        const auto name_size = read_little_endian_u32(table, offset + 4);
        if (name_size != names[0].size() && name_size != names[1].size()) continue;
        const auto name_offset = read_little_endian_u32(table, offset);
        if (!in_payload(name_offset, name_size) || !read_obb_bytes(obb, name_offset, name.data(), name_size)) {
            return std::nullopt;
        }
        const std::size_t index = name_size == names[0].size() ? 0 : 1;
        if (names[index] != std::string_view(name.data(), name_size)) continue;
        const ObbFontEntry entry{read_little_endian_u32(table, offset + 8),
            read_little_endian_u32(table, offset + 12), read_little_endian_u32(table, offset + 16)};
        if (entries[index].packed || !entry.packed || !entry.decoded ||
            entry.packed > max_font_entry_size || entry.decoded > max_font_entry_size ||
            !in_payload(entry.offset, entry.packed)) return std::nullopt;
        entries[index] = entry;
    }
    if (!entries[0].packed || !entries[1].packed) return std::nullopt;
    return entries;
}

std::optional<std::vector<std::byte>> read_obb_font_entry(
    std::ifstream& obb, ObbFontEntry entry, const Zlib& zlib) {
    std::vector<std::byte> packed(entry.packed);
    if (!read_obb_bytes(obb, entry.offset, packed.data(), packed.size())) return std::nullopt;
    if (entry.packed == entry.decoded) return packed;

    std::vector<std::byte> decoded(entry.decoded);
    InflateStream inflater{zlib};
    auto& stream = inflater.stream;
    if (zlib.init(&stream, zlib.version, static_cast<int>(sizeof(stream))) != 0) return std::nullopt;
    stream.next_in = reinterpret_cast<const unsigned char*>(packed.data());
    stream.avail_in = entry.packed;
    stream.next_out = reinterpret_cast<unsigned char*>(decoded.data());
    stream.avail_out = entry.decoded;
    constexpr int z_finish = 4, z_stream_end = 1;
    if (zlib.inflate(&stream, z_finish) != z_stream_end || stream.avail_in || stream.avail_out) {
        return std::nullopt;
    }
    return decoded;
}

std::optional<sfh::AtlasSize> rgb8_png_size(std::span<const std::byte> bytes) noexcept {
    const auto header = sfh::decode_png_atlas_header(bytes);
    if (!header || header->bit_depth != 8 || header->color_type != 2 ||
        header->size.width > max_rgb_dimension || header->size.height > max_rgb_dimension ||
        bytes[26] != std::byte{0} || bytes[27] != std::byte{0} || bytes[28] != std::byte{0}) {
        return std::nullopt;
    }
    return header->size;
}

// Advance by one complete chunk. Retain the original framing rules for RGB8 atlases.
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

void undo_sub(unsigned char* row, std::size_t length) noexcept {
    auto carry = _mm_setzero_si128();
    std::size_t i = 0;
    for (; i + 16 <= length; i += 16) {
        auto rgb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i));
        // Prefix sums for the three interleaved channels, modulo 256.
        rgb = _mm_add_epi8(rgb, _mm_slli_si128(rgb, 3));
        rgb = _mm_add_epi8(rgb, _mm_slli_si128(rgb, 6));
        rgb = _mm_add_epi8(rgb, _mm_slli_si128(rgb, 12));
        rgb = _mm_add_epi8(rgb, carry);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(row + i), rgb);
        carry = _mm_srli_si128(rgb, 13);
        carry = _mm_or_si128(carry, _mm_slli_si128(carry, 3));
        carry = _mm_or_si128(carry, _mm_slli_si128(carry, 6));
        carry = _mm_or_si128(carry, _mm_slli_si128(carry, 12));
    }
    if (i == 0) i = 3;
    for (; i < length; ++i) row[i] += row[i - 3];
}

void undo_up(unsigned char* row, const unsigned char* prev, std::size_t length) noexcept {
    std::size_t i = 0;
    for (; i + 16 <= length; i += 16) {
        const auto rgb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i));
        const auto up = _mm_loadu_si128(reinterpret_cast<const __m128i*>(prev + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(row + i), _mm_add_epi8(rgb, up));
    }
    for (; i < length; ++i) row[i] += prev[i];
}

__m128i load_rgb(const unsigned char* rgb) noexcept {
    int pixel;
    std::memcpy(&pixel, rgb, 4);
    return _mm_cvtsi32_si128(pixel);
}

__m128i abs_i16(__m128i v) noexcept {
    return _mm_max_epi16(v, _mm_sub_epi16(_mm_setzero_si128(), v));
}

__m128i paeth_rgb(__m128i left, __m128i up, __m128i corner) noexcept {
    const auto up_delta = _mm_sub_epi16(up, corner);
    const auto left_delta = _mm_sub_epi16(left, corner);
    const auto dist_left = abs_i16(up_delta);
    const auto dist_up = abs_i16(left_delta);
    const auto dist_corner = abs_i16(_mm_add_epi16(up_delta, left_delta));
    // Paeth ties prefer left, then up, then the upper-left corner.
    const auto use_left = _mm_cmpeq_epi16(dist_left,
        _mm_min_epi16(dist_left, _mm_min_epi16(dist_up, dist_corner)));
    const auto use_corner = _mm_cmpgt_epi16(dist_up, dist_corner);
    const auto other = _mm_or_si128(_mm_and_si128(use_corner, corner),
                                   _mm_andnot_si128(use_corner, up));
    return _mm_or_si128(_mm_and_si128(use_left, left), _mm_andnot_si128(use_left, other));
}

template <bool paeth>
void undo_rgb_neighbors(unsigned char* row, const unsigned char* prev, std::size_t length) noexcept {
    const auto zero = _mm_setzero_si128();
    auto left = zero;
    auto corner = zero;
    std::size_t i = 0;
    for (; i + 4 <= length; i += 3) {
        auto up = prev ? load_rgb(prev + i) : zero;
        __m128i prediction;
        if constexpr (paeth) {
            up = _mm_unpacklo_epi8(up, zero);
            prediction = _mm_packus_epi16(paeth_rgb(left, up, corner), zero);
            corner = up;
        } else {
            const auto odd = _mm_and_si128(_mm_xor_si128(left, up), _mm_set1_epi8(1));
            prediction = _mm_sub_epi8(_mm_avg_epu8(left, up), odd);
        }
        left = _mm_add_epi8(load_rgb(row + i), prediction);
        const int pixel = _mm_cvtsi128_si32(left);
        std::memcpy(row + i, &pixel, 3);
        if constexpr (paeth) left = _mm_unpacklo_epi8(left, zero);
    }
    // Load three bytes for the final pixel without reading past either scanline.
    int pixel = 0;
    std::memcpy(&pixel, row + i, 3);
    int above = 0;
    if (prev) std::memcpy(&above, prev + i, 3);
    const auto up = _mm_cvtsi32_si128(above);
    __m128i prediction;
    if constexpr (paeth) {
        prediction = _mm_packus_epi16(paeth_rgb(left, _mm_unpacklo_epi8(up, zero), corner), zero);
    } else {
        const auto odd = _mm_and_si128(_mm_xor_si128(left, up), _mm_set1_epi8(1));
        prediction = _mm_sub_epi8(_mm_avg_epu8(left, up), odd);
    }
    pixel = _mm_cvtsi128_si32(_mm_add_epi8(_mm_cvtsi32_si128(pixel), prediction));
    std::memcpy(row + i, &pixel, 3);
}

bool undo_filter(unsigned char filter, unsigned char* row, const unsigned char* prev,
                 std::size_t length) noexcept {
    switch (filter) {
        case 0: return true;
        case 1: undo_sub(row, length); return true;
        case 2: if (prev) undo_up(row, prev, length); return true;
        case 3: undo_rgb_neighbors<false>(row, prev, length); return true;
        case 4:
            if (prev) undo_rgb_neighbors<true>(row, prev, length);
            else undo_sub(row, length);
            return true;
        default: return false;
    }
}

std::optional<sfh::AtlasSize> rgb8_ktx_size(std::span<const std::byte> bytes,
                                           std::uint64_t file_size) noexcept {
    if (bytes.size() < ktx_header_size) return std::nullopt;
    for (std::size_t i = 0; i < ktx_signature.size(); ++i) {
        if (bytes[i] != static_cast<std::byte>(ktx_signature[i])) return std::nullopt;
    }
    const auto get = [&](std::size_t offset) { return read_little_endian_u32(bytes, offset); };
    const sfh::AtlasSize size{get(36), get(40)};
    // Only linear RGB8, one 2D face, one level, and no metadata. In particular
    // reject compressed/sRGB formats and automatic mip generation.
    if (get(12) != 0x04030201 || get(16) != 0x1401 || get(20) != 1 ||
        get(24) != 0x1907 || get(28) != 0x8051 || get(32) != 0x1907 ||
        size.width == 0 || size.width > max_rgb_dimension ||
        size.height == 0 || size.height > max_rgb_dimension ||
        get(44) != 0 || get(48) != 0 || get(52) != 1 || get(56) != 1 || get(60) != 0) {
        return std::nullopt;
    }
    const std::uint32_t stride = (size.width * 3u + 3u) & ~3u;
    const std::uint32_t payload_size = stride * size.height;
    if (get(64) != payload_size || file_size != ktx_header_size + payload_size) return std::nullopt;
    return size;
}
}

namespace sfh {

std::optional<AtlasHeader> decode_atlas_header(std::span<const std::byte> header,
                                               std::uint64_t file_size) noexcept {
    if (header.size() > file_size) return std::nullopt;
    if (const auto size = rgb8_ktx_size(header, file_size)) return AtlasHeader{*size, true};
    if (file_size >= png_header_size + 2 * 12 + 1) {
        if (const auto size = rgb8_png_size(header)) return AtlasHeader{*size, true};
    }
    const auto bitmap = decode_png_atlas_header(header);
    if (bitmap && bitmap->bit_depth == 8 && bitmap->color_type == 0) {
        return AtlasHeader{bitmap->size, false};
    }
    return std::nullopt;
}

std::optional<AtlasSize> decode_rgb8_png_atlas_header(std::span<const std::byte> bytes) noexcept {
    const auto size = rgb8_png_size(bytes);
    if (!size) return std::nullopt;
    bool saw_idat = false;
    std::size_t offset = png_header_size;
    while (offset < bytes.size()) {
        std::span<const std::byte> data;
        bool idat, iend;
        if (!next_png_chunk(bytes, offset, data, idat, iend)) return std::nullopt;
        if (iend) return saw_idat ? size : std::nullopt;
        saw_idat |= idat && !data.empty();
    }
    return std::nullopt;
}

namespace {
template <typename DecodeRow>
bool inflate_png_rows(std::span<const std::byte> bytes, std::uint32_t row_bytes,
                      std::uint32_t height, const Zlib& zlib, DecodeRow decode_row) {
    InflateStream inflater{zlib};
    auto& stream = inflater.stream;
    if (zlib.init(&stream, zlib.version, static_cast<int>(sizeof(stream))) != 0) return false;

    const auto scanline_size = 1u + row_bytes;
    std::array<std::byte, 1 + max_rgb_dimension * 3 + 3> scanline;
    std::memset(scanline.data() + scanline_size, 0, (4u - row_bytes % 4u) % 4u);
    const auto reset_output = [&] {
        stream.next_out = reinterpret_cast<unsigned char*>(scanline.data());
        stream.avail_out = scanline_size;
    };
    reset_output();
    constexpr int z_no_flush = 0, z_ok = 0, z_stream_end = 1, z_buf_error = -5;
    const auto expected_raw_size = scanline_size * height;
    bool finished = false;
    std::size_t offset = png_header_size;
    while (offset < bytes.size()) {
        std::span<const std::byte> data;
        bool idat, iend;
        if (!next_png_chunk(bytes, offset, data, idat, iend)) return false;
        if (iend) return finished && stream.total_out == expected_raw_size;
        if (!idat || data.empty() || finished) continue;

        stream.next_in = reinterpret_cast<const unsigned char*>(data.data());
        stream.avail_in = static_cast<unsigned int>(data.size());
        do {
            const int result = zlib.inflate(&stream, z_no_flush);
            if (result != z_ok && result != z_stream_end && result != z_buf_error) return false;
            if (stream.total_out > expected_raw_size) return false;
            const bool row_ready = stream.avail_out == 0;
            if (row_ready) {
                if (!decode_row(std::to_integer<unsigned char>(scanline[0]), scanline.data() + 1)) {
                    return false;
                }
                reset_output();
            }
            if (result == z_stream_end) {
                finished = true;
                break;
            }
            if (result == z_buf_error && stream.avail_in != 0) return false;
            if (stream.avail_in == 0 && !row_ready) break;
        } while (true);
    }
    return false;
}

std::optional<std::vector<std::byte>> inflate_rgb8_png(std::span<const std::byte> bytes,
                                                      AtlasSize size, const Zlib& zlib) {
    const auto row_bytes = size.width * 3u;
    const auto stride = (row_bytes + 3u) & ~3u;
    const auto payload_size = stride * size.height;
    std::vector<std::byte> ktx;
    ktx.reserve(ktx_header_size + payload_size);
    ktx.resize(ktx_header_size);
    std::memcpy(ktx.data(), ktx_signature.data(), ktx_signature.size());
    const std::array<std::uint32_t, 14> fields{
        0x04030201u, 0x1401u, 1u, 0x1907u, 0x8051u, 0x1907u,
        size.width, size.height, 0u, 0u, 1u, 1u, 0u, payload_size,
    };
    for (std::size_t i = 0; i < fields.size(); ++i) {
        write_little_endian_u32(ktx.data() + 12 + i * 4, fields[i]);
    }
    const auto decode_row = [&](unsigned char filter, std::byte* row) {
        const auto* prev = ktx.size() > ktx_header_size
            ? reinterpret_cast<const unsigned char*>(ktx.data() + ktx.size() - stride)
            : nullptr;
        if (!undo_filter(filter, reinterpret_cast<unsigned char*>(row), prev, row_bytes)) return false;
        ktx.insert(ktx.end(), row, row + stride);
        return true;
    };
    if (!inflate_png_rows(bytes, row_bytes, size.height, zlib, decode_row)) return std::nullopt;
    return ktx;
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
            if (prev) undo_up(row, prev, width);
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
}

std::optional<OriginalWesternFont> load_original_western_font(
    const std::filesystem::path& game_root, std::string_view profile) noexcept {
    try {
        if (std::ranges::find(vector_font_profiles, profile) == vector_font_profiles.end()) {
            return std::nullopt;
        }
        std::ifstream obb(game_root / L"common.obb", std::ios::binary | std::ios::ate);
        const auto entries = find_obb_fonts(obb, profile);
        if (!entries) return std::nullopt;

        const ScopedZlib zlib(std::filesystem::absolute(game_root / L"zlib1.dll"));
        if (!zlib.loaded) return std::nullopt;
        const auto font = read_obb_font_entry(obb, (*entries)[0], zlib.api);
        if (!font) return std::nullopt;
        const auto png = read_obb_font_entry(obb, (*entries)[1], zlib.api);
        if (!png) return std::nullopt;
        const auto header = decode_png_atlas_header(*png);
        if (!header || header->bit_depth != 8 || header->color_type != 0 ||
            header->size.width > max_rgb_dimension || header->size.height > max_rgb_dimension ||
            (*png)[26] != std::byte{0} || (*png)[27] != std::byte{0} || (*png)[28] != std::byte{0}) {
            return std::nullopt;
        }
        auto parsed = parse_font_with_atlas_size(*font, {header->size, false});
        if (!parsed.ok()) return std::nullopt;

        const auto [width, height] = header->size;
        OriginalWesternFont result;
        result.coverage.reserve(width * height);
        const auto decode_row = [&](unsigned char filter, std::byte* bytes) {
            auto* row = reinterpret_cast<std::uint8_t*>(bytes);
            const auto* prev = result.coverage.empty() ? nullptr
                : result.coverage.data() + result.coverage.size() - width;
            if (!undo_gray_filter(filter, row, prev, width)) return false;
            result.coverage.insert(result.coverage.end(), row, row + width);
            return true;
        };
        if (!inflate_png_rows(*png, width, height, zlib.api, decode_row)) return std::nullopt;
        result.master = std::move(parsed.font);
        return result;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::vector<std::byte>> decode_rgb8_png_to_ktx(std::span<const std::byte> bytes) noexcept {
    try {
        const auto size = rgb8_png_size(bytes);
        if (!size) return std::nullopt;
        // The game executable imports zlib1.dll and keeps it loaded for the process lifetime.
#ifndef SFH_STATIC
        static const Zlib game_zlib(GetModuleHandleW(L"zlib1.dll"));
        if (game_zlib.init) return inflate_rgb8_png(bytes, *size, game_zlib);
#endif
        const ScopedZlib zlib;
        if (zlib.loaded) return inflate_rgb8_png(bytes, *size, zlib.api);
        return std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<AtlasSize> decode_rgb8_ktx_atlas_header(std::span<const std::byte> bytes) noexcept {
    return rgb8_ktx_size(bytes, bytes.size());
}

ParseResult parse_font_with_atlas(std::span<const std::byte> font,
                                 std::span<const std::byte> atlas) noexcept {
    auto distance = decode_rgb8_ktx_atlas_header(atlas);
    if (!distance) distance = decode_rgb8_png_atlas_header(atlas);
    const auto bitmap = decode_png_atlas_header(atlas);
    if (!distance && (!bitmap || bitmap->bit_depth != 8 || bitmap->color_type != 0)) {
        return {nullptr, ParseError::atlas_mismatch};
    }
    return parse_font_with_atlas_size(font, {distance ? *distance : bitmap->size, distance.has_value()});
}

ParseResult parse_font_with_atlas_size(std::span<const std::byte> font,
                                      AtlasHeader atlas) noexcept {
    auto parsed = parse_font(font, atlas.size);
    if (parsed.ok() && parsed.font->distance_field() != atlas.distance_field) {
        return {nullptr, ParseError::atlas_mismatch};
    }
    return parsed;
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
