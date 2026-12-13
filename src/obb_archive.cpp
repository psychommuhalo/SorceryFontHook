#include "sfh/obb_archive.h"

#define WIN32_LEAN_AND_MEAN
#include "sfh/win32_handle.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <unordered_set>
#include <string>
#include <utility>
#include <vector>

namespace sfh::installer {
namespace {

constexpr std::uint32_t header_size = 16;
constexpr std::uint32_t table_stride = 20;
constexpr std::uint32_t maximum_entry_count = 1'000'000;
constexpr std::uint32_t maximum_name_size = 32767;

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

std::uint32_t read_u32(const std::byte* bytes) noexcept {
    return std::to_integer<std::uint32_t>(bytes[0]) |
        (std::to_integer<std::uint32_t>(bytes[1]) << 8) |
        (std::to_integer<std::uint32_t>(bytes[2]) << 16) |
        (std::to_integer<std::uint32_t>(bytes[3]) << 24);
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
    std::unordered_set<std::string_view> names;
    names.reserve(entry_count);
    std::vector<std::byte> table(static_cast<std::size_t>(entry_count) * table_stride);
    if (!read_exact(file, parsed.table_offset, table.data(), table.size())) {
        error = L"OBB table is truncated";
        return false;
    }
    std::uint32_t names_begin = parsed.table_offset;
    std::uint32_t names_end = 0;
    for (std::uint32_t index = 0; index < entry_count; ++index) {
        const auto* bytes = table.data() + static_cast<std::size_t>(index) * table_stride;
        DiskRecord record{
            read_u32(bytes), read_u32(bytes + 4), read_u32(bytes + 8),
            read_u32(bytes + 12), read_u32(bytes + 16),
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
        names_begin = (std::min)(names_begin, record.name_offset);
        names_end = (std::max)(names_end, static_cast<std::uint32_t>(name_range.end));
        occupied.push_back(name_range);
        if (record.packed_size != 0) {
            occupied.push_back(data_range);
        }
        parsed.entries.push_back({{}, record.name_offset, record.name_size,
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
    std::vector<char> name_bytes;
    if (names_end > names_begin && names_end - names_begin <= 4U * 1024U * 1024U) {
        name_bytes.resize(names_end - names_begin);
        if (!read_exact(file, names_begin, name_bytes.data(), name_bytes.size())) {
            error = L"OBB name region is truncated";
            return false;
        }
    }
    for (auto& entry : parsed.entries) {
        if (!name_bytes.empty()) {
            entry.name.assign(name_bytes.data() + (entry.name_offset - names_begin), entry.name_size);
        } else {
            entry.name.resize(entry.name_size);
            if (!read_exact(file, entry.name_offset, entry.name.data(), entry.name.size())) {
                error = L"OBB entry name is truncated";
                return false;
            }
        }
        if (!is_safe_name(entry.name)) {
            error = L"OBB entry name is invalid or unsafe";
            return false;
        }
        if (!names.insert(entry.name).second) {
            error = L"OBB contains duplicate entry names";
            return false;
        }
    }
    return true;
}

}

ObbResult inspect_obb(const std::wstring& path) {
    try {
        if (!is_absolute_path(path)) return failure(L"OBB path must be absolute");
        UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) return failure(L"Cannot open OBB for reading");
        ParsedArchive parsed;
        std::wstring error;
        if (!parse_archive(file.get(), parsed, error)) return failure(std::move(error));
        return {true, {}, std::move(parsed.entries)};
    } catch (...) {
        return failure(L"OBB inspection failed while allocating bounded metadata");
    }
}

}
