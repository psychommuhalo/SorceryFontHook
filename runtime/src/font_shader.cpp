#include "sfh/font_shader.h"
#include "sfh/runtime_util.h"
#include "sfh/dynamic_font_atlas.h"
#include <cstdio>

namespace sfh {
namespace {
struct BlendApi {
    using BlendColor = LcdBlend::BlendColor;
    using BlendFunc = LcdBlend::BlendFunc;
    using GetInteger = void (WINAPI*)(unsigned, int*);
    using GetFloat = void (WINAPI*)(unsigned, float*);
    void* context{};
    GetInteger get{};
    GetFloat floats{};
    BlendColor set_color{};
    BlendFunc set_factors{};

    bool bind(void* active) noexcept {
        if (!active) return false;
        if (active == context) return true;
        const auto desktop = GetModuleHandleW(L"opengl32.dll");
        using Current = HGLRC (WINAPI*)();
        const auto current = desktop ? std::bit_cast<Current>(GetProcAddress(desktop, "wglGetCurrentContext")) : nullptr;
        const bool wgl = current && current();
        const auto gl = wgl ? desktop : GetModuleHandleW(L"libGLESv2.dll");
        if (!gl) return false;
        using GetProc = PROC (WINAPI*)(const char*);
        const auto extension = wgl ? std::bit_cast<GetProc>(GetProcAddress(gl, "wglGetProcAddress")) : nullptr;
        const auto resolve = [&](const char* name) -> PROC {
            auto ptr = extension ? extension(name) : GetProcAddress(gl, name);
            const auto value = reinterpret_cast<uintptr_t>(ptr);
            return value <= 3 || value == UINTPTR_MAX ? nullptr : ptr;
        };
        context = nullptr;
        get = std::bit_cast<GetInteger>(GetProcAddress(gl, "glGetIntegerv"));
        floats = std::bit_cast<GetFloat>(GetProcAddress(gl, "glGetFloatv"));
        set_color = std::bit_cast<BlendColor>(resolve("glBlendColor"));
        set_factors = std::bit_cast<BlendFunc>(resolve("glBlendFuncSeparate"));
        if (!get || !floats || !set_color || !set_factors) return false;
        context = active;
        return true;
    }
};
}

bool LcdBlend::enable(const float (&ink)[4]) noexcept {
    thread_local BlendApi api;
    if (detail::running_under_wine() || !api.bind(DynamicFontAtlas::current_context())) return false;
    api.floats(0x8005, previous); // GL_BLEND_COLOR
    api.get(0x80c9, &src);
    api.get(0x80c8, &dst);
    api.get(0x80cb, &src_alpha);
    api.get(0x80ca, &dst_alpha);
    set_color = api.set_color;
    set_factors = api.set_factors;
    set_color(ink[0], ink[1], ink[2], 1.f);
    set_factors(0x8001, 0x0301, 0, 1); // CONSTANT_COLOR, ONE_MINUS_SRC_COLOR, ZERO, ONE
    return true;
}

LcdBlend::~LcdBlend() {
    if (!set_factors) return;
    set_factors(src, dst, src_alpha, dst_alpha);
    set_color(previous[0], previous[1], previous[2], previous[3]);
}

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
    using namespace shader_encoding;
    static constexpr char fragment_body[] = R"glsl(
uniform vec4 color;
uniform sampler2D tex;
varying SFH_HIGHP vec2 _texCoord;
vec3 mactypeAlpha(vec3 c, vec3 fgColor) {
    float luma = dot(fgColor, vec3(0.299, 0.587, 0.114));
    float darkText = 1.0 - smoothstep(0.30, 0.70, luma);
    // Keep a mild contrast curve and cap added dark-text coverage at 0.02.
    vec3 s = c + 0.16 * c * (1.0 - c) * (2.0 * c - 1.0);
    return s + (0.08 * darkText) * s * (1.0 - s);
}
float mtsdfCoverage(vec2 uv, float screenRange, float trueDistanceWeight,
                    float opticalWeight) {
    vec4 s = texture2D(tex, uv);
    float median = max(min(s.r, s.g), min(max(s.r, s.g), s.b));
    float distanceValue = mix(median, s.a, trueDistanceWeight);
    float coverage = clamp((distanceValue - 0.5) * screenRange + 0.5, 0.0, 1.0);
    coverage += opticalWeight * coverage * (1.0 - coverage);
    // Keep saturated exterior texels transparent at the minimum screen range.
    return coverage * smoothstep(0.0, 0.125, s.a);
}
void main() {
    // Take derivatives before decoding the atlas plane or entering divergent branches.
    vec2 dx = dFdx(_texCoord);
    vec2 dy = dFdy(_texCoord);
    vec2 pxSize = vec2(length(vec2(dx.x, dy.x)), length(vec2(dx.y, dy.y))) * atlasSize;
    float footprint = max(pxSize.x, pxSize.y);
    // Pixel runs encode the texture and blend mode above the normal opacity range.
    bool grayRGBA = color.a >= grayOffset;
    bool lcd = !grayRGBA && color.a >= lcdOffset;
    float opacity = color.a - (grayRGBA ? grayOffset : (lcd ? lcdOffset : 0.0));
    float alpha = 0.0;
    vec3 mask = vec3(0.0);
    if (_texCoord.x < pixelPlaneStart) {
        alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r;
        mask = vec3(alpha);
    } else if (_texCoord.x < pixelPlaneEnd) {
        vec4 texel;
        // A reduced page can cover several atlas texels per fragment. Integrate
        // the footprint before applying the ink curve, including during motion.
        if (footprint > 1.03 && min(pxSize.x, pxSize.y) > 0.0) {
            vec2 uv = fract(_texCoord);
            if (footprint > 2.5) {
                vec2 stepX = dx * min(0.25, 1.0 / footprint);
                vec2 stepY = dy * min(0.25, 1.0 / footprint);
                texel = vec4(0.0);
                for (int j = 0; j < 4; ++j) {
                    for (int i = 0; i < 4; ++i) {
                        vec2 offset = (float(i) - 1.5) * stepX + (float(j) - 1.5) * stepY;
                        texel += texture2D(tex, uv + offset);
                    }
                }
                texel *= 0.0625;
            } else {
                float radius = 0.25 * smoothstep(1.03, 1.65, footprint);
                vec2 a = (dx + dy) * radius;
                vec2 b = (dx - dy) * radius;
                texel = 0.25 * (texture2D(tex, uv + a) + texture2D(tex, uv - a) +
                                texture2D(tex, uv + b) + texture2D(tex, uv - b));
            }
        } else {
            texel = texture2D(tex, fract(_texCoord));
        }
        vec3 coverage = lcd ? texel.rgb : vec3(grayRGBA ? texel.a : texel.r);
        mask = mactypeAlpha(coverage, color.rgb);
    } else if (_texCoord.x >= msdfPlaneStart) {
        vec2 uv = fract(_texCoord);
        float screenRange = max(8.0 / max(footprint, 0.0001), 1.0);
        float trueDistanceWeight = smoothstep(4.0, 8.0, footprint);
        float opticalWeight = 0.06 * smoothstep(1.15, 2.5, footprint);
        if (footprint > 1.15) {
            vec2 offsetA = 0.125 * dx + 0.375 * dy;
            vec2 offsetB = 0.375 * dx - 0.125 * dy;
            alpha = 0.25 * (
                mtsdfCoverage(uv + offsetA, screenRange, trueDistanceWeight, opticalWeight) +
                mtsdfCoverage(uv - offsetA, screenRange, trueDistanceWeight, opticalWeight) +
                mtsdfCoverage(uv + offsetB, screenRange, trueDistanceWeight, opticalWeight) +
                mtsdfCoverage(uv - offsetB, screenRange, trueDistanceWeight, opticalWeight));
        } else {
            alpha = mtsdfCoverage(uv, screenRange, trueDistanceWeight, opticalWeight);
        }
        mask = mactypeAlpha(vec3(alpha), color.rgb);
    }
    // A blank on an LCD run must contribute zero to every source channel.
    vec4 c = lcd ? opacity * vec4(mask, max(mask.r, max(mask.g, mask.b)))
                 : vec4(color.rgb, opacity * mask.r);
    OUTPUT(c);
}
)glsl";
    static const char* const fragment_source = []() noexcept {
        static char buffer[sizeof(fragment_body) + 512]{};
        std::snprintf(buffer, sizeof(buffer), R"glsl(
#ifdef GL_ES
#extension GL_OES_standard_derivatives : enable
precision highp float;
#define SFH_HIGHP highp
#else
#define SFH_HIGHP
#endif
const float atlasSize = %.1f;
const float pixelPlaneStart = %.1f;
// Empty glyphs expand four texels to the left into the pixel atlas gutter.
const float pixelPlaneEnd = %.9f;
const float msdfPlaneStart = %.1f;
const float grayOffset = %.1f;
const float lcdOffset = %.1f;
)glsl" "%s",
            static_cast<double>(DynamicFontAtlas::page_size),
            static_cast<double>(kPixelPlaneStart),
            static_cast<double>(kPixelPlaneEnd),
            static_cast<double>(kMsdfPlaneStart),
            static_cast<double>(kGrayAlphaOffset),
            static_cast<double>(kLcdAlphaOffset),
            fragment_body);
        return buffer;
    }();
    return FontShaderSources{vertex_source, fragment_source};
}
}
