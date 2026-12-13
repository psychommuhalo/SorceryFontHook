#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace sfh::installer {

using Sha256 = std::array<unsigned char, 32>;

struct ObbEntry {
    std::string name;
    std::uint32_t name_offset{};
    std::uint32_t name_size{};
    std::uint32_t data_offset{};
    std::uint32_t packed_size{};
    std::uint32_t original_size{};
};

struct ObbResult {
    bool ok{};
    std::wstring error;
    std::vector<ObbEntry> entries;
};

ObbResult inspect_obb(const std::wstring& path);

}
