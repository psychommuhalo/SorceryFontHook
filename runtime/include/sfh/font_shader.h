#pragma once
#include <optional>
#include <string_view>

namespace sfh {
struct FontShaderSources { const char* vertex; const char* fragment; };
// Match only the game's monochrome font shader; all other shaders pass through.
std::optional<FontShaderSources> distance_font_shader(
    std::string_view vertex, std::string_view fragment) noexcept;

struct LcdBlend {
    using BlendColor = void (__stdcall*)(float, float, float, float);
    using BlendFunc = void (__stdcall*)(unsigned, unsigned, unsigned, unsigned);
    bool enable(const float (&ink)[4]) noexcept;
    ~LcdBlend();

private:
    BlendColor set_color{};
    BlendFunc set_factors{};
    float previous[4]{};
    int src{}, dst{}, src_alpha{}, dst_alpha{};
};
}
