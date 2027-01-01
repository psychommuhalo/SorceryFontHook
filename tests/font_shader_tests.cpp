#include "sfh/font_shader.h"
#include "test_framework.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "native_test_paths.h"
#include <GL/gl.h>

namespace {
constexpr char native_vertex[] =
    "uniform mat3 transform; attribute vec2 pos; attribute vec2 texCoord; varying vec2 _texCoord;"
    "void main() { vec3 tpos = transform * vec3(pos, 1.0); gl_Position = vec4(tpos.xy, 0.0, 1.0);"
    " _texCoord = texCoord; }";
constexpr char native_fragment[] =
    "uniform vec4 color; varying vec2 _texCoord; uniform sampler2D tex; void main() {"
    " float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r;"
    " vec4 c = vec4(color.rgb, color.a * alpha); OUTPUT(c); }";

SFH_TEST(font_shader_replaces_only_the_native_monochrome_font_program) {
    const auto selected = sfh::distance_font_shader(native_vertex, native_fragment);
    SFH_REQUIRE(selected && selected->vertex && selected->fragment);
    SFH_REQUIRE(std::string_view(selected->fragment) != native_fragment);
    SFH_REQUIRE(!sfh::distance_font_shader(native_vertex, "uniform sampler2D rgbkTex; void main() {}"));
    SFH_REQUIRE(!sfh::distance_font_shader("unrelated vertex program", native_fragment));
    SFH_REQUIRE(!sfh::distance_font_shader("uniform mat3 transform;", native_fragment));
    SFH_REQUIRE(!sfh::distance_font_shader("_texCoord = texCoord;", native_fragment));
    SFH_REQUIRE(!sfh::distance_font_shader(native_vertex, "color.a * alpha"));
    SFH_REQUIRE(!sfh::distance_font_shader(native_vertex,
        "float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r;"));
}

template<class Function>
Function entry(HMODULE module, const char* name, decltype(&wglGetProcAddress) extension = nullptr) {
    auto address = GetProcAddress(module, name);
    if (!address && extension) address = std::bit_cast<FARPROC>(extension(name));
    const auto value = reinterpret_cast<std::uintptr_t>(address);
    SFH_REQUIRE(value > 3 && value != ~std::uintptr_t{});
    return std::bit_cast<Function>(address);
}

using Pixel = std::array<GLubyte, 4>;

void check_gpu(HMODULE gl, decltype(&wglGetProcAddress) extension = nullptr) {
    const bool angle = !extension;
#define GL(name) entry<decltype(&gl##name)>(gl, "gl" #name)
#define GL_EXT(name, result, ...) entry<result(APIENTRY*)(__VA_ARGS__)>(gl, "gl" #name, extension)
    const std::string_view renderer(reinterpret_cast<const char*>(GL(GetString)(GL_RENDERER)));
    for (const auto software : {"GDI Generic", "SwiftShader", "llvmpipe", "Microsoft Basic Render"}) {
        SFH_REQUIRE(renderer.find(software) == renderer.npos);
    }
    if (angle) SFH_REQUIRE(renderer.find("Direct3D11") != renderer.npos);

    const auto sources = sfh::distance_font_shader(native_vertex, native_fragment);
    SFH_REQUIRE(sources);
    const auto program = GL_EXT(CreateProgram, GLuint)();
    const auto check_status = [](GLuint object, GLenum status, auto query, auto info_log) {
        GLint success{};
        query(object, status, &success);
        char log[8192]{};
        info_log(object, sizeof(log), nullptr, log);
        if (*log) std::fprintf(stderr, "%s\n", log);
        SFH_REQUIRE(success);
        for (auto& c : log) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 'a' - 'A');
        }
        SFH_REQUIRE(std::string_view(log).find("warning") == std::string_view::npos);
    };
    const auto attach = [&](GLenum type, const char* prefix, const char* source) {
        const char* parts[]{prefix, source};
        const auto shader = GL_EXT(CreateShader, GLuint, GLenum)(type);
        GL_EXT(ShaderSource, void, GLuint, GLsizei, const char* const*, const GLint*)(
            shader, 2, parts, nullptr);
        GL_EXT(CompileShader, void, GLuint)(shader);
        check_status(shader, 0x8B81, GL_EXT(GetShaderiv, void, GLuint, GLenum, GLint*),
                     GL_EXT(GetShaderInfoLog, void, GLuint, GLsizei, GLsizei*, char*));
        GL_EXT(AttachShader, void, GLuint, GLuint)(program, shader);
    };
    attach(0x8B31, angle ? "#version 100\n" : "#version 150\n#define attribute in\n#define varying out\n",
           sources->vertex);
    constexpr auto es = "#version 100\n#define OUTPUT(c) gl_FragColor = c\n"
                        "#define TEXTURE_2D_BIAS(t, uv, bias) texture2D(t, uv, bias)\n";
    constexpr auto desktop = "#version 150\n#define varying in\n#define texture2D texture\n"
                             "out vec4 sfh_output;\n#define OUTPUT(c) sfh_output = c\n"
                             "#define TEXTURE_2D_BIAS(t, uv, bias) texture(t, uv, bias)\n";
    attach(0x8B30, angle ? es : desktop, sources->fragment);
    GL_EXT(LinkProgram, void, GLuint)(program);
    check_status(program, 0x8B82, GL_EXT(GetProgramiv, void, GLuint, GLenum, GLint*),
                 GL_EXT(GetProgramInfoLog, void, GLuint, GLsizei, GLsizei*, char*));
    GL_EXT(UseProgram, void, GLuint)(program);
    const auto uniform = GL_EXT(GetUniformLocation, GLint, GLuint, const char*);
    constexpr GLfloat identity[]{1, 0, 0, 0, 1, 0, 0, 0, 1};
    GL_EXT(UniformMatrix3fv, void, GLint, GLsizei, GLboolean, const GLfloat*)(
        uniform(program, "transform"), 1, GL_FALSE, identity);
    GL_EXT(Uniform1i, void, GLint, GLint)(uniform(program, "tex"), 0);
    const auto color = uniform(program, "color");

    // Each backend owns a fresh, unshared context and all objects created here.
    if (!angle) {
        GLuint vao{};
        GL_EXT(GenVertexArrays, void, GLsizei, GLuint*)(1, &vao);
        GL_EXT(BindVertexArray, void, GLuint)(vao);
    }
    GLuint buffer{};
    GL_EXT(GenBuffers, void, GLsizei, GLuint*)(1, &buffer);
    GL_EXT(BindBuffer, void, GLenum, GLuint)(0x8892, buffer);
    const auto attribute = [&](const char* name, size_t offset) {
        const auto index = GL_EXT(GetAttribLocation, GLint, GLuint, const char*)(program, name);
        SFH_REQUIRE(index >= 0);
        GL_EXT(EnableVertexAttribArray, void, GLuint)(index);
        GL_EXT(VertexAttribPointer, void, GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)(
            index, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<const void*>(offset));
    };
    attribute("pos", 0);
    attribute("texCoord", 2 * sizeof(float));

    GLuint target{}, atlas{}, framebuffer{};
    GL(GenTextures)(1, &target);
    GL(BindTexture)(GL_TEXTURE_2D, target);
    GL(TexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    GL_EXT(GenFramebuffers, void, GLsizei, GLuint*)(1, &framebuffer);
    GL_EXT(BindFramebuffer, void, GLenum, GLuint)(0x8D40, framebuffer);
    GL_EXT(FramebufferTexture2D, void, GLenum, GLenum, GLenum, GLuint, GLint)(
        0x8D40, 0x8CE0, GL_TEXTURE_2D, target, 0);
    SFH_REQUIRE(GL_EXT(CheckFramebufferStatus, GLenum, GLenum)(0x8D40) == 0x8CD5);
    GL(Viewport)(0, 0, 3, 3);
    GL(Disable)(GL_DITHER);
    GL(GenTextures)(1, &atlas);
    GL(BindTexture)(GL_TEXTURE_2D, atlas);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);

    const auto draw = [&](float u, float footprint, float alpha, Pixel expected, float ink = 1.f) {
        const float d = 1.5f * footprint / 2048;
        const float quad[]{-1, -1, u - d, .5f - d, 1, -1, u + d, .5f - d,
                           -1,  1, u - d, .5f + d, 1,  1, u + d, .5f + d};
        GL_EXT(BufferData, void, GLenum, std::ptrdiff_t, const void*, GLenum)(
            0x8892, sizeof(quad), quad, 0x88E0);
        GL_EXT(Uniform4f, void, GLint, float, float, float, float)(color, ink, ink, ink, alpha);
        GL(ClearColor)(1, 1, 1, 1);
        GL(Clear)(GL_COLOR_BUFFER_BIT);
        GL(DrawArrays)(GL_TRIANGLE_STRIP, 0, 4);
        Pixel pixel{};
        GL(ReadPixels)(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        SFH_REQUIRE(GL(GetError)() == GL_NO_ERROR);
        for (size_t i = 0; i < pixel.size(); ++i) {
            const int tolerance = expected[i] == 0 || expected[i] == 255 ? 0 : 2;
            SFH_REQUIRE(std::abs(pixel[i] - expected[i]) <= tolerance);
        }
    };
    const auto upload = [gl](Pixel sample) {
        GL(TexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, sample.data());
    };

    // One asymmetric sample distinguishes western red, corrected red, LCD RGB and gray alpha.
    upload({64, 192, 128, 96});
    draw(.25f, 1, 1, {255, 255, 255, 64});
    draw(1.25f, 1, 1, {255, 255, 255, 60});
    draw(1.25f, 1, 2, {0, 0, 0, 0});
    draw(1.25f, 1, 2.5f, {30, 98, 64, 98});
    draw(1.25f, 1, 4, {255, 255, 255, 0});
    draw(1.25f, 1, 4.5f, {255, 255, 255, 47});
    // Constant UVs keep interpolation from rounding the exact gutter boundary down.
    draw(2 - 5.f / 2048, 0, 3, {60, 196, 128, 196});
    draw(2 - 4.f / 2048, 0, 3, {0, 0, 0, 0});
    draw(3.25f, 1, 1, {255, 255, 255, 0});

    // Black ink on white: LCD preserves destination alpha, grayscale uses the fourth channel.
    GL(Enable)(GL_BLEND);
    GL_EXT(BlendColor, void, float, float, float, float)(0, 0, 0, 1);
    GL_EXT(BlendFuncSeparate, void, GLenum, GLenum, GLenum, GLenum)(
        0x8001, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);
    draw(1.25f, 1, 2.5f, {223, 155, 188, 255}, 0);
    GL(BlendFunc)(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    draw(1.25f, 1, 4.5f, {206, 206, 206, 215}, 0);
    GL(Disable)(GL_BLEND);
    upload({192, 128, 64, 96});
    draw(1.25f, 1, 3, {196, 128, 60, 196});

    // MTSDF: RGB median at native size, mixed distance at six texels, true distance at eight.
    upload({0, 255, 135, 128});
    draw(4.25f, 1, 1, {255, 255, 255, 191});
    upload({135, 0, 255, 128});
    draw(5.25f, 1, 1, {255, 255, 255, 191});
    upload({0, 255, 133, 122});
    draw(5.25f, 6, 1, {255, 255, 255, 132});
    upload({0, 0, 0, 204});
    draw(4.25f, 8, 1, {255, 255, 255, 210});
    upload({255, 255, 255, 0});
    draw(4.25f, 3, 1, {255, 255, 255, 0});

    // Shift a one-texel stem by half a pixel, then sample it with the rotated MTSDF grid.
    std::array<Pixel, 2048> stripe;
    stripe.fill({0, 255, 0, 128});
    stripe[128] = {255, 255, 255, 128};
    GL(TexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA, 2048, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, stripe.data());
    constexpr float center = 128.5f / 2048;
    draw(1 + center, 1, 1, {255, 255, 255, 255});
    draw(1 + center + .5f / 2048, 1, 1, {255, 255, 255, 128});
    draw(1 + center, 2, 1, {255, 255, 255, 128});
    draw(1 + center, 4, 1, {255, 255, 255, 60});
    draw(4 + center, 3, 1, {255, 255, 255, 106});
}
#undef GL_EXT
#undef GL

SFH_TEST(font_shader_gl32_gpu_readback) {
    static const auto gl = LoadLibraryExW(L"opengl32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    SFH_REQUIRE(gl);
#define WGL(name) entry<decltype(&wgl##name)>(gl, "wgl" #name)
    const auto previous_dc = WGL(GetCurrentDC)();
    const auto previous = WGL(GetCurrentContext)();
    const auto window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
    SFH_REQUIRE(window);
    const auto dc = GetDC(window);
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
    format.cColorBits = 32;
    format.cAlphaBits = 8;
    const auto index = ChoosePixelFormat(dc, &format);
    SFH_REQUIRE(index && SetPixelFormat(dc, index, &format));
    const auto bootstrap = WGL(CreateContext)(dc);
    SFH_REQUIRE(bootstrap && WGL(MakeCurrent)(dc, bootstrap));
    const auto extension = WGL(GetProcAddress);
    const auto create = entry<HGLRC(WINAPI*)(HDC, HGLRC, const int*)>(
        gl, "wglCreateContextAttribsARB", extension);
    constexpr int core32[]{0x2091, 3, 0x2092, 2, 0x9126, 1, 0};
    const auto context = create(dc, nullptr, core32);
    SFH_REQUIRE(context && WGL(MakeCurrent)(dc, context));
    SFH_REQUIRE(WGL(DeleteContext)(bootstrap));
    check_gpu(gl, extension);
    SFH_REQUIRE(WGL(MakeCurrent)(previous_dc, previous));
    SFH_REQUIRE(WGL(DeleteContext)(context));
    ReleaseDC(window, dc);
    DestroyWindow(window);
#undef WGL
}

SFH_TEST(font_shader_angle_gpu_readback) {
    constexpr auto name = L"SFH_H4_ANGLE_DIR";
    std::filesystem::path directory;
    if (const auto length = GetEnvironmentVariableW(name, nullptr, 0)) {
        std::wstring path(length, L'\0');
        const auto written = GetEnvironmentVariableW(name, path.data(), length);
        SFH_REQUIRE(written && written < length);
        directory = path.c_str();
    } else {
        const auto game = sfh::test::game_directory();
        if (exists(game / L"libEGL.dll") && exists(game / L"libGLESv2.dll")) directory = game;
    }
    const auto flags = directory.empty() ? LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32
                                         : LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    if (!directory.empty()) directory = absolute(directory);
    static const auto egl = LoadLibraryExW((directory / L"libEGL.dll").c_str(), nullptr, flags);
    if (!egl) {
        SFH_REQUIRE(directory.empty() && !GetEnvironmentVariableW(L"SFH_S2_COMPARISON_DIR", nullptr, 0));
        std::printf("SKIP font_shader ANGLE: set SFH_H4_ANGLE_DIR to the ANGLE DLL directory\n");
        return;
    }
    static const auto gl = LoadLibraryExW((directory / L"libGLESv2.dll").c_str(), nullptr, flags);
    SFH_REQUIRE(gl);
#define EGL(name, result, ...) entry<result(WINAPI*)(__VA_ARGS__)>(egl, "egl" #name)
    const auto platform = EGL(GetProcAddress, PROC, const char*)("eglGetPlatformDisplayEXT");
    constexpr int d3d11[]{0x3203, 0x3208, 0x3209, 0x320A, 0x3038};
    const auto display = platform
        ? std::bit_cast<void*(WINAPI*)(unsigned, void*, const int*)>(platform)(0x3202, nullptr, d3d11)
        : EGL(GetDisplay, void*, void*)(nullptr);
    SFH_REQUIRE(display && EGL(Initialize, unsigned, void*, int*, int*)(display, nullptr, nullptr));
    constexpr int rgba8[]{0x3033, 1, 0x3040, 4, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038};
    constexpr int pbuffer[]{0x3057, 1, 0x3056, 1, 0x3038};
    constexpr int es2[]{0x3098, 2, 0x3038};
    void* config{};
    int count{};
    const auto choose = EGL(ChooseConfig, unsigned, void*, const int*, void**, int, int*);
    SFH_REQUIRE(choose(display, rgba8, &config, 1, &count) && count == 1);
    const auto surface = EGL(CreatePbufferSurface, void*, void*, void*, const int*)(display, config, pbuffer);
    const auto create = EGL(CreateContext, void*, void*, void*, void*, const int*);
    const auto context = create(display, config, nullptr, es2);
    const auto make_current = EGL(MakeCurrent, unsigned, void*, void*, void*, void*);
    SFH_REQUIRE(surface && context && make_current(display, surface, surface, context));
    check_gpu(gl);
    SFH_REQUIRE(make_current(display, nullptr, nullptr, nullptr));
    SFH_REQUIRE(EGL(DestroyContext, unsigned, void*, void*)(display, context));
    SFH_REQUIRE(EGL(DestroySurface, unsigned, void*, void*)(display, surface));
    SFH_REQUIRE(EGL(Terminate, unsigned, void*)(display));
#undef EGL
}
} // namespace
