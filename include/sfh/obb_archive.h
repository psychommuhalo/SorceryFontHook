#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace sfh::installer {

struct ObbEntry {
    std::string name;
    std::uint32_t name_offset{};
    std::uint32_t name_size{};
    std::uint32_t data_offset{};
    std::uint32_t packed_size{};
    std::uint32_t original_size{};
};

using Sha256 = std::array<unsigned char, 32>;

struct ObbReplacement {
    std::string entry_name;
    std::vector<std::byte> packed_bytes;
    Sha256 packed_sha256{};
    std::uint32_t decoded_size{};
    Sha256 decoded_sha256{};
    bool compressed{};
};

struct ObbResult {
    bool ok{};
    std::wstring error;
    std::vector<ObbEntry> entries;
    std::uint64_t output_size{};
    Sha256 output_hash{};
};

ObbResult inspect_obb(const std::wstring& path);
ObbResult rebuild_obb(const std::wstring& source,
                      const std::wstring& staged_output,
                      const std::wstring& zlib_path,
                      std::span<const ObbReplacement> replacements);
ObbResult verify_rebuilt_obb(const std::wstring& source,
                             const std::wstring& rebuilt,
                             const std::wstring& zlib_path,
                             std::span<const ObbReplacement> replacements);

}
