#include "sfh/font_shader.h"
#include "test_framework.h"
#include <string_view>

SFH_TEST(font_shader_replaces_only_the_native_monochrome_font_program) {
    const auto* vertex = "uniform mat3 transform; attribute vec2 pos; attribute vec2 texCoord; varying vec2 _texCoord; void main() { vec3 tpos = transform * vec3(pos, 1.0); gl_Position = vec4(tpos.xy, 0.0, 1.0); _texCoord = texCoord; }";
    const auto* fragment = "uniform vec4 color; varying vec2 _texCoord; uniform sampler2D tex; void main() { float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r; vec4 c = vec4(color.rgb, color.a * alpha); OUTPUT(c); }";
    const auto selected = sfh::distance_font_shader(vertex, fragment);
    SFH_REQUIRE(selected.has_value());
    SFH_REQUIRE(!sfh::distance_font_shader(vertex, "uniform sampler2D rgbkTex; void main() {}"));
    SFH_REQUIRE(!sfh::distance_font_shader("unrelated vertex program", fragment));
    const std::string_view output{selected->fragment};
    SFH_REQUIRE(output.find("TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r") != output.npos);
    SFH_REQUIRE(output.find("color.a * alpha") != output.npos);
    SFH_REQUIRE(output.find("fwidth") != output.npos);
}
