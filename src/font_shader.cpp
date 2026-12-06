#include "sfh/font_shader.h"
namespace sfh {
std::optional<FontShaderSources> distance_font_shader(
    std::string_view vertex, std::string_view fragment) noexcept {
    if (vertex.find("uniform mat3 transform;") == vertex.npos ||
        vertex.find("_texCoord = texCoord;") == vertex.npos ||
        fragment.find("float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r;") == fragment.npos ||
        fragment.find("color.a * alpha") == fragment.npos) return std::nullopt;
    static constexpr char vertex_source[] = R"glsl(
#ifdef GL_ES
precision highp float;
#define SFH_HIGHP highp
#else
#define SFH_HIGHP
#endif
uniform mat3 transform;
attribute vec2 pos;
attribute vec2 texCoord;
varying SFH_HIGHP vec2 _texCoord;
void main() {
    vec3 tpos = transform * vec3(pos, 1.0);
    gl_Position = vec4(tpos.xy, 0.0, 1.0);
    _texCoord = texCoord;
}
)glsl";
    static constexpr char fragment_source[] = R"glsl(
#ifdef GL_ES
#extension GL_OES_standard_derivatives : enable
precision highp float;
#define SFH_HIGHP highp
#else
#define SFH_HIGHP
#endif
uniform vec4 color;
uniform sampler2D tex;
varying SFH_HIGHP vec2 _texCoord;
void main() {
    vec2 footprint = fwidth(_texCoord) * 4096.0;
    float alpha;
    if (_texCoord.x < 1.0) {
        alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r;
    } else {
        vec3 distances = texture2D(tex, fract(_texCoord)).rgb;
        float plane = floor(_texCoord.x) - 1.0;
        float distanceValue = plane < 0.5 ? distances.r : (plane < 1.5 ? distances.g : distances.b);
        float screenRange = 8.0 / max(max(footprint.x, footprint.y), 0.0001);
        alpha = clamp((distanceValue - 0.5) * screenRange + 0.5, 0.0, 1.0);
    }
    vec4 c = vec4(color.rgb, color.a * alpha);
    OUTPUT(c);
}
)glsl";
    return FontShaderSources{vertex_source, fragment_source};
}
}
