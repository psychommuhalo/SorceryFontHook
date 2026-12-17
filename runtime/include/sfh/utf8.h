#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sfh {
namespace detail {
inline bool scan_utf8(std::string_view input, std::vector<std::uint32_t>* codepoints,
                      bool bmp_only, std::wstring* error) {
    const auto fail = [error](const wchar_t* message) {
        if (error) *error = message;
        return false;
    };
    for (std::size_t index = 0; index < input.size();) {
        const auto first = static_cast<unsigned char>(input[index]);
        std::uint32_t value{};
        std::size_t count{};
        if (first <= 0x7fU) { value = first; count = 1; }
        else if (first >= 0xc2U && first <= 0xdfU) { value = first & 0x1fU; count = 2; }
        else if (first >= 0xe0U && first <= 0xefU) { value = first & 0x0fU; count = 3; }
        else if (first >= 0xf0U && first <= 0xf4U) { value = first & 0x07U; count = 4; }
        else return fail(L"invalid UTF-8 sequence");
        if (count > input.size() - index) return fail(L"truncated UTF-8 sequence");
        for (std::size_t offset = 1; offset < count; ++offset) {
            const auto byte = static_cast<unsigned char>(input[index + offset]);
            if ((byte & 0xc0U) != 0x80U) return fail(L"invalid UTF-8 continuation byte");
            value = (value << 6) | (byte & 0x3fU);
        }
        if ((count == 2 && value < 0x80U) || (count == 3 && value < 0x800U) ||
            (count == 4 && value < 0x10000U) || value > 0x10ffffU ||
            (value >= 0xd800U && value <= 0xdfffU) || (bmp_only && value > 0xffffU)) {
            return fail(bmp_only ? L"translation contains a non-BMP or surrogate character"
                                 : L"invalid Unicode scalar value");
        }
        if (codepoints) codepoints->push_back(value);
        index += count;
    }
    return true;
}
}

inline bool append_utf8(std::uint32_t codepoint, std::string& output) {
    if (codepoint > 0x10ffffU || (codepoint >= 0xd800U && codepoint <= 0xdfffU)) return false;
    if (codepoint <= 0x7fU) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ffU) {
        output.push_back(static_cast<char>(0xc0U | (codepoint >> 6)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else if (codepoint <= 0xffffU) {
        output.push_back(static_cast<char>(0xe0U | (codepoint >> 12)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else {
        output.push_back(static_cast<char>(0xf0U | (codepoint >> 18)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 12) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    }
    return true;
}

inline bool valid_utf8(std::string_view input) noexcept {
    return detail::scan_utf8(input, nullptr, false, nullptr);
}

inline bool decode_utf8(std::string_view input, std::vector<std::uint32_t>& codepoints,
                        bool bmp_only, std::wstring& error) {
    codepoints.clear();
    return detail::scan_utf8(input, &codepoints, bmp_only, &error);
}

bool zlib_decompress(std::span<const std::byte> input, std::span<std::byte> output,
                     void* module = nullptr) noexcept;
}
