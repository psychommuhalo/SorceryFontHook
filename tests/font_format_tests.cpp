#include "sfh/font_format.h"
#include "sfh/native_archive_io.h"
#include "native_test_paths.h"
#include "test_framework.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::byte>;

Bytes original_font(std::string_view name) {
    static const auto root = sfh::test::game_directory();
    static const auto path = root / L"common.obb";
    static const auto archive = sfh::installer::inspect_obb(path.wstring());
    SFH_REQUIRE(archive.ok);
    const auto entry = std::ranges::find(archive.entries, name, &sfh::installer::ObbEntry::name);
    SFH_REQUIRE(entry != archive.entries.end());
    std::ifstream input(path, std::ios::binary);
    Bytes packed(entry->packed_size);
    input.seekg(entry->data_offset);
    SFH_REQUIRE(input.read(reinterpret_cast<char*>(packed.data()), entry->packed_size));
    if (entry->packed_size == entry->original_size) return packed;
    sfh::installer::ZlibApi zlib;
    std::wstring error;
    SFH_REQUIRE(zlib.load(root / L"zlib1.dll", false, error));
    Bytes decoded;
    SFH_REQUIRE(zlib.decompress(packed, entry->original_size, decoded));
    return decoded;
}

sfh::DiskHeader read_header(std::span<const std::byte> bytes) {
    SFH_REQUIRE(bytes.size() >= sizeof(sfh::DiskHeader));
    sfh::DiskHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    return header;
}

void write_header(Bytes& bytes, const sfh::DiskHeader& header) {
    std::memcpy(bytes.data(), &header, sizeof(header));
}

size_t glyph_offset(size_t index) {
    return sizeof(sfh::DiskHeader) + index * sizeof(sfh::DiskGlyph);
}

size_t ligature_offset(const sfh::DiskHeader& header, size_t index) {
    return sizeof(sfh::DiskHeader) + size_t(header.glyph_count) * sizeof(sfh::DiskGlyph)
        + index * sizeof(sfh::DiskLigature);
}

size_t kerning_offset(const sfh::DiskHeader& header, size_t index) {
    return sizeof(sfh::DiskHeader) + size_t(header.glyph_count) * sizeof(sfh::DiskGlyph)
        + size_t(header.ligature_count) * sizeof(sfh::DiskLigature)
        + index * sizeof(sfh::DiskKerning);
}

template <typename Record>
Record read_record(const Bytes& bytes, size_t offset) {
    Record record{};
    std::memcpy(&record, bytes.data() + offset, sizeof(record));
    return record;
}

template <typename Record>
void write_record(Bytes& bytes, size_t offset, const Record& record) {
    std::memcpy(bytes.data() + offset, &record, sizeof(record));
}

Bytes make_font_bytes(
    uint16_t glyph_count,
    uint16_t ligature_count,
    uint16_t kerning_count,
    uint16_t units_per_em,
    uint16_t atlas_size) {
    sfh::DiskHeader header{};
    std::memcpy(header.magic, "fontex02", 8);
    header.glyph_count = glyph_count;
    header.ligature_count = ligature_count;
    header.kerning_count = kerning_count;
    header.line_height = 128;
    header.baseline = 96;
    header.padding = 2;
    header.units_per_em = units_per_em;
    header.atlas_size = atlas_size;
    header.uv_scale = 1.0f / 4096.0f;
    header.missing[0] = 17;
    header.missing[1] = -23;

    const size_t size = sizeof(header)
        + size_t(glyph_count) * sizeof(sfh::DiskGlyph)
        + size_t(ligature_count) * sizeof(sfh::DiskLigature)
        + size_t(kerning_count) * sizeof(sfh::DiskKerning);
    Bytes bytes(size);
    write_header(bytes, header);

    for (uint32_t index = 0; index < glyph_count; ++index) {
        sfh::DiskGlyph glyph{};
        glyph.codepoint = index;
        glyph.x_advance = 64;
        glyph.box_right = 64;
        glyph.box_bottom = 64;
        glyph.tail = static_cast<uint16_t>(0x4000u + index);
        write_record(bytes, glyph_offset(index), glyph);
    }
    for (uint32_t index = 0; index < ligature_count; ++index) {
        sfh::DiskLigature ligature{0x66u, 0x69u, static_cast<uint16_t>(index), static_cast<uint16_t>(0x5000u + index)};
        write_record(bytes, ligature_offset(header, index), ligature);
    }
    for (uint32_t index = 0; index < kerning_count; ++index) {
        sfh::DiskKerning kerning{0x41u, 0x56u, static_cast<int16_t>(-1 - int32_t(index)), static_cast<uint16_t>(0x6000u + index)};
        write_record(bytes, kerning_offset(header, index), kerning);
    }
    return bytes;
}

void write_codepoint(Bytes& bytes, size_t index, uint32_t codepoint) {
    auto glyph = read_record<sfh::DiskGlyph>(bytes, glyph_offset(index));
    glyph.codepoint = codepoint;
    write_record(bytes, glyph_offset(index), glyph);
}

enum Mutation { BadMagic, Truncated, ExtraByte, RectanglePastWidth };

SFH_TEST(font_format_indexes_supplementary_glyphs_and_reads_local_distance_fonts) {
    auto bytes = make_font_bytes(2, 0, 0, 1000, 1024);
    auto glyph = read_record<sfh::DiskGlyph>(bytes, glyph_offset(1));
    glyph.codepoint = 0x10424;
    write_record(bytes, glyph_offset(1), glyph);
    const auto synthetic = sfh::parse_font(bytes, {1024, 1024});
    SFH_REQUIRE(synthetic.ok());
    SFH_REQUIRE(synthetic.font->index_for(0x10424) == 1u);
    SFH_REQUIRE(synthetic.font->glyph_for(0x10424)->codepoint == 0x10424u);

    wchar_t root[4096];
    const auto count = GetEnvironmentVariableW(L"SORCERY_PERF_FONTS", root, _countof(root));
    if (!count) return;
    SFH_REQUIRE(count < _countof(root));
    double elapsed_ms = 0;
    unsigned loaded = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
        if (entry.path().extension() != L".font") continue;
        Bytes data(static_cast<std::size_t>(entry.file_size()));
        std::ifstream input(entry.path(), std::ios::binary);
        SFH_REQUIRE(input.read(reinterpret_cast<char*>(data.data()), data.size()));
        const auto start = std::chrono::steady_clock::now();
        const auto font = sfh::parse_font(data, {4096, 4096});
        elapsed_ms += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        SFH_REQUIRE(font.ok());
        SFH_REQUIRE(font.font->distance_field());
        ++loaded;
    }
    SFH_REQUIRE(loaded == 9);
    std::printf("MasterFont: loaded %u local distance fonts in %.3f ms (parse only)\n", loaded, elapsed_ms);
}

SFH_TEST(font_format_distance_channels_are_explicit_and_bounded) {
    auto bytes = make_font_bytes(4, 0, 0, 2048, 4096);
    auto header = read_header(bytes);
    std::memcpy(header.magic, "sfhsdf01", 8);
    header.uv_scale = 0.05f;
    write_header(bytes, header);
    for (size_t i = 0; i < 4; ++i) {
        auto glyph = read_record<sfh::DiskGlyph>(bytes, glyph_offset(i));
        glyph.texture_x = static_cast<uint16_t>(i * 4096 + 4);
        glyph.texture_y = 4;
        write_record(bytes, glyph_offset(i), glyph);
    }
    const auto parsed = sfh::parse_font(bytes, {4096, 4096});
    SFH_REQUIRE(parsed.ok());
    // Native AP_Font_Data still receives the original ABI header.
    SFH_REQUIRE(std::memcmp(parsed.font->header().magic, "fontex02", 8) == 0);
    auto bad = bytes;
    auto glyph = read_record<sfh::DiskGlyph>(bad, glyph_offset(1));
    glyph.texture_x = 8191; // Rectangle crosses a channel boundary.
    write_record(bad, glyph_offset(1), glyph);
    SFH_REQUIRE(sfh::parse_font(bad, {4096, 4096}).error == sfh::ParseError::rectangle_outside_atlas);
    glyph.texture_x = 16388; // A fourth distance plane is not defined.
    write_record(bad, glyph_offset(1), glyph);
    SFH_REQUIRE(!sfh::parse_font(bad, {4096, 4096}).ok());
    std::memcpy(header.magic, "fontex02", 8);
    write_header(bytes, header);
    SFH_REQUIRE(sfh::parse_font(bytes, {4096, 4096}).error == sfh::ParseError::rectangle_outside_atlas);
}

Bytes mutate(const Bytes& valid, Mutation mutation) {
    Bytes bytes = valid;
    switch (mutation) {
    case BadMagic:
        bytes[0] = std::byte{'x'};
        break;
    case Truncated:
        bytes.pop_back();
        break;
    case ExtraByte:
        bytes.push_back(std::byte{});
        break;
    case RectanglePastWidth: {
        auto glyph = read_record<sfh::DiskGlyph>(bytes, glyph_offset(0));
        glyph.texture_x = 4096;
        write_record(bytes, glyph_offset(0), glyph);
        break;
    }
    }
    return bytes;
}

}

SFH_TEST(parses_all_original_fonts) {
    const char* names[] = {
        "Baskerville-Bold.font", "Baskerville-BoldItalic.font",
        "Baskerville-Italic.font", "Baskerville.font",
        "Helvetica-Bold.font", "Helvetica-Oblique.font", "Helvetica.font",
        "Journal.font", "ShangriLaNF.font", "Zapfino.font"
    };
    for (const auto* name : names) {
        auto bytes = original_font(name);
        auto header = read_header(bytes);
        auto result = sfh::parse_font(bytes, {1024, 1024});
        SFH_REQUIRE(result.ok());
        SFH_REQUIRE(result.font->glyphs().size() == header.glyph_count);
        SFH_REQUIRE(result.font->ligatures().size() == header.ligature_count);
        SFH_REQUIRE(result.font->kernings().size() == header.kerning_count);
        SFH_REQUIRE(result.font->header().atlas_size == 1024u);
    }
}

SFH_TEST(original_headers_distinguish_units_per_em_from_atlas_size) {
    struct Expected {
        const char* name;
        uint16_t units_per_em;
    };
    const Expected expected[] = {
        {"Baskerville.font", 2048u},
        {"Helvetica-Bold.font", 1000u},
        {"Zapfino.font", 400u},
    };
    for (const auto& item : expected) {
        const auto bytes = original_font(item.name);
        const auto header = read_header(bytes);
        SFH_REQUIRE(header.units_per_em == item.units_per_em);
        SFH_REQUIRE(header.atlas_size == 1024u);
        SFH_REQUIRE(sfh::parse_font(bytes, {1024u, 1024u}).ok());
    }
}

SFH_TEST(validates_square_png_side_against_header_and_preserves_units_per_em) {
    auto bytes = make_font_bytes(1, 0, 0, 2048, 2);
    auto glyph = read_record<sfh::DiskGlyph>(bytes, glyph_offset(0));
    glyph.texture_x = 1;
    write_record(bytes, glyph_offset(0), glyph);

    auto parsed = sfh::parse_font(bytes, {2, 2});
    SFH_REQUIRE(parsed.ok());
    SFH_REQUIRE(parsed.font->header().units_per_em == 2048u);
    SFH_REQUIRE(parsed.font->header().atlas_size == 2u);
    SFH_REQUIRE(sfh::parse_font(bytes, {1, 1}).error == sfh::ParseError::atlas_mismatch);
    SFH_REQUIRE(sfh::parse_font(bytes, {2, 1}).error == sfh::ParseError::atlas_mismatch);
    auto zero_units = bytes;
    auto zero_units_header = read_header(zero_units);
    zero_units_header.units_per_em = 0;
    write_header(zero_units, zero_units_header);
    SFH_REQUIRE(sfh::parse_font(zero_units, {2, 2}).error == sfh::ParseError::invalid_header);
}

SFH_TEST(rejects_bad_magic_truncation_size_mismatch_and_bad_rect_in_font) {
    auto valid = make_font_bytes(257, 0, 1, 4096, 4096);
    for (auto mutation : {BadMagic, Truncated, ExtraByte, RectanglePastWidth}) {
        auto bytes = mutate(valid, mutation);
        SFH_REQUIRE(!sfh::parse_font(bytes, {4096, 4096}).ok());
    }

    SFH_REQUIRE(sfh::parse_font(std::span<const std::byte>(valid).first(31), {4096, 4096}).error
        == sfh::ParseError::truncated_header);
    SFH_REQUIRE(sfh::parse_font(mutate(valid, BadMagic), {4096, 4096}).error
        == sfh::ParseError::bad_magic);
    SFH_REQUIRE(sfh::parse_font(mutate(valid, Truncated), {4096, 4096}).error
        == sfh::ParseError::bad_file_size);
    SFH_REQUIRE(sfh::parse_font(mutate(valid, RectanglePastWidth), {4096, 4096}).error
        == sfh::ParseError::rectangle_outside_atlas);

    auto negative = valid;
    auto glyph = read_record<sfh::DiskGlyph>(negative, glyph_offset(0));
    glyph.offset_x = 65;
    glyph.box_right = 64;
    write_record(negative, glyph_offset(0), glyph);
    SFH_REQUIRE(sfh::parse_font(negative, {4096, 4096}).error
        == sfh::ParseError::negative_rectangle);
}

SFH_TEST(indexes_a_codepoint_above_byte_range_in_font) {
    auto bytes = make_font_bytes(257, 0, 1, 4096, 4096);
    write_codepoint(bytes, 256, 0x4E39u);
    auto parsed = sfh::parse_font(bytes, {4096, 4096});
    SFH_REQUIRE(parsed.ok());
    SFH_REQUIRE(parsed.font->index_for(0x4E39u).value() == 256u);
    SFH_REQUIRE(parsed.font->glyph_for(0x4E39u)->codepoint == 0x4E39u);
}

SFH_TEST(rejects_duplicate_glyph_codepoints_in_font) {
    auto bytes = make_font_bytes(2, 0, 0, 64, 64);
    write_codepoint(bytes, 1, 0);
    auto parsed = sfh::parse_font(bytes, {64, 64});
    SFH_REQUIRE(parsed.error == sfh::ParseError::duplicate_glyph);
}

SFH_TEST(preserves_records_and_uses_last_pair_in_font_indexes) {
    auto bytes = make_font_bytes(3, 2, 2, 64, 64);
    write_codepoint(bytes, 0, 0x41u);
    write_codepoint(bytes, 1, 0xFFFDu);
    write_codepoint(bytes, 2, 0x3Fu);
    const auto disk_header = read_header(bytes);
    const auto disk_glyph = read_record<sfh::DiskGlyph>(bytes, glyph_offset(2));
    const auto disk_ligature = read_record<sfh::DiskLigature>(bytes, ligature_offset(disk_header, 1));
    const auto disk_kerning = read_record<sfh::DiskKerning>(bytes, kerning_offset(disk_header, 1));

    auto parsed = sfh::parse_font(bytes, {64, 64});
    SFH_REQUIRE(parsed.ok());
    bytes.assign(bytes.size(), std::byte{0xCC});
    SFH_REQUIRE(std::memcmp(&parsed.font->header(), &disk_header, sizeof(disk_header)) == 0);
    SFH_REQUIRE(std::memcmp(&parsed.font->glyphs()[2], &disk_glyph, sizeof(disk_glyph)) == 0);
    SFH_REQUIRE(std::memcmp(&parsed.font->ligatures()[1], &disk_ligature, sizeof(disk_ligature)) == 0);
    SFH_REQUIRE(std::memcmp(&parsed.font->kernings()[1], &disk_kerning, sizeof(disk_kerning)) == 0);
    SFH_REQUIRE(parsed.font->header().missing[0] == 17);
    SFH_REQUIRE(parsed.font->header().missing[1] == -23);
    SFH_REQUIRE(parsed.font->glyphs()[2].tail == 0x4002u);
    SFH_REQUIRE(parsed.font->ligatures()[1].tail == 0x5001u);
    SFH_REQUIRE(parsed.font->kernings()[1].tail == 0x6001u);
    SFH_REQUIRE(parsed.font->glyph_for(0x10FFFFu)->codepoint == 0xFFFDu);
    SFH_REQUIRE(parsed.font->ligature_for(0x66u, 0x69u)->result == 1u);
    SFH_REQUIRE(parsed.font->kerning_for(0x41u, 0x56u)->amount == -2);
    SFH_REQUIRE(!parsed.font->index_for(0x10FFFFu).has_value());
}

SFH_TEST(selects_question_mark_then_record_zero_as_missing_font_glyph) {
    auto question = make_font_bytes(2, 0, 0, 64, 64);
    write_codepoint(question, 0, 0x41u);
    write_codepoint(question, 1, 0x3Fu);
    auto parsed_question = sfh::parse_font(question, {64, 64});
    SFH_REQUIRE(parsed_question.ok());
    SFH_REQUIRE(parsed_question.font->glyph_for(0x1234u)->codepoint == 0x3Fu);

    auto first = make_font_bytes(2, 0, 0, 64, 64);
    write_codepoint(first, 0, 0x41u);
    write_codepoint(first, 1, 0x42u);
    auto parsed_first = sfh::parse_font(first, {64, 64});
    SFH_REQUIRE(parsed_first.ok());
    SFH_REQUIRE(parsed_first.font->glyph_for(0x1234u)->codepoint == 0x41u);
}
