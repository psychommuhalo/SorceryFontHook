#include "sfh/obb_archive.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "sfh/native_archive_io.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfh::installer {
namespace {

constexpr std::uint32_t header_size = 16;
constexpr std::uint32_t table_stride = 20;
constexpr std::size_t copy_buffer_size = 1024U * 1024U;
constexpr std::uint32_t maximum_entry_count = 1'000'000;
constexpr std::uint32_t maximum_name_size = 32767;

class UniqueHandle {
public:
    explicit UniqueHandle(HANDLE value = INVALID_HANDLE_VALUE) noexcept : value_(value) {}
    ~UniqueHandle() {
        if (value_ != INVALID_HANDLE_VALUE) {
            CloseHandle(value_);
        }
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& other) noexcept : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)) {}
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            if (value_ != INVALID_HANDLE_VALUE) {
                CloseHandle(value_);
            }
            value_ = std::exchange(other.value_, INVALID_HANDLE_VALUE);
        }
        return *this;
    }
    HANDLE get() const noexcept { return value_; }
    bool valid() const noexcept { return value_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE value_;
};

struct DiskRecord {
    std::uint32_t name_offset{};
    std::uint32_t name_size{};
    std::uint32_t data_offset{};
    std::uint32_t packed_size{};
    std::uint32_t original_size{};
};

struct Range {
    std::uint64_t begin{};
    std::uint64_t end{};
};

struct ParsedArchive {
    std::uint32_t size{};
    std::uint32_t table_offset{};
    std::vector<ObbEntry> entries;
};

ObbResult failure(std::wstring message) {
    return {false, std::move(message), {}};
}

bool is_absolute_path(const std::wstring& path) {
    return !path.empty() && std::filesystem::path(path).is_absolute();
}

bool same_path(const std::wstring& left, const std::wstring& right) {
    std::error_code error;
    auto normalized_left = std::filesystem::weakly_canonical(left, error);
    if (error) {
        return false;
    }
    auto normalized_right = std::filesystem::weakly_canonical(right, error);
    if (error) {
        return false;
    }
    return _wcsicmp(normalized_left.c_str(), normalized_right.c_str()) == 0;
}

std::uint32_t read_u32(const std::byte* bytes) noexcept {
    return std::to_integer<std::uint32_t>(bytes[0]) |
        (std::to_integer<std::uint32_t>(bytes[1]) << 8) |
        (std::to_integer<std::uint32_t>(bytes[2]) << 16) |
        (std::to_integer<std::uint32_t>(bytes[3]) << 24);
}

void store_u32(std::byte* bytes, std::uint32_t value) noexcept {
    for (unsigned shift = 0; shift != 32; shift += 8) {
        bytes[shift / 8] = static_cast<std::byte>((value >> shift) & 0xffU);
    }
}

bool seek(HANDLE file, std::uint64_t offset) {
    if (offset > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())) {
        return false;
    }
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    return SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE;
}

bool read_exact(HANDLE file, std::uint64_t offset, void* destination, std::size_t size) {
    if (!seek(file, offset)) {
        return false;
    }
    auto* output = static_cast<unsigned char*>(destination);
    std::size_t remaining = size;
    while (remaining != 0) {
        const DWORD requested = static_cast<DWORD>((std::min<std::size_t>)(remaining, MAXDWORD));
        DWORD read = 0;
        if (!ReadFile(file, output, requested, &read, nullptr) || read == 0) {
            return false;
        }
        output += read;
        remaining -= read;
    }
    return true;
}

bool write_all(HANDLE file, const void* source, std::size_t size) {
    const auto* input = static_cast<const unsigned char*>(source);
    std::size_t remaining = size;
    while (remaining != 0) {
        const DWORD requested = static_cast<DWORD>((std::min<std::size_t>)(remaining, MAXDWORD));
        DWORD written = 0;
        if (!WriteFile(file, input, requested, &written, nullptr) || written == 0) {
            return false;
        }
        input += written;
        remaining -= written;
    }
    return true;
}

bool current_position(HANDLE file, std::uint64_t& position) {
    LARGE_INTEGER zero{};
    LARGE_INTEGER result{};
    if (!SetFilePointerEx(file, zero, &result, FILE_CURRENT) || result.QuadPart < 0) {
        return false;
    }
    position = static_cast<std::uint64_t>(result.QuadPart);
    return true;
}

bool align_16(HANDLE file) {
    std::uint64_t position = 0;
    if (!current_position(file, position)) {
        return false;
    }
    const auto padding = static_cast<std::size_t>((16U - position % 16U) % 16U);
    const std::array<std::byte, 16> zeroes{};
    return write_all(file, zeroes.data(), padding);
}

bool is_safe_name(const std::string& name) {
    if (name.empty() || name.size() > maximum_name_size || name.front() == '/' ||
        name.back() == '/') {
        return false;
    }
    const int wide_size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                                               static_cast<int>(name.size()), nullptr, 0);
    if (wide_size <= 0) {
        return false;
    }
    std::size_t segment_begin = 0;
    for (std::size_t index = 0; index <= name.size(); ++index) {
        if (index != name.size()) {
            const unsigned char value = static_cast<unsigned char>(name[index]);
            if (value < 0x20U || value == 0x7fU || name[index] == '\\' || name[index] == ':') {
                return false;
            }
        }
        if (index == name.size() || name[index] == '/') {
            const std::string_view segment{name.data() + segment_begin, index - segment_begin};
            if (segment.empty() || segment == "." || segment == "..") {
                return false;
            }
            segment_begin = index + 1;
        }
    }
    return true;
}

bool checked_range(std::uint32_t offset, std::uint32_t size, std::uint32_t limit,
                   Range& range) {
    range.begin = offset;
    range.end = static_cast<std::uint64_t>(offset) + size;
    return offset >= header_size && offset <= limit && range.end <= limit;
}

bool parse_archive(HANDLE file, ParsedArchive& parsed, std::wstring& error) {
    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(file, &file_size) || file_size.QuadPart < header_size ||
        static_cast<std::uint64_t>(file_size.QuadPart) > (std::numeric_limits<std::uint32_t>::max)()) {
        error = L"OBB size is invalid";
        return false;
    }
    std::array<std::byte, header_size> header{};
    if (!read_exact(file, 0, header.data(), header.size())) {
        error = L"OBB header is truncated";
        return false;
    }
    constexpr std::array<char, 8> magic{'A', 'P', '_', 'P', 'a', 'c', 'k', '!'};
    if (std::memcmp(header.data(), magic.data(), magic.size()) != 0) {
        error = L"OBB signature is invalid";
        return false;
    }
    parsed.size = read_u32(header.data() + 8);
    parsed.table_offset = read_u32(header.data() + 12);
    if (parsed.size != static_cast<std::uint32_t>(file_size.QuadPart)) {
        error = L"OBB declared size does not match the file";
        return false;
    }
    if (parsed.table_offset < header_size || parsed.table_offset > parsed.size ||
        (parsed.size - parsed.table_offset) % table_stride != 0) {
        error = L"OBB table bounds or stride are invalid";
        return false;
    }
    const std::uint32_t entry_count = (parsed.size - parsed.table_offset) / table_stride;
    if (entry_count > maximum_entry_count) {
        error = L"OBB entry count exceeds the bounded parser limit";
        return false;
    }

    parsed.entries.clear();
    parsed.entries.reserve(entry_count);
    std::vector<Range> occupied;
    occupied.reserve(static_cast<std::size_t>(entry_count) * 2U);
    std::set<std::string> names;
    std::array<std::byte, table_stride> record_bytes{};
    for (std::uint32_t index = 0; index < entry_count; ++index) {
        const std::uint64_t record_offset =
            static_cast<std::uint64_t>(parsed.table_offset) +
            static_cast<std::uint64_t>(index) * table_stride;
        if (!read_exact(file, record_offset, record_bytes.data(), record_bytes.size())) {
            error = L"OBB table is truncated";
            return false;
        }
        DiskRecord record{
            read_u32(record_bytes.data()),
            read_u32(record_bytes.data() + 4),
            read_u32(record_bytes.data() + 8),
            read_u32(record_bytes.data() + 12),
            read_u32(record_bytes.data() + 16),
        };
        if (record.name_size == 0 || record.name_size > maximum_name_size) {
            error = L"OBB entry name size is invalid";
            return false;
        }
        Range name_range{};
        Range data_range{};
        if (!checked_range(record.name_offset, record.name_size, parsed.table_offset, name_range) ||
            !checked_range(record.data_offset, record.packed_size, parsed.table_offset, data_range)) {
            error = L"OBB entry range is out of bounds";
            return false;
        }
        std::string name(record.name_size, '\0');
        if (!read_exact(file, record.name_offset, name.data(), name.size())) {
            error = L"OBB entry name is truncated";
            return false;
        }
        if (!is_safe_name(name)) {
            error = L"OBB entry name is invalid or unsafe";
            return false;
        }
        if (!names.insert(name).second) {
            error = L"OBB contains duplicate entry names";
            return false;
        }
        occupied.push_back(name_range);
        if (record.packed_size != 0) {
            occupied.push_back(data_range);
        }
        parsed.entries.push_back({std::move(name), record.name_offset, record.name_size,
                                  record.data_offset, record.packed_size, record.original_size});
    }
    std::sort(occupied.begin(), occupied.end(), [](const Range& left, const Range& right) {
        return left.begin < right.begin || (left.begin == right.begin && left.end < right.end);
    });
    for (std::size_t index = 1; index < occupied.size(); ++index) {
        if (occupied[index].begin < occupied[index - 1].end) {
            error = L"OBB entry name or data ranges overlap";
            return false;
        }
    }
    return true;
}

ObbResult open_parsed_path(const std::wstring& path, UniqueHandle& file, ParsedArchive& parsed) {
    if (!is_absolute_path(path)) {
        return failure(L"OBB path must be absolute");
    }
    file = UniqueHandle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file.valid()) {
        return failure(L"Cannot open OBB for reading");
    }
    std::wstring error;
    if (!parse_archive(file.get(), parsed, error)) {
        return failure(std::move(error));
    }
    return {true, {}, parsed.entries};
}

ObbResult parse_path(const std::wstring& path, ParsedArchive& parsed) {
    UniqueHandle file;
    return open_parsed_path(path, file, parsed);
}

bool verify_replacement_bytes(const ObbReplacement& replacement, const std::wstring& zlib_path,
                              ZlibApi& decoder, bool& decoder_loaded, std::wstring& error) {
    if (replacement.packed_bytes.size() > (std::numeric_limits<std::uint32_t>::max)()) {
        error = L"Replacement packed size exceeds the archive format";
        return false;
    }
    if (replacement.compressed ==
        (replacement.packed_bytes.size() == replacement.decoded_size)) {
        error = L"Replacement compression policy does not match its sizes";
        return false;
    }
    Sha256 packed_hash{};
    if (!sha256_bytes(replacement.packed_bytes, packed_hash) ||
        packed_hash != replacement.packed_sha256) {
        error = L"Replacement packed SHA-256 does not match";
        return false;
    }
    std::vector<std::byte> decoded;
    std::span<const std::byte> decoded_view;
    if (replacement.compressed) {
        if (!decoder_loaded) {
            if (!decoder.load(zlib_path, false, error)) {
                return false;
            }
            decoder_loaded = true;
        }
        if (!decoder.decompress(replacement.packed_bytes, replacement.decoded_size, decoded)) {
            error = L"Replacement cannot be decoded to its declared size";
            return false;
        }
        decoded_view = decoded;
    } else {
        if (replacement.packed_bytes.size() != replacement.decoded_size) {
            error = L"Uncompressed replacement size does not match";
            return false;
        }
        decoded_view = replacement.packed_bytes;
    }
    Sha256 decoded_hash{};
    if (!sha256_bytes(decoded_view, decoded_hash) || decoded_hash != replacement.decoded_sha256) {
        error = L"Replacement decoded SHA-256 does not match";
        return false;
    }
    return true;
}

bool validate_replacements(const ParsedArchive& source, const std::wstring& zlib_path,
                           std::span<const ObbReplacement> replacements,
                           std::unordered_map<std::string, const ObbReplacement*>& by_name,
                           std::wstring& error) {
    std::unordered_map<std::string, const ObbEntry*> source_by_name;
    source_by_name.reserve(source.entries.size());
    for (const auto& entry : source.entries) {
        source_by_name.emplace(entry.name, &entry);
    }
    by_name.clear();
    by_name.reserve(replacements.size());
    ZlibApi decoder;
    bool decoder_loaded = false;
    for (const auto& replacement : replacements) {
        if (!is_safe_name(replacement.entry_name)) {
            error = L"Replacement entry name is invalid or unsafe";
            return false;
        }
        if (!by_name.emplace(replacement.entry_name, &replacement).second) {
            error = L"Replacement entry name is duplicated";
            return false;
        }
        const auto source_entry = source_by_name.find(replacement.entry_name);
        if (source_entry == source_by_name.end()) {
            error = L"Replacement entry is missing from the source archive";
            return false;
        }
        const bool source_compressed =
            source_entry->second->packed_size != source_entry->second->original_size;
        if (source_compressed != replacement.compressed) {
            error = L"Replacement compression policy differs from the source entry";
            return false;
        }
        if (!verify_replacement_bytes(replacement, zlib_path, decoder, decoder_loaded, error)) {
            return false;
        }
    }
    return true;
}

bool copy_range(HANDLE source, HANDLE destination, std::uint32_t offset, std::uint32_t size,
                std::vector<std::byte>& buffer) {
    if (!seek(source, offset)) {
        return false;
    }
    std::uint32_t remaining = size;
    while (remaining != 0) {
        const DWORD requested = static_cast<DWORD>((std::min<std::size_t>)(remaining, buffer.size()));
        DWORD read = 0;
        if (!ReadFile(source, buffer.data(), requested, &read, nullptr) || read != requested ||
            !write_all(destination, buffer.data(), read)) {
            return false;
        }
        remaining -= read;
    }
    return true;
}

bool compare_ranges(HANDLE left, std::uint32_t left_offset, HANDLE right,
                    std::uint32_t right_offset, std::uint32_t size,
                    std::vector<std::byte>& left_buffer, std::vector<std::byte>& right_buffer) {
    if (!seek(left, left_offset) || !seek(right, right_offset)) {
        return false;
    }
    std::uint32_t remaining = size;
    while (remaining != 0) {
        const DWORD requested = static_cast<DWORD>((std::min<std::size_t>)(remaining, left_buffer.size()));
        DWORD left_read = 0;
        DWORD right_read = 0;
        if (!ReadFile(left, left_buffer.data(), requested, &left_read, nullptr) ||
            !ReadFile(right, right_buffer.data(), requested, &right_read, nullptr) ||
            left_read != requested || right_read != requested ||
            std::memcmp(left_buffer.data(), right_buffer.data(), requested) != 0) {
            return false;
        }
        remaining -= requested;
    }
    return true;
}

bool compare_range_to_bytes(HANDLE file, std::uint32_t offset,
                            std::span<const std::byte> expected,
                            std::vector<std::byte>& buffer) {
    if (!seek(file, offset)) {
        return false;
    }
    std::size_t compared = 0;
    while (compared != expected.size()) {
        const DWORD requested = static_cast<DWORD>((std::min)(
            expected.size() - compared, buffer.size()));
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), requested, &read, nullptr) || read != requested ||
            std::memcmp(buffer.data(), expected.data() + compared, requested) != 0) {
            return false;
        }
        compared += requested;
    }
    return true;
}

bool write_record(HANDLE file, const ObbEntry& entry) {
    std::array<std::byte, table_stride> bytes{};
    store_u32(bytes.data(), entry.name_offset);
    store_u32(bytes.data() + 4, entry.name_size);
    store_u32(bytes.data() + 8, entry.data_offset);
    store_u32(bytes.data() + 12, entry.packed_size);
    store_u32(bytes.data() + 16, entry.original_size);
    return write_all(file, bytes.data(), bytes.size());
}

}

ObbResult inspect_obb(const std::wstring& path) {
    try {
        ParsedArchive parsed;
        return parse_path(path, parsed);
    } catch (...) {
        return failure(L"OBB inspection failed while allocating bounded metadata");
    }
}

ObbResult rebuild_obb(const std::wstring& source, const std::wstring& staged_output,
                      const std::wstring& zlib_path,
                      std::span<const ObbReplacement> replacements) {
    bool staged_created = false;
    try {
        if (!is_absolute_path(source) || !is_absolute_path(staged_output) ||
            !is_absolute_path(zlib_path)) {
            return failure(L"Source, staged OBB, and zlib paths must be absolute");
        }
        if (same_path(source, staged_output)) {
            return failure(L"Source and staged OBB paths must differ");
        }
        UniqueHandle input;
        ParsedArchive parsed;
        auto source_result = open_parsed_path(source, input, parsed);
        if (!source_result.ok) {
            return source_result;
        }
        std::unordered_map<std::string, const ObbReplacement*> replacement_by_name;
        std::wstring validation_error;
        if (!validate_replacements(parsed, zlib_path, replacements, replacement_by_name,
                                   validation_error)) {
            return failure(std::move(validation_error));
        }

        UniqueHandle output(CreateFileW(staged_output.c_str(), GENERIC_WRITE, 0, nullptr,
                                        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!output.valid()) {
            return failure(L"Cannot create staged OBB");
        }
        staged_created = true;
        bool keep_output = false;
        const auto remove_partial = [&] {
            if (!keep_output) {
                output = UniqueHandle{};
                DeleteFileW(staged_output.c_str());
            }
        };
        std::array<std::byte, header_size> header{};
        constexpr std::array<char, 8> magic{'A', 'P', '_', 'P', 'a', 'c', 'k', '!'};
        std::memcpy(header.data(), magic.data(), magic.size());
        if (!write_all(output.get(), header.data(), header.size())) {
            remove_partial();
            return failure(L"Cannot write staged OBB header");
        }
        std::vector<ObbEntry> rebuilt_entries = parsed.entries;
        std::vector<std::byte> buffer(copy_buffer_size);
        for (auto& entry : rebuilt_entries) {
            std::uint64_t position = 0;
            if (!current_position(output.get(), position) ||
                position > (std::numeric_limits<std::uint32_t>::max)()) {
                remove_partial();
                return failure(L"Staged OBB data offset exceeds the archive format");
            }
            entry.data_offset = static_cast<std::uint32_t>(position);
            const auto replacement = replacement_by_name.find(entry.name);
            if (replacement == replacement_by_name.end()) {
                if (!copy_range(input.get(), output.get(),
                                parsed.entries[&entry - rebuilt_entries.data()].data_offset,
                                entry.packed_size, buffer)) {
                    remove_partial();
                    return failure(L"Cannot stream an untouched OBB payload");
                }
            } else {
                const auto& value = *replacement->second;
                entry.packed_size = static_cast<std::uint32_t>(value.packed_bytes.size());
                entry.original_size = value.decoded_size;
                if (!write_all(output.get(), value.packed_bytes.data(), value.packed_bytes.size())) {
                    remove_partial();
                    return failure(L"Cannot write a replacement OBB payload");
                }
            }
            if (!align_16(output.get())) {
                remove_partial();
                return failure(L"Cannot align a staged OBB payload");
            }
        }
        for (auto& entry : rebuilt_entries) {
            std::uint64_t position = 0;
            if (!current_position(output.get(), position) ||
                position > (std::numeric_limits<std::uint32_t>::max)()) {
                remove_partial();
                return failure(L"Staged OBB name offset exceeds the archive format");
            }
            entry.name_offset = static_cast<std::uint32_t>(position);
            entry.name_size = static_cast<std::uint32_t>(entry.name.size());
            if (!write_all(output.get(), entry.name.data(), entry.name.size())) {
                remove_partial();
                return failure(L"Cannot write staged OBB entry names");
            }
        }
        if (!align_16(output.get())) {
            remove_partial();
            return failure(L"Cannot align the staged OBB table");
        }
        std::uint64_t table_offset = 0;
        if (!current_position(output.get(), table_offset) ||
            table_offset > (std::numeric_limits<std::uint32_t>::max)()) {
            remove_partial();
            return failure(L"Staged OBB table offset exceeds the archive format");
        }
        for (const auto& entry : rebuilt_entries) {
            if (!write_record(output.get(), entry)) {
                remove_partial();
                return failure(L"Cannot write the staged OBB table");
            }
        }
        std::uint64_t final_size = 0;
        if (!current_position(output.get(), final_size) ||
            final_size > (std::numeric_limits<std::uint32_t>::max)()) {
            remove_partial();
            return failure(L"Staged OBB size exceeds the archive format");
        }
        store_u32(header.data() + 8, static_cast<std::uint32_t>(final_size));
        store_u32(header.data() + 12, static_cast<std::uint32_t>(table_offset));
        if (!seek(output.get(), 0) || !write_all(output.get(), header.data(), header.size()) ||
            !FlushFileBuffers(output.get())) {
            remove_partial();
            return failure(L"Cannot finalize and flush the staged OBB");
        }
        output = UniqueHandle{};
        keep_output = true;

        ParsedArchive verified;
        auto result = parse_path(staged_output, verified);
        if (!result.ok) {
            DeleteFileW(staged_output.c_str());
            return result;
        }
        return result;
    } catch (...) {
        if (staged_created) {
            DeleteFileW(staged_output.c_str());
        }
        return failure(L"OBB rebuild failed while allocating bounded buffers");
    }
}

ObbResult verify_rebuilt_obb(const std::wstring& source, const std::wstring& rebuilt,
                             const std::wstring& zlib_path,
                             std::span<const ObbReplacement> replacements) {
    try {
        if (!is_absolute_path(zlib_path)) {
            return failure(L"zlib path must be absolute");
        }
        UniqueHandle source_file;
        ParsedArchive source_archive;
        auto source_result = open_parsed_path(source, source_file, source_archive);
        if (!source_result.ok) {
            return source_result;
        }
        UniqueHandle rebuilt_file;
        ParsedArchive rebuilt_archive;
        auto rebuilt_result = open_parsed_path(rebuilt, rebuilt_file, rebuilt_archive);
        if (!rebuilt_result.ok) {
            return rebuilt_result;
        }
        if (source_archive.entries.size() != rebuilt_archive.entries.size()) {
            return failure(L"Rebuilt OBB entry count differs from the source");
        }
        std::unordered_map<std::string, const ObbReplacement*> replacement_by_name;
        std::wstring validation_error;
        if (!validate_replacements(source_archive, zlib_path, replacements,
                                   replacement_by_name, validation_error)) {
            return failure(std::move(validation_error));
        }
        std::vector<std::byte> source_buffer(copy_buffer_size);
        std::vector<std::byte> rebuilt_buffer(copy_buffer_size);
        for (std::size_t index = 0; index < source_archive.entries.size(); ++index) {
            const auto& original = source_archive.entries[index];
            const auto& actual = rebuilt_archive.entries[index];
            if (original.name != actual.name) {
                return failure(L"Rebuilt OBB entry order or set differs from the source");
            }
            const bool original_compressed = original.packed_size != original.original_size;
            const bool actual_compressed = actual.packed_size != actual.original_size;
            if (original_compressed != actual_compressed) {
                return failure(L"Rebuilt OBB compression policy differs from the source");
            }
            const auto replacement = replacement_by_name.find(original.name);
            if (replacement == replacement_by_name.end()) {
                if (original.packed_size != actual.packed_size ||
                    original.original_size != actual.original_size ||
                    !compare_ranges(source_file.get(), original.data_offset, rebuilt_file.get(),
                                    actual.data_offset, original.packed_size,
                                    source_buffer, rebuilt_buffer)) {
                    return failure(L"Untouched rebuilt OBB payload is not byte-identical");
                }
                continue;
            }
            const auto& expected = *replacement->second;
            if (actual.packed_size != expected.packed_bytes.size() ||
                actual.original_size != expected.decoded_size) {
                return failure(L"Rebuilt replacement sizes do not match the manifest");
            }
            if (!compare_range_to_bytes(rebuilt_file.get(), actual.data_offset,
                                        expected.packed_bytes, rebuilt_buffer)) {
                return failure(L"Rebuilt packed replacement bytes do not match the manifest");
            }
            Sha256 actual_packed_hash{};
            if (!sha256_range(rebuilt_file.get(), actual.data_offset, actual.packed_size,
                              actual_packed_hash) || actual_packed_hash != expected.packed_sha256) {
                return failure(L"Rebuilt packed replacement SHA-256 does not match");
            }
        }
        return {true, {}, rebuilt_archive.entries};
    } catch (...) {
        return failure(L"OBB verification failed while allocating bounded buffers");
    }
}

}
