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
float directwriteAlpha(float coverage, vec3 fgColor) {
    float luma = dot(fgColor, vec3(0.299, 0.587, 0.114));
    float darkText = 1.0 - smoothstep(0.30, 0.70, luma);
    // Fit the grayscale Direct2D response at gamma 1.8 and enhanced contrast 0.55.
    float contrast = mix(-0.002, 1.0, darkText);
    float alpha = coverage * (1.0 + contrast) / (1.0 + contrast * coverage);
    return floor(alpha * 255.0 + 0.5) / 255.0;
}
float mtsdfCoverage(vec2 uv, float screenRange, float contour, float trueDistanceWeight,
                    float opticalWeight) {
    vec4 s = texture2D(tex, uv);
    float median = max(min(s.r, s.g), min(max(s.r, s.g), s.b));
    float distanceValue = mix(median, s.a, trueDistanceWeight);
    float coverage = clamp((distanceValue - contour) * screenRange + 0.5, 0.0, 1.0);
    coverage += opticalWeight * coverage * (1.0 - coverage);
    // Keep saturated exterior texels transparent at the minimum screen range.
    return coverage * smoothstep(0.0, 0.125, s.a);
}
void main() {
    // Take derivatives before decoding the atlas plane or entering divergent branches.
    vec2 dx = dFdx(_texCoord);
    vec2 dy = dFdy(_texCoord);
    vec2 pxSize = vec2(length(vec2(dx.x, dy.x)), length(vec2(dx.y, dy.y))) * 2048.0;
    float footprint = max(pxSize.x, pxSize.y);
    // Empty glyphs at x=2 expand four texels to the left into the pixel atlas gutter.
    const float pixelPlaneEnd = 2.0 - 4.0 / 2048.0;
    float alpha = 0.0;
    if (_texCoord.x < 1.0) {
        alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r;
    } else if (_texCoord.x < pixelPlaneEnd) {
        // The aligned plane uses the base texture directly at a one-texel footprint.
        alpha = directwriteAlpha(texture2D(tex, fract(_texCoord)).r, color.rgb);
    } else if (_texCoord.x >= 4.0) {
        vec2 uv = fract(_texCoord);
        float screenRange = max(8.0 / max(footprint, 0.0001), 1.0);
        float contour = _texCoord.y < 1.0 ? 0.5 : 0.460;
        float trueDistanceWeight = smoothstep(4.0, 8.0, footprint);
        float opticalWeight = 0.06 * smoothstep(1.15, 2.5, footprint);
        if (footprint > 1.15) {
            vec2 offsetA = 0.125 * dx + 0.375 * dy;
            vec2 offsetB = 0.375 * dx - 0.125 * dy;
            alpha = 0.25 * (
                mtsdfCoverage(uv + offsetA, screenRange, contour, trueDistanceWeight, opticalWeight) +
                mtsdfCoverage(uv - offsetA, screenRange, contour, trueDistanceWeight, opticalWeight) +
                mtsdfCoverage(uv + offsetB, screenRange, contour, trueDistanceWeight, opticalWeight) +
                mtsdfCoverage(uv - offsetB, screenRange, contour, trueDistanceWeight, opticalWeight));
        } else {
            alpha = mtsdfCoverage(uv, screenRange, contour, trueDistanceWeight, opticalWeight);
        }
        alpha = directwriteAlpha(alpha, color.rgb);
    }
    vec4 c = vec4(color.rgb, color.a * alpha);
    // Match Direct2D's 8-bit premultiplied ink before straight-alpha blending.
    if (_texCoord.x >= 1.0 && c.a > 0.0 && color.a == 1.0) {
        c.rgb = floor(c.rgb * (255.0 * c.a) + 0.5) / (255.0 * c.a);
    }
    OUTPUT(c);
}
)glsl";
    return FontShaderSources{vertex_source, fragment_source};
}
}
