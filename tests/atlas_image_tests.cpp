#include "sfh/atlas_image.h"
#include "test_framework.h"

#include <array>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <cstring>
#include <vector>

namespace {
constexpr std::array<std::byte, 33> grayscale_4096_header{
    std::byte{0x89}, std::byte{0x50}, std::byte{0x4e}, std::byte{0x47},
    std::byte{0x0d}, std::byte{0x0a}, std::byte{0x1a}, std::byte{0x0a},
    std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x0d},
    std::byte{0x49}, std::byte{0x48}, std::byte{0x44}, std::byte{0x52},
    std::byte{0x00}, std::byte{0x00}, std::byte{0x10}, std::byte{0x00},
    std::byte{0x00}, std::byte{0x00}, std::byte{0x10}, std::byte{0x00},
    std::byte{0x08}, std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
    std::byte{0x00},
    std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
};
}

SFH_TEST(png_atlas_header_decodes_grayscale_4096_metadata) {
    const auto decoded = sfh::decode_png_atlas_header(grayscale_4096_header);
    SFH_REQUIRE(decoded.has_value());
    SFH_REQUIRE(decoded->size.width == 4096);
    SFH_REQUIRE(decoded->size.height == 4096);
    SFH_REQUIRE(decoded->bit_depth == 8);
    SFH_REQUIRE(decoded->color_type == 0);
}

SFH_TEST(png_atlas_header_rejects_invalid_signature_and_ihdr) {
    auto bytes = grayscale_4096_header;
    bytes[0] = std::byte{0};
    SFH_REQUIRE(!sfh::decode_png_atlas_header(bytes).has_value());

    bytes = grayscale_4096_header;
    bytes[12] = std::byte{0x50};
    SFH_REQUIRE(!sfh::decode_png_atlas_header(bytes).has_value());

    bytes = grayscale_4096_header;
    bytes[11] = std::byte{0x0c};
    SFH_REQUIRE(!sfh::decode_png_atlas_header(bytes).has_value());
}

SFH_TEST(png_atlas_header_rejects_zero_dimensions) {
    auto bytes = grayscale_4096_header;
    bytes[18] = std::byte{0};
    SFH_REQUIRE(!sfh::decode_png_atlas_header(bytes).has_value());

    bytes = grayscale_4096_header;
    bytes[22] = std::byte{0};
    SFH_REQUIRE(!sfh::decode_png_atlas_header(bytes).has_value());
}

SFH_TEST(png_atlas_header_rejects_every_relevant_truncation) {
    for (std::size_t length = 0; length < grayscale_4096_header.size(); ++length) {
        const std::span<const std::byte> truncated(grayscale_4096_header.data(), length);
        SFH_REQUIRE(!sfh::decode_png_atlas_header(truncated).has_value());
    }
}

namespace {
std::vector<std::byte> rgb8_ktx(std::uint32_t width, std::uint32_t height) {
    const std::array<unsigned char, 12> signature{
        0xab, 'K', 'T', 'X', ' ', '1', '1', 0xbb, 13, 10, 26, 10};
    const std::uint32_t payload = ((width * 3u + 3u) & ~3u) * height;
    const std::array<std::uint32_t, 14> fields{
        0x04030201, 0x1401, 1, 0x1907, 0x8051, 0x1907,
        width, height, 0, 0, 1, 1, 0, payload};
    std::vector<std::byte> bytes(68 + payload);
    std::memcpy(bytes.data(), signature.data(), signature.size());
    std::memcpy(bytes.data() + 12, fields.data(), sizeof(fields));
    return bytes;
}
}

SFH_TEST(rgb8_ktx_atlas_preserves_row_padding_and_rejects_lossy_or_malformed_data) {
    const auto good = rgb8_ktx(3, 2);
    const auto decoded = sfh::decode_rgb8_ktx_atlas_header(good);
    SFH_REQUIRE(decoded && decoded->width == 3 && decoded->height == 2);
    SFH_REQUIRE(good.size() == 92);
    for (std::size_t offset = 12; offset <= 64; offset += 4) {
        auto bad = good;
        // Invalid byte order/type, compressed or sRGB data, zero/excessive
        // dimensions, extra faces/levels/metadata, and inconsistent payload.
        bad[offset] ^= std::byte{0xff};
        SFH_REQUIRE(!sfh::decode_rgb8_ktx_atlas_header(bad));
    }
    for (std::size_t size = 0; size < good.size(); ++size) {
        SFH_REQUIRE(!sfh::decode_rgb8_ktx_atlas_header(std::span{good}.first(size)));
    }
    auto extra = good;
    extra.push_back(std::byte{});
    SFH_REQUIRE(!sfh::decode_rgb8_ktx_atlas_header(extra));
}

SFH_TEST(font_atlas_pair_requires_lossless_ktx_for_distance_and_png_for_bitmap) {
    sfh::DiskHeader header{};
    std::memcpy(header.magic, "sfhsdf01", 8);
    header.glyph_count = 1;
    header.units_per_em = 1000;
    header.atlas_size = 4096;
    header.uv_scale = .05f;
    sfh::DiskGlyph glyph{};
    glyph.codepoint = 0x6c38;
    glyph.x_advance = 1000;
    std::array<std::byte, sizeof(header) + sizeof(glyph)> font{};
    std::memcpy(font.data(), &header, sizeof(header));
    std::memcpy(font.data() + sizeof(header), &glyph, sizeof(glyph));
    const auto ktx = rgb8_ktx(4096, 4096);
    SFH_REQUIRE(sfh::parse_font_with_atlas(font, ktx).ok());
    auto png = grayscale_4096_header;
    png[25] = std::byte{2};
    SFH_REQUIRE(!sfh::parse_font_with_atlas(font, png).ok());
    SFH_REQUIRE(!sfh::parse_font_with_atlas(font, grayscale_4096_header).ok());
    std::memcpy(font.data(), "fontex02", 8);
    SFH_REQUIRE(!sfh::parse_font_with_atlas(font, ktx).ok());
    SFH_REQUIRE(sfh::parse_font_with_atlas(font, grayscale_4096_header).ok());
}

namespace {
std::vector<std::byte> build_test_rgb8_png(std::uint32_t width, std::uint32_t height,
                                           const std::vector<unsigned char>& raw_scanlines) {
    auto push_be32 = [](std::vector<std::byte>& out, std::uint32_t v) {
        out.push_back(static_cast<std::byte>((v >> 24) & 0xffu));
        out.push_back(static_cast<std::byte>((v >> 16) & 0xffu));
        out.push_back(static_cast<std::byte>((v >> 8) & 0xffu));
        out.push_back(static_cast<std::byte>(v & 0xffu));
    };
    auto push_chunk = [&](std::vector<std::byte>& out, const char (&type)[5],
                          const std::vector<unsigned char>& payload) {
        push_be32(out, static_cast<std::uint32_t>(payload.size()));
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>(type[i]));
        for (unsigned char b : payload) out.push_back(static_cast<std::byte>(b));
        push_be32(out, 0u);
    };
    // Build an uncompressed stored zlib stream (CMF=0x78, FLG=0x01, BFINAL=1 BTYPE=00, Adler-32)
    // so the test needs no zlib encoder.
    std::vector<unsigned char> zlib_stream;
    zlib_stream.push_back(0x78);
    zlib_stream.push_back(0x01);
    const std::uint16_t len = static_cast<std::uint16_t>(raw_scanlines.size());
    const std::uint16_t nlen = static_cast<std::uint16_t>(~len);
    zlib_stream.push_back(0x01);  // BFINAL=1, BTYPE=00 (stored)
    zlib_stream.push_back(static_cast<unsigned char>(len & 0xffu));
    zlib_stream.push_back(static_cast<unsigned char>((len >> 8) & 0xffu));
    zlib_stream.push_back(static_cast<unsigned char>(nlen & 0xffu));
    zlib_stream.push_back(static_cast<unsigned char>((nlen >> 8) & 0xffu));
    zlib_stream.insert(zlib_stream.end(), raw_scanlines.begin(), raw_scanlines.end());
    std::uint32_t s1 = 1, s2 = 0;
    for (unsigned char b : raw_scanlines) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    const std::uint32_t adler = (s2 << 16) | s1;
    zlib_stream.push_back(static_cast<unsigned char>((adler >> 24) & 0xffu));
    zlib_stream.push_back(static_cast<unsigned char>((adler >> 16) & 0xffu));
    zlib_stream.push_back(static_cast<unsigned char>((adler >> 8) & 0xffu));
    zlib_stream.push_back(static_cast<unsigned char>(adler & 0xffu));

    std::vector<std::byte> png{
        std::byte{0x89}, std::byte{0x50}, std::byte{0x4e}, std::byte{0x47},
        std::byte{0x0d}, std::byte{0x0a}, std::byte{0x1a}, std::byte{0x0a},
    };
    std::vector<unsigned char> ihdr(13, 0);
    ihdr[0] = static_cast<unsigned char>((width >> 24) & 0xffu);
    ihdr[1] = static_cast<unsigned char>((width >> 16) & 0xffu);
    ihdr[2] = static_cast<unsigned char>((width >> 8) & 0xffu);
    ihdr[3] = static_cast<unsigned char>(width & 0xffu);
    ihdr[4] = static_cast<unsigned char>((height >> 24) & 0xffu);
    ihdr[5] = static_cast<unsigned char>((height >> 16) & 0xffu);
    ihdr[6] = static_cast<unsigned char>((height >> 8) & 0xffu);
    ihdr[7] = static_cast<unsigned char>(height & 0xffu);
    ihdr[8] = 8;  // bit_depth
    ihdr[9] = 2;  // color_type = RGB
    push_chunk(png, "IHDR", ihdr);
    push_chunk(png, "IDAT", zlib_stream);
    push_chunk(png, "IEND", {});
    return png;
}
}

SFH_TEST(rgb8_png_distance_atlas_decodes_all_filters_to_padded_ktx) {
    // 3x5 RGB image (row_bytes=9 -> stride=12 with 3 padding zero bytes per row),
    // exercising all 5 PNG scanline filters (0=None, 1=Sub, 2=Up, 3=Avg, 4=Paeth).
    constexpr std::uint32_t w = 3, h = 5;
    const std::array<std::array<unsigned char, 9>, 5> expected{{
        {10, 20, 30, 40, 50, 60, 70, 80, 90},
        {15, 25, 35, 60, 75, 90, 120, 140, 160},
        {20, 30, 40, 80, 95, 110, 150, 170, 190},
        {25, 35, 45, 100, 115, 130, 180, 200, 220},
        {30, 40, 50, 120, 135, 150, 210, 230, 250},
    }};
    auto paeth = [](int a, int b, int c) {
        const int p = a + b - c;
        const int pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
        return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
    };
    std::vector<unsigned char> scanlines;
    for (std::size_t y = 0; y < h; ++y) {
        scanlines.push_back(static_cast<unsigned char>(y));  // filter = y (0..4)
        for (std::size_t i = 0; i < 9; ++i) {
            const int cur = expected[y][i];
            const int left = i >= 3 ? expected[y][i - 3] : 0;
            const int up = y > 0 ? expected[y - 1][i] : 0;
            const int up_left = (y > 0 && i >= 3) ? expected[y - 1][i - 3] : 0;
            int pred = 0;
            if (y == 1) pred = left;
            else if (y == 2) pred = up;
            else if (y == 3) pred = (left + up) >> 1;
            else if (y == 4) pred = paeth(left, up, up_left);
            scanlines.push_back(static_cast<unsigned char>((cur - pred) & 0xff));
        }
    }
    const auto png = build_test_rgb8_png(w, h, scanlines);
    const auto header = sfh::decode_rgb8_png_atlas_header(png);
    SFH_REQUIRE(header && header->width == w && header->height == h);

    // Distance font accepts valid framed RGB8 PNG; bitmap font rejects it.
    sfh::DiskHeader dh{};
    std::memcpy(dh.magic, "sfhsdf01", 8);
    dh.glyph_count = 1;
    dh.units_per_em = 1000;
    dh.atlas_size = 5;
    dh.uv_scale = .05f;
    sfh::DiskGlyph dg{};
    dg.codepoint = 0x6c38;
    dg.x_advance = 1000;
    std::array<std::byte, sizeof(dh) + sizeof(dg)> dfont{};
    std::memcpy(dfont.data(), &dh, sizeof(dh));
    std::memcpy(dfont.data() + sizeof(dh), &dg, sizeof(dg));
    // Square 4096x4096 framed RGB8 PNG for parse_font_with_atlas (sfhsdf01 requires atlas_size=4096).
    const auto framed_4096_png = build_test_rgb8_png(4096, 4096, {0});
    dh.atlas_size = 4096;
    std::memcpy(dfont.data(), &dh, sizeof(dh));
    SFH_REQUIRE(sfh::parse_font_with_atlas(dfont, framed_4096_png).ok());
    std::memcpy(dfont.data(), "fontex02", 8);
    SFH_REQUIRE(!sfh::parse_font_with_atlas(dfont, framed_4096_png).ok());

    const auto ktx = sfh::decode_rgb8_png_to_ktx(png);
    SFH_REQUIRE(ktx.has_value());
    const auto ktx_hdr = sfh::decode_rgb8_ktx_atlas_header(*ktx);
    SFH_REQUIRE(ktx_hdr && ktx_hdr->width == w && ktx_hdr->height == h);
    SFH_REQUIRE(ktx->size() == 68 + 12 * 5);
    for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t i = 0; i < 9; ++i) {
            SFH_REQUIRE(std::to_integer<unsigned char>((*ktx)[68 + y * 12 + i]) == expected[y][i]);
        }
        for (std::size_t pad = 9; pad < 12; ++pad) {
            SFH_REQUIRE(std::to_integer<unsigned char>((*ktx)[68 + y * 12 + pad]) == 0);
        }
    }
}
