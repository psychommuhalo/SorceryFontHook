#pragma once
#include <optional>
#include <string_view>

namespace sfh {
struct FontShaderSources { const char* vertex; const char* fragment; };
// Match only the game's monochrome font shader; all other shaders pass through.
std::optional<FontShaderSources> distance_font_shader(
    std::string_view vertex, std::string_view fragment) noexcept;
}
