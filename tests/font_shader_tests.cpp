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

SFH_TEST(font_shader_decodes_dynamic_red_plane_and_keeps_static_rgb) {
    const auto selected = sfh::distance_font_shader("uniform mat3 transform; _texCoord = texCoord;",
        "float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r; color.a * alpha");
    SFH_REQUIRE(selected);
    const std::string_view output{selected->fragment};
    SFH_REQUIRE(output.find("if (_texCoord.x < 1.0)") != output.npos);
    SFH_REQUIRE(output.find("float distanceValue = distances.r;") != output.npos);
    SFH_REQUIRE(output.find("plane == 2.0) distanceValue = distances.g;") != output.npos);
    SFH_REQUIRE(output.find("plane == 3.0) distanceValue = distances.b;") != output.npos);
    SFH_REQUIRE(output.find("dynamicPage = plane == 4.0;") != output.npos);
    SFH_REQUIRE(output.find("_texCoord.y < 1.0 ? 0.5 : (dynamicPage ? 0.4255 : 0.44)") != output.npos);
    SFH_REQUIRE(output.find("dynamicPage ? 2048.0 : 4096.0") != output.npos);
    SFH_REQUIRE(output.find("dynamicPage ? 6.0 : 8.0") != output.npos);
}
