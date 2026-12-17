#pragma once

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace sfh {

inline constexpr std::string_view vector_font_section = "[vector_fonts]";
inline constexpr std::array<std::string_view, 9> vector_font_profiles = {
    "Baskerville", "Baskerville-Bold", "Baskerville-BoldItalic", "Baskerville-Italic",
    "Helvetica", "Helvetica-Bold", "Helvetica-Oblique", "Journal", "ShangriLaNF",
};

enum class VectorFontSource { bare, system, file };

struct VectorFontBinding {
    VectorFontSource source{VectorFontSource::bare};
    std::string value;
    std::uint32_t face_index{};
};

inline constexpr std::size_t vector_font_profile_index(std::string_view profile) noexcept {
    for (std::size_t index = 0; index < vector_font_profiles.size(); ++index) {
        if (vector_font_profiles[index] == profile) return index;
    }
    return vector_font_profiles.size();
}

inline std::optional<VectorFontBinding> parse_vector_font_binding(std::string_view text) {
    if (text.find_first_of("\r\n\0", 0, 3) != text.npos) return std::nullopt;
    const auto trim = [](std::string_view value) {
        const auto first = value.find_first_not_of(" \t");
        if (first == value.npos) return std::string_view{};
        return value.substr(first, value.find_last_not_of(" \t") - first + 1);
    };
    text = trim(text);
    VectorFontBinding binding;
    if (text.starts_with("system:")) {
        binding.source = VectorFontSource::system;
        text.remove_prefix(7);
    } else if (text.starts_with("file:")) {
        binding.source = VectorFontSource::file;
        text.remove_prefix(5);
    }
    if (const auto hash = text.rfind('#'); hash != text.npos) {
        const auto index = text.substr(hash + 1);
        if (index.empty()) return std::nullopt;
        const auto parsed = std::from_chars(index.data(), index.data() + index.size(), binding.face_index);
        if (parsed.ec != std::errc{} || parsed.ptr != index.data() + index.size()) return std::nullopt;
        text = text.substr(0, hash);
    }
    text = trim(text);
    if (text.empty()) return std::nullopt;
    binding.value = text;
    return binding;
}

}
