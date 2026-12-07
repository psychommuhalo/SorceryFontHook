#include "test_framework.h"
#include "sfh/obb_archive.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "native_test_paths.h"
#include <bcrypt.h>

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
#include <thread>
#include <vector>

namespace {

using sfh::installer::ObbReplacement;
using sfh::installer::Sha256;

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

std::vector<std::byte> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    SFH_REQUIRE(input.good());
    const auto size = input.tellg();
    SFH_REQUIRE(size >= 0);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    SFH_REQUIRE(input.good());
    return bytes;
}

Sha256 sha256(std::span<const std::byte> bytes) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD object_size = 0;
    DWORD result_size = 0;
    Sha256 digest{};
    SFH_REQUIRE(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0);
    SFH_REQUIRE(BCryptGetProperty(
        algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_size),
        sizeof(object_size), &result_size, 0) >= 0);
    std::vector<unsigned char> object(object_size);
    SFH_REQUIRE(BCryptCreateHash(
        algorithm, &hash, object.data(), static_cast<ULONG>(object.size()), nullptr, 0, 0) >= 0);
    SFH_REQUIRE(bytes.size() <= ULONG_MAX);
    SFH_REQUIRE(BCryptHashData(
        hash, reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())),
        static_cast<ULONG>(bytes.size()), 0) >= 0);
    SFH_REQUIRE(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0);
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return digest;
}

std::filesystem::path zlib_path() {
    return sfh::test::game_directory() / L"zlib1.dll";
}

std::vector<std::byte> compress(std::span<const std::byte> decoded) {
    using Compress2 = int(__cdecl*)(unsigned char*, unsigned long*, const unsigned char*,
                                    unsigned long, int);
    const auto path = zlib_path();
    HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    SFH_REQUIRE(module != nullptr);
    auto compress2 = reinterpret_cast<Compress2>(GetProcAddress(module, "compress2"));
    SFH_REQUIRE(compress2 != nullptr);
    std::vector<std::byte> packed(decoded.size() + decoded.size() / 1000U + 64U);
    auto packed_size = static_cast<unsigned long>(packed.size());
    SFH_REQUIRE(decoded.size() <= ULONG_MAX);
    const int result = compress2(
        reinterpret_cast<unsigned char*>(packed.data()), &packed_size,
        reinterpret_cast<const unsigned char*>(decoded.data()),
        static_cast<unsigned long>(decoded.size()), 9);
    FreeLibrary(module);
    SFH_REQUIRE(result == 0);
    packed.resize(packed_size);
    return packed;
}

ObbReplacement replacement(std::string name, std::vector<std::byte> packed,
                           std::span<const std::byte> decoded, bool compressed) {
    ObbReplacement value;
    value.entry_name = std::move(name);
    value.packed_sha256 = sha256(packed);
    value.packed_bytes = std::move(packed);
    value.decoded_size = static_cast<std::uint32_t>(decoded.size());
    value.decoded_sha256 = sha256(decoded);
    value.compressed = compressed;
    return value;
}

std::vector<std::byte> entry_bytes(const std::filesystem::path& path,
                                   const sfh::installer::ObbEntry& entry) {
    const auto archive = read_file(path);
    SFH_REQUIRE(static_cast<std::uint64_t>(entry.data_offset) + entry.packed_size <= archive.size());
    return {archive.begin() + entry.data_offset,
            archive.begin() + entry.data_offset + entry.packed_size};
}

bool wait_until_zlib_is_loaded(const std::atomic<bool>& finished) {
    const ULONGLONG deadline = GetTickCount64() + 10000;
    while (GetModuleHandleW(L"zlib1.dll") == nullptr) {
        if (finished.load() || GetTickCount64() >= deadline) {
            return false;
        }
        SwitchToThread();
    }
    return true;
}

}

SFH_TEST(obb_rebuild_copies_untouched_packed_bytes_exactly) {
    TempDirectory temp;
    const auto source = temp.file(L"source.obb");
    const auto rebuilt = temp.file(L"rebuilt.obb");
    const auto untouched = bytes_of("untouched-packed-payload");
    const auto old_replaced = bytes_of("old");
    const auto new_replaced = bytes_of("new localized bytes");
    write_file(source, make_archive({
        {"assets/untouched.bin", untouched, static_cast<std::uint32_t>(untouched.size())},
        {"locale/story.json", old_replaced, static_cast<std::uint32_t>(old_replaced.size())},
    }));
    const auto change = replacement("locale/story.json", new_replaced, new_replaced, false);

    const auto result = sfh::installer::rebuild_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&change, 1});
    SFH_REQUIRE(result.ok);
    SFH_REQUIRE(result.entries.size() == 2);
    const auto rebuilt_bytes = read_file(rebuilt);
    SFH_REQUIRE(result.output_size == rebuilt_bytes.size());
    SFH_REQUIRE(result.output_hash == sha256(rebuilt_bytes));
    SFH_REQUIRE(entry_bytes(rebuilt, result.entries[0]) == untouched);
    SFH_REQUIRE(sfh::installer::verify_rebuilt_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&change, 1}).ok);

    auto corrupt = read_file(rebuilt);
    corrupt[result.entries[0].data_offset] ^= std::byte{1};
    write_file(rebuilt, corrupt);
    SFH_REQUIRE(!sfh::installer::verify_rebuilt_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&change, 1}).ok);
}

SFH_TEST(obb_rebuild_replaces_compressed_and_uncompressed_entries) {
    TempDirectory temp;
    const auto source = temp.file(L"source.obb");
    const auto rebuilt = temp.file(L"rebuilt.obb");
    const auto old_compressed_decoded = bytes_of("old old old old old old old old old old old old");
    const auto old_compressed = compress(old_compressed_decoded);
    const auto old_plain = bytes_of("plain-old");
    write_file(source, make_archive({
        {"locale/compressed.json", old_compressed,
         static_cast<std::uint32_t>(old_compressed_decoded.size())},
        {"locale/plain.bin", old_plain, static_cast<std::uint32_t>(old_plain.size())},
    }));

    const auto new_compressed_decoded = bytes_of(
        "localized localized localized localized localized localized localized localized");
    const auto new_compressed = compress(new_compressed_decoded);
    const auto new_plain = bytes_of("plain-new-and-longer");
    std::array replacements{
        replacement("locale/compressed.json", new_compressed, new_compressed_decoded, true),
        replacement("locale/plain.bin", new_plain, new_plain, false),
    };

    const auto result = sfh::installer::rebuild_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), replacements);
    SFH_REQUIRE(result.ok);
    SFH_REQUIRE(result.entries.size() == replacements.size());
    SFH_REQUIRE(result.entries[0].packed_size != result.entries[0].original_size);
    SFH_REQUIRE(result.entries[0].original_size == replacements[0].decoded_size);
    SFH_REQUIRE(result.entries[1].packed_size == result.entries[1].original_size);
    SFH_REQUIRE(entry_bytes(rebuilt, result.entries[0]) == replacements[0].packed_bytes);
    SFH_REQUIRE(entry_bytes(rebuilt, result.entries[1]) == replacements[1].packed_bytes);
    SFH_REQUIRE(sfh::installer::verify_rebuilt_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), replacements).ok);

    auto wrong_decoded_hash = replacements;
    wrong_decoded_hash[0].decoded_sha256[0] ^= 1;
    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), temp.file(L"wrong-decoded-hash.obb").wstring(),
        zlib_path().wstring(), wrong_decoded_hash).ok);

    auto wrong_decoded_size = replacements;
    ++wrong_decoded_size[0].decoded_size;
    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), temp.file(L"wrong-decoded-size.obb").wstring(),
        zlib_path().wstring(), wrong_decoded_size).ok);

    auto corrupt_compressed = replacements;
    corrupt_compressed[0].packed_bytes[0] ^= std::byte{1};
    corrupt_compressed[0].packed_sha256 = sha256(corrupt_compressed[0].packed_bytes);
    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), temp.file(L"corrupt-compressed.obb").wstring(),
        zlib_path().wstring(), corrupt_compressed).ok);

    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), temp.file(L"relative-zlib.obb").wstring(),
        L"zlib1.dll", replacements).ok);
}

SFH_TEST(obb_rebuild_rejects_missing_duplicate_or_unsafe_replacements) {
    TempDirectory temp;
    const auto source = temp.file(L"source.obb");
    const auto rebuilt = temp.file(L"rebuilt.obb");
    const auto original = bytes_of("original");
    const auto changed = bytes_of("changed");
    write_file(source, make_archive({
        {"locale/story.json", original, static_cast<std::uint32_t>(original.size())},
    }));

    const auto missing = replacement("locale/missing.json", changed, changed, false);
    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&missing, 1}).ok);

    const auto valid = replacement("locale/story.json", changed, changed, false);
    const std::array duplicates{valid, valid};
    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), duplicates).ok);

    const auto unsafe = replacement("../locale/story.json", changed, changed, false);
    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&unsafe, 1}).ok);

    auto wrong_policy = valid;
    wrong_policy.compressed = true;
    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&wrong_policy, 1}).ok);

    auto wrong_hash = valid;
    wrong_hash.packed_sha256[0] ^= 1;
    SFH_REQUIRE(!sfh::installer::rebuild_obb(
        source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&wrong_hash, 1}).ok);
}

SFH_TEST(obb_inspection_rejects_truncated_overlapping_and_out_of_bounds_archives) {
    TempDirectory temp;
    const auto first = bytes_of("first-payload");
    const auto second = bytes_of("second-payload");
    const auto valid = make_archive({
        {"first.bin", first, static_cast<std::uint32_t>(first.size())},
        {"second.bin", second, static_cast<std::uint32_t>(second.size())},
    });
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

SFH_TEST(obb_rebuild_keeps_one_source_snapshot_during_replacement_validation) {
    TempDirectory temp;
    const auto source = temp.file(L"source.obb");
    const auto attacker = temp.file(L"attacker.obb");
    const auto parked = temp.file(L"parked.obb");
    const auto rebuilt = temp.file(L"rebuilt.obb");
    const auto original_untouched = bytes_of("original-untouched");
    const auto attacker_untouched = bytes_of("attacker-untouched");
    const auto old_decoded = bytes_of("old old old old old old old old old old old old");
    const auto old_packed = compress(old_decoded);
    write_file(source, make_archive({
        {"assets/untouched.bin", original_untouched,
         static_cast<std::uint32_t>(original_untouched.size())},
        {"locale/story.json", old_packed, static_cast<std::uint32_t>(old_decoded.size())},
    }));
    write_file(attacker, make_archive({
        {"assets/untouched.bin", attacker_untouched,
         static_cast<std::uint32_t>(attacker_untouched.size())},
        {"locale/story.json", old_packed, static_cast<std::uint32_t>(old_decoded.size())},
    }));

    std::vector<std::byte> decoded(64U * 1024U * 1024U, std::byte{'x'});
    const auto packed = compress(decoded);
    const auto change = replacement("locale/story.json", packed, decoded, true);
    SFH_REQUIRE(GetModuleHandleW(L"zlib1.dll") == nullptr);
    sfh::installer::ObbResult result;
    std::atomic<bool> finished{};
    std::thread worker([&] {
        result = sfh::installer::rebuild_obb(
            source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&change, 1});
        finished = true;
    });
    const bool observed = wait_until_zlib_is_loaded(finished);
    bool swapped = false;
    if (observed) {
        if (MoveFileExW(source.c_str(), parked.c_str(), MOVEFILE_WRITE_THROUGH)) {
            swapped = MoveFileExW(attacker.c_str(), source.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
            if (!swapped) {
                MoveFileExW(parked.c_str(), source.c_str(), MOVEFILE_WRITE_THROUGH);
            }
        }
    }
    worker.join();
    SFH_REQUIRE(observed);
    SFH_REQUIRE(result.ok);
    SFH_REQUIRE(entry_bytes(rebuilt, result.entries[0]) == original_untouched);
}

SFH_TEST(obb_rebuild_removes_stage_if_source_reopen_fails) {
    TempDirectory temp;
    const auto source = temp.file(L"source.obb");
    const auto parked = temp.file(L"parked.obb");
    const auto rebuilt = temp.file(L"rebuilt.obb");
    const auto untouched = bytes_of("untouched");
    const auto old_decoded = bytes_of("old old old old old old old old old old old old");
    const auto old_packed = compress(old_decoded);
    write_file(source, make_archive({
        {"assets/untouched.bin", untouched, static_cast<std::uint32_t>(untouched.size())},
        {"locale/story.json", old_packed, static_cast<std::uint32_t>(old_decoded.size())},
    }));

    std::vector<std::byte> decoded(64U * 1024U * 1024U, std::byte{'y'});
    const auto packed = compress(decoded);
    const auto change = replacement("locale/story.json", packed, decoded, true);
    SFH_REQUIRE(GetModuleHandleW(L"zlib1.dll") == nullptr);
    sfh::installer::ObbResult result;
    std::atomic<bool> finished{};
    std::thread worker([&] {
        result = sfh::installer::rebuild_obb(
            source.wstring(), rebuilt.wstring(), zlib_path().wstring(), {&change, 1});
        finished = true;
    });
    const bool observed = wait_until_zlib_is_loaded(finished);
    bool moved = false;
    if (observed) {
        moved = MoveFileExW(source.c_str(), parked.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    worker.join();
    SFH_REQUIRE(observed);
    if (moved) {
        SFH_REQUIRE(!result.ok);
        SFH_REQUIRE(!std::filesystem::exists(rebuilt));
    } else {
        SFH_REQUIRE(result.ok);
    }
}
