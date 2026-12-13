#include "test_framework.h"
#include "sfh/obb_archive.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::size_t header_size = 16;
constexpr std::size_t table_stride = 20;

struct FixtureEntry {
    std::string name;
    std::vector<std::byte> packed;
    std::uint32_t original_size{};
};

class TempDirectory {
public:
    TempDirectory() {
        wchar_t temp[MAX_PATH]{};
        SFH_REQUIRE(GetTempPathW(MAX_PATH, temp) != 0);
        static std::atomic<unsigned long> sequence{};
        path_ = std::filesystem::path(temp) /
            (L"sfh-obb-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
             std::to_wstring(sequence.fetch_add(1)));
        SFH_REQUIRE(std::filesystem::create_directory(path_));
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    std::filesystem::path file(const wchar_t* name) const { return path_ / name; }

private:
    std::filesystem::path path_;
};

void append_u32(std::vector<std::byte>& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift != 32; shift += 8) {
        bytes.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
    }
}

void store_u32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
    SFH_REQUIRE(offset + sizeof(value) <= bytes.size());
    for (unsigned shift = 0; shift != 32; shift += 8) {
        bytes[offset + shift / 8] = static_cast<std::byte>((value >> shift) & 0xffU);
    }
}

void align_16(std::vector<std::byte>& bytes) {
    bytes.resize((bytes.size() + 15U) & ~std::size_t{15}, std::byte{});
}

std::vector<std::byte> bytes_of(std::string_view text) {
    std::vector<std::byte> bytes(text.size());
    std::memcpy(bytes.data(), text.data(), text.size());
    return bytes;
}

std::vector<std::byte> make_archive(const std::vector<FixtureEntry>& entries) {
    struct Record {
        std::uint32_t name_offset{};
        std::uint32_t name_size{};
        std::uint32_t data_offset{};
        std::uint32_t packed_size{};
        std::uint32_t original_size{};
    };

    std::vector<Record> records(entries.size());
    std::vector<std::byte> archive(header_size);
    const std::array<char, 8> magic{'A', 'P', '_', 'P', 'a', 'c', 'k', '!'};
    std::memcpy(archive.data(), magic.data(), magic.size());

    for (std::size_t index = 0; index < entries.size(); ++index) {
        records[index].data_offset = static_cast<std::uint32_t>(archive.size());
        records[index].packed_size = static_cast<std::uint32_t>(entries[index].packed.size());
        records[index].original_size = entries[index].original_size;
        archive.insert(archive.end(), entries[index].packed.begin(), entries[index].packed.end());
        align_16(archive);
    }
    for (std::size_t index = 0; index < entries.size(); ++index) {
        records[index].name_offset = static_cast<std::uint32_t>(archive.size());
        records[index].name_size = static_cast<std::uint32_t>(entries[index].name.size());
        const auto name = bytes_of(entries[index].name);
        archive.insert(archive.end(), name.begin(), name.end());
    }
    align_16(archive);
    const auto table_offset = static_cast<std::uint32_t>(archive.size());
    for (const auto& record : records) {
        append_u32(archive, record.name_offset);
        append_u32(archive, record.name_size);
        append_u32(archive, record.data_offset);
        append_u32(archive, record.packed_size);
        append_u32(archive, record.original_size);
    }
    store_u32(archive, 8, static_cast<std::uint32_t>(archive.size()));
    store_u32(archive, 12, table_offset);
    return archive;
}

void write_file(const std::filesystem::path& path, std::span<const std::byte> bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    SFH_REQUIRE(output.good());
}

SFH_TEST(obb_inspection_rejects_truncated_overlapping_and_out_of_bounds_archives) {
    TempDirectory temp;
    const auto first = bytes_of("first-payload");
    const auto second = bytes_of("second-payload");
    const auto valid = make_archive({
        {"first.bin", first, static_cast<std::uint32_t>(first.size())},
        {"second.bin", second, static_cast<std::uint32_t>(second.size())},
    });
    const auto valid_path = temp.file(L"valid.obb");
    write_file(valid_path, valid);
    const auto inspected = sfh::installer::inspect_obb(valid_path.wstring());
    SFH_REQUIRE(inspected.ok && inspected.entries.size() == 2);
    SFH_REQUIRE(inspected.entries[0].name == "first.bin" && inspected.entries[0].packed_size == first.size());
    SFH_REQUIRE(inspected.entries[1].name == "second.bin" && inspected.entries[1].original_size == second.size());
    const std::uint32_t table_offset =
        static_cast<std::uint32_t>(std::to_integer<unsigned char>(valid[12])) |
        (static_cast<std::uint32_t>(std::to_integer<unsigned char>(valid[13])) << 8) |
        (static_cast<std::uint32_t>(std::to_integer<unsigned char>(valid[14])) << 16) |
        (static_cast<std::uint32_t>(std::to_integer<unsigned char>(valid[15])) << 24);

    auto truncated = valid;
    truncated.pop_back();
    const auto truncated_path = temp.file(L"truncated.obb");
    write_file(truncated_path, truncated);
    SFH_REQUIRE(!sfh::installer::inspect_obb(truncated_path.wstring()).ok);

    auto overlapping = valid;
    store_u32(overlapping, table_offset + table_stride + 8, header_size);
    const auto overlapping_path = temp.file(L"overlap.obb");
    write_file(overlapping_path, overlapping);
    SFH_REQUIRE(!sfh::installer::inspect_obb(overlapping_path.wstring()).ok);

    auto out_of_bounds = valid;
    store_u32(out_of_bounds, table_offset + 8, table_offset - 1);
    store_u32(out_of_bounds, table_offset + 12, 8);
    const auto out_of_bounds_path = temp.file(L"out-of-bounds.obb");
    write_file(out_of_bounds_path, out_of_bounds);
    SFH_REQUIRE(!sfh::installer::inspect_obb(out_of_bounds_path.wstring()).ok);

    auto wrapped_range = valid;
    store_u32(wrapped_range, table_offset + 8,
              (std::numeric_limits<std::uint32_t>::max)() - 3U);
    store_u32(wrapped_range, table_offset + 12, 8);
    const auto wrapped_range_path = temp.file(L"wrapped-range.obb");
    write_file(wrapped_range_path, wrapped_range);
    SFH_REQUIRE(!sfh::installer::inspect_obb(wrapped_range_path.wstring()).ok);

    auto name_data_overlap = valid;
    const std::uint32_t first_name_offset =
        static_cast<std::uint32_t>(std::to_integer<unsigned char>(valid[table_offset])) |
        (static_cast<std::uint32_t>(std::to_integer<unsigned char>(valid[table_offset + 1])) << 8) |
        (static_cast<std::uint32_t>(std::to_integer<unsigned char>(valid[table_offset + 2])) << 16) |
        (static_cast<std::uint32_t>(std::to_integer<unsigned char>(valid[table_offset + 3])) << 24);
    store_u32(name_data_overlap, table_offset + 8, first_name_offset);
    store_u32(name_data_overlap, table_offset + 12, 1);
    const auto name_data_overlap_path = temp.file(L"name-data-overlap.obb");
    write_file(name_data_overlap_path, name_data_overlap);
    SFH_REQUIRE(!sfh::installer::inspect_obb(name_data_overlap_path.wstring()).ok);

    auto invalid_utf8 = valid;
    invalid_utf8[first_name_offset] = std::byte{0xff};
    const auto invalid_utf8_path = temp.file(L"invalid-utf8.obb");
    write_file(invalid_utf8_path, invalid_utf8);
    SFH_REQUIRE(!sfh::installer::inspect_obb(invalid_utf8_path.wstring()).ok);

    const auto unsafe_path = temp.file(L"unsafe.obb");
    write_file(unsafe_path, make_archive({
        {"../escape.bin", first, static_cast<std::uint32_t>(first.size())},
    }));
    SFH_REQUIRE(!sfh::installer::inspect_obb(unsafe_path.wstring()).ok);

    const auto duplicate_path = temp.file(L"duplicate.obb");
    write_file(duplicate_path, make_archive({
        {"same.bin", first, static_cast<std::uint32_t>(first.size())},
        {"same.bin", second, static_cast<std::uint32_t>(second.size())},
    }));
    SFH_REQUIRE(!sfh::installer::inspect_obb(duplicate_path.wstring()).ok);

    auto trailing = valid;
    trailing.push_back(std::byte{});
    const auto trailing_path = temp.file(L"trailing.obb");
    write_file(trailing_path, trailing);
    SFH_REQUIRE(!sfh::installer::inspect_obb(trailing_path.wstring()).ok);
}

}
