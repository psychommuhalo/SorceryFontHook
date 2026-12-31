#include "sfh/dynamic_font_atlas.h"
#include "sfh/font_shader.h"
#include "sfh/msdf_generator.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <GL/gl.h>
#include <d2d1.h>
#include <dwrite_2.h>
#include <wincodec.h>
#include <wrl/client.h>
#include "native_test_paths.h"

namespace {

sfh::FontShaderSources shader_sources() {
    const auto selected = sfh::distance_font_shader("uniform mat3 transform; _texCoord = texCoord;",
        "float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r; color.a * alpha");
    SFH_REQUIRE(selected);
    return *selected;
}

std::wstring environment(const wchar_t* name) {
    const auto length = GetEnvironmentVariableW(name, nullptr, 0);
    if (!length) return {};
    std::wstring value(length, L'\0');
    const auto written = GetEnvironmentVariableW(name, value.data(), length);
    SFH_REQUIRE(written && written < length);
    value.resize(written);
    return value;
}

template<class Function>
Function module_function(HMODULE module, const char* name) {
    const auto entry = GetProcAddress(module, name);
    SFH_REQUIRE(entry);
    return std::bit_cast<Function>(entry);
}

void pin_graphics_module(HMODULE module) {
    HMODULE pinned{};
    // DynamicFontAtlas caches these entry points for later contexts in the same test process.
    SFH_REQUIRE(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(module), &pinned));
}

// Context setup follows the native dynamic_font_atlas tests in this repository.
class OffscreenContext {
public:
    explicit OffscreenContext(bool angle) : angle_(angle) {
        if (angle) create_angle();
        else create_desktop();
    }

    ~OffscreenContext() {
        if (angle_) {
            if (display_) {
                egl_make_current_(display_, nullptr, nullptr, nullptr);
                if (egl_context_) egl_destroy_context_(display_, egl_context_);
                if (surface_) egl_destroy_surface_(display_, surface_);
                egl_terminate_(display_);
            }
        } else if (context_) {
            wgl_make_current_(previous_dc_, previous_context_);
            wgl_delete_context_(context_);
        }
        if (dc_) ReleaseDC(window_, dc_);
        if (window_) DestroyWindow(window_);
        if (graphics_) FreeLibrary(graphics_);
        if (egl_) FreeLibrary(egl_);
    }

    OffscreenContext(const OffscreenContext&) = delete;
    OffscreenContext& operator=(const OffscreenContext&) = delete;

    bool available() const { return angle_ ? egl_context_ != nullptr : context_ != nullptr; }
    bool angle() const { return angle_; }
    const char* name() const { return angle_ ? "angle" : "gl32"; }

    template<class Function>
    Function function(const char* name) const {
        auto entry = GetProcAddress(graphics_, name);
        if (!entry && !angle_) {
            const auto extension = wgl_get_proc_(name);
            const auto value = reinterpret_cast<std::uintptr_t>(extension);
            if (value > 3 && value != ~std::uintptr_t{}) entry = std::bit_cast<FARPROC>(extension);
        }
        SFH_REQUIRE(entry);
        return std::bit_cast<Function>(entry);
    }

private:
    void create_desktop() {
        graphics_ = LoadLibraryExW(L"opengl32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        SFH_REQUIRE(graphics_);
        pin_graphics_module(graphics_);
        wgl_make_current_ = module_function<decltype(wgl_make_current_)>(graphics_, "wglMakeCurrent");
        wgl_delete_context_ = module_function<decltype(wgl_delete_context_)>(graphics_, "wglDeleteContext");
        wgl_get_proc_ = module_function<decltype(wgl_get_proc_)>(graphics_, "wglGetProcAddress");
        previous_dc_ = module_function<HDC(WINAPI*)()>(graphics_, "wglGetCurrentDC")();
        previous_context_ = module_function<HGLRC(WINAPI*)()>(graphics_, "wglGetCurrentContext")();
        window_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
            0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
        SFH_REQUIRE(window_);
        dc_ = GetDC(window_);
        SFH_REQUIRE(dc_);
        PIXELFORMATDESCRIPTOR format{};
        format.nSize = sizeof(format);
        format.nVersion = 1;
        format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
        format.iPixelType = PFD_TYPE_RGBA;
        format.cColorBits = 32;
        format.cAlphaBits = 8;
        const auto index = ChoosePixelFormat(dc_, &format);
        SFH_REQUIRE(index && SetPixelFormat(dc_, index, &format));
        const auto bootstrap = module_function<HGLRC(WINAPI*)(HDC)>(graphics_, "wglCreateContext")(dc_);
        SFH_REQUIRE(bootstrap && wgl_make_current_(dc_, bootstrap));
        const auto create = function<HGLRC(WINAPI*)(HDC, HGLRC, const int*)>("wglCreateContextAttribsARB");
        // WGL_CONTEXT_MAJOR_VERSION_ARB, MINOR_VERSION_ARB, PROFILE_MASK_ARB, CORE_PROFILE_BIT_ARB.
        constexpr int attributes[]{0x2091, 3, 0x2092, 2, 0x9126, 1, 0};
        context_ = create(dc_, nullptr, attributes);
        SFH_REQUIRE(context_);
        SFH_REQUIRE(wgl_make_current_(dc_, context_) && wgl_delete_context_(bootstrap));
    }

    void create_angle() {
        const auto override_directory = environment(L"SFH_H4_ANGLE_DIR");
        auto directory = std::filesystem::path(override_directory);
        if (directory.empty()) {
            const auto game = sfh::test::game_directory();
            if (std::filesystem::exists(game / L"libEGL.dll") &&
                std::filesystem::exists(game / L"libGLESv2.dll")) directory = game;
        }
        const auto flags = directory.empty()
            ? LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32
            : LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
        const auto egl_path = directory.empty() ? std::filesystem::path(L"libEGL.dll")
            : std::filesystem::absolute(directory) / L"libEGL.dll";
        egl_ = LoadLibraryExW(egl_path.c_str(), nullptr, flags);
        if (!egl_) {
            SFH_REQUIRE(directory.empty());
            std::printf("SKIP font_shader ANGLE: set SFH_H4_ANGLE_DIR to the ANGLE DLL directory\n");
            return;
        }
        const auto gl_path = directory.empty() ? std::filesystem::path(L"libGLESv2.dll")
            : std::filesystem::absolute(directory) / L"libGLESv2.dll";
        graphics_ = LoadLibraryExW(gl_path.c_str(), nullptr, flags);
        SFH_REQUIRE(graphics_);
        pin_graphics_module(egl_);
        pin_graphics_module(graphics_);
        const auto get_display = module_function<void*(WINAPI*)(void*)>(egl_, "eglGetDisplay");
        const auto get_proc = module_function<PROC(WINAPI*)(const char*)>(egl_, "eglGetProcAddress");
        const auto get_platform_entry = get_proc("eglGetPlatformDisplayEXT");
        if (get_platform_entry) {
            const auto get_platform = std::bit_cast<void*(WINAPI*)(unsigned, void*, const int*)>(get_platform_entry);
            // Request ANGLE's D3D11 hardware device explicitly.
            constexpr int attributes[]{0x3203, 0x3208, 0x3209, 0x320A, 0x3038};
            display_ = get_platform(0x3202, nullptr, attributes);
        } else {
            display_ = get_display(nullptr);
        }
        const auto initialize = module_function<unsigned(WINAPI*)(void*, int*, int*)>(egl_, "eglInitialize");
        const auto choose = module_function<unsigned(WINAPI*)(void*, const int*, void**, int, int*)>(egl_, "eglChooseConfig");
        const auto create_surface = module_function<void*(WINAPI*)(void*, void*, const int*)>(egl_, "eglCreatePbufferSurface");
        const auto create_context = module_function<void*(WINAPI*)(void*, void*, void*, const int*)>(egl_, "eglCreateContext");
        egl_make_current_ = module_function<decltype(egl_make_current_)>(egl_, "eglMakeCurrent");
        egl_destroy_context_ = module_function<decltype(egl_destroy_context_)>(egl_, "eglDestroyContext");
        egl_destroy_surface_ = module_function<decltype(egl_destroy_surface_)>(egl_, "eglDestroySurface");
        egl_terminate_ = module_function<decltype(egl_terminate_)>(egl_, "eglTerminate");
        SFH_REQUIRE(display_ && initialize(display_, nullptr, nullptr));
        constexpr int config_attributes[]{0x3033, 1, 0x3040, 4,
            0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038};
        constexpr int surface_attributes[]{0x3057, 1, 0x3056, 1, 0x3038};
        constexpr int context_attributes[]{0x3098, 2, 0x3038};
        void* config{};
        int count{};
        SFH_REQUIRE(choose(display_, config_attributes, &config, 1, &count) && count == 1);
        surface_ = create_surface(display_, config, surface_attributes);
        egl_context_ = create_context(display_, config, nullptr, context_attributes);
        SFH_REQUIRE(surface_ && egl_context_ && egl_make_current_(display_, surface_, surface_, egl_context_));
    }

    bool angle_{};
    HMODULE graphics_{};
    HMODULE egl_{};
    HWND window_{};
    HDC dc_{};
    HDC previous_dc_{};
    HGLRC context_{};
    HGLRC previous_context_{};
    PROC(WINAPI* wgl_get_proc_)(LPCSTR){};
    BOOL(WINAPI* wgl_make_current_)(HDC, HGLRC){};
    BOOL(WINAPI* wgl_delete_context_)(HGLRC){};
    void* display_{};
    void* surface_{};
    void* egl_context_{};
    unsigned(WINAPI* egl_make_current_)(void*, void*, void*, void*){};
    unsigned(WINAPI* egl_destroy_context_)(void*, void*){};
    unsigned(WINAPI* egl_destroy_surface_)(void*, void*){};
    unsigned(WINAPI* egl_terminate_)(void*){};
};

// Both backends compile the replacement returned by distance_font_shader.
#define SFH_SHADER_GL_FUNCTIONS(X) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, char*)) \
    X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, ()) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei*, char*)) \
    X(void, DeleteProgram, (GLuint)) \
    X(void, UseProgram, (GLuint)) \
    X(GLint, GetUniformLocation, (GLuint, const char*)) \
    X(void, UniformMatrix3fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    X(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(GLint, GetAttribLocation, (GLuint, const char*)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) \
    X(void, GenBuffers, (GLsizei, GLuint*)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, std::ptrdiff_t, const void*, GLenum)) \
    X(void, DeleteBuffers, (GLsizei, const GLuint*)) \
    X(void, GenTextures, (GLsizei, GLuint*)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
    X(void, DeleteTextures, (GLsizei, const GLuint*)) \
    X(void, GenFramebuffers, (GLsizei, GLuint*)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, DeleteFramebuffers, (GLsizei, const GLuint*)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, Disable, (GLenum)) \
    X(void, Enable, (GLenum)) \
    X(void, BlendFunc, (GLenum, GLenum)) \
    X(void, BlendColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, Clear, (GLbitfield)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*)) \
    X(const GLubyte*, GetString, (GLenum)) \
    X(GLenum, GetError, ())

using Pixels = std::vector<std::uint8_t>;
constexpr int render_side = 256;

class ShaderRenderer {
public:
    explicit ShaderRenderer(const OffscreenContext& context) {
#define SFH_LOAD_SHADER_GL(result, name, arguments) name = context.function<decltype(name)>("gl" #name);
        SFH_SHADER_GL_FUNCTIONS(SFH_LOAD_SHADER_GL)
#undef SFH_LOAD_SHADER_GL
        const std::string renderer(reinterpret_cast<const char*>(GetString(GL_RENDERER)));
        std::printf("font_shader %s renderer=%s version=%s\n", context.name(), renderer.c_str(),
            reinterpret_cast<const char*>(GetString(GL_VERSION)));
        SFH_REQUIRE(renderer.find("GDI Generic") == renderer.npos);
        SFH_REQUIRE(renderer.find("SwiftShader") == renderer.npos);
        SFH_REQUIRE(renderer.find("llvmpipe") == renderer.npos);
        SFH_REQUIRE(renderer.find("Microsoft Basic Render") == renderer.npos);
        if (context.angle()) SFH_REQUIRE(renderer.find("Direct3D11") != renderer.npos);
        if (!context.angle()) {
            gen_vertex_arrays_ = context.function<decltype(gen_vertex_arrays_)>("glGenVertexArrays");
            bind_vertex_array_ = context.function<decltype(bind_vertex_array_)>("glBindVertexArray");
            delete_vertex_arrays_ = context.function<decltype(delete_vertex_arrays_)>("glDeleteVertexArrays");
            gen_vertex_arrays_(1, &vertex_array_);
            bind_vertex_array_(vertex_array_);
        }
        const auto sources = shader_sources();
        const auto vertex = compile(0x8B31, sources.vertex, context.angle());
        const auto fragment = compile(0x8B30, sources.fragment, context.angle());
        program_ = CreateProgram();
        AttachShader(program_, vertex);
        AttachShader(program_, fragment);
        LinkProgram(program_);
        GLint linked{};
        GetProgramiv(program_, 0x8B82, &linked);
        GLint log_length{};
        GetProgramiv(program_, 0x8B84, &log_length); // GL_INFO_LOG_LENGTH
        if (!linked || log_length > 1) {
            std::array<char, 8192> log{};
            GetProgramInfoLog(program_, static_cast<GLsizei>(log.size()), nullptr, log.data());
            std::fprintf(stderr, "%s\n", log.data());
            require_no_warnings(log.data());
        }
        SFH_REQUIRE(linked);
        DeleteShader(vertex);
        DeleteShader(fragment);
        UseProgram(program_);
        constexpr GLfloat identity[]{1, 0, 0, 0, 1, 0, 0, 0, 1};
        UniformMatrix3fv(GetUniformLocation(program_, "transform"), 1, GL_FALSE, identity);
        Uniform1i(GetUniformLocation(program_, "tex"), 0);
        set_color(0xffffff);
        GenBuffers(1, &vertices_);
        BindBuffer(0x8892, vertices_);
        const auto position = GetAttribLocation(program_, "pos");
        const auto coordinate = GetAttribLocation(program_, "texCoord");
        SFH_REQUIRE(position >= 0 && coordinate >= 0);
        EnableVertexAttribArray(static_cast<GLuint>(position));
        EnableVertexAttribArray(static_cast<GLuint>(coordinate));
        VertexAttribPointer(static_cast<GLuint>(position), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
        VertexAttribPointer(static_cast<GLuint>(coordinate), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
            reinterpret_cast<const void*>(2 * sizeof(float)));
        GenTextures(1, &target_);
        BindTexture(GL_TEXTURE_2D, target_);
        texture_parameters();
        TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, render_side, render_side, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        GenFramebuffers(1, &framebuffer_);
        BindFramebuffer(0x8D40, framebuffer_);
        FramebufferTexture2D(0x8D40, 0x8CE0, GL_TEXTURE_2D, target_, 0);
        SFH_REQUIRE(CheckFramebufferStatus(0x8D40) == 0x8CD5);
        GenTextures(1, &atlas_);
        BindTexture(GL_TEXTURE_2D, atlas_);
        texture_parameters();
        Disable(GL_BLEND);
        Disable(GL_DEPTH_TEST);
        Disable(GL_DITHER);
        PixelStorei(GL_PACK_ALIGNMENT, 1);
        PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        SFH_REQUIRE(GetError() == GL_NO_ERROR);
    }

    ~ShaderRenderer() {
        DeleteTextures(1, &atlas_);
        DeleteTextures(1, &target_);
        DeleteFramebuffers(1, &framebuffer_);
        DeleteBuffers(1, &vertices_);
        DeleteProgram(program_);
        if (vertex_array_) delete_vertex_arrays_(1, &vertex_array_);
    }

    void upload(int width, int height, const Pixels& rgba) {
        SFH_REQUIRE(rgba.size() == static_cast<size_t>(width) * height * 4);
        BindTexture(GL_TEXTURE_2D, atlas_);
        TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    }

    void bind_atlas(GLuint texture) {
        BindTexture(GL_TEXTURE_2D, texture);
    }

    void set_color(unsigned rgb, float alpha = 1.f) {
        const D2D1::ColorF color(rgb);
        Uniform4f(GetUniformLocation(program_, "color"), color.r, color.g, color.b, alpha);
    }

    Pixels draw_text(GLuint texture, int width, int height, const std::vector<float>& vertices,
                     unsigned fg, unsigned bg, float opacity = 1.f, float mode = 0.f) {
        BindTexture(GL_TEXTURE_2D, target_);
        TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        Viewport(0, 0, width, height);
        const D2D1::ColorF paper(bg);
        ClearColor(paper.r, paper.g, paper.b, 1);
        Clear(GL_COLOR_BUFFER_BIT);
        set_color(fg, opacity + mode);
        Enable(GL_BLEND);
        if (mode == 2.f) {
            const D2D1::ColorF ink(fg);
            BlendColor(ink.r, ink.g, ink.b, 1);
            BlendFuncSeparate(0x8001, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE); // GL_CONSTANT_COLOR
        } else {
            BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        BindTexture(GL_TEXTURE_2D, texture);
        BufferData(0x8892, vertices.size() * sizeof(float), vertices.data(), 0x88E0);
        DrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size() / 4));
        Disable(GL_BLEND);
        return readback(width, height);
    }

    Pixels draw(const std::array<float, 16>& vertices, int side = render_side) {
        Viewport(0, 0, side, side);
        ClearColor(0, 0, 0, 0);
        Clear(GL_COLOR_BUFFER_BIT);
        BufferData(0x8892, sizeof(vertices), vertices.data(), 0x88E0);
        DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        return readback(side, side);
    }

private:
    Pixels readback(int width, int height) {
        Pixels output(static_cast<size_t>(width) * height * 4);
        ReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, output.data());
        SFH_REQUIRE(GetError() == GL_NO_ERROR);
        const auto stride = static_cast<size_t>(width) * 4;
        for (int row = 0; row < height / 2; ++row) {
            auto first = output.begin() + row * stride;
            auto opposite = output.begin() + (height - row - 1) * stride;
            std::swap_ranges(first, first + stride, opposite);
        }
        return output;
    }

    static void require_no_warnings(std::string log) {
        for (auto& ch : log) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 'a' - 'A');
        }
        SFH_REQUIRE(log.find("warning") == log.npos);
    }

    GLuint compile(GLenum type, const char* source, bool angle) {
        const char* desktop_vertex = "#version 150\n#define attribute in\n#define varying out\n";
        const char* desktop_fragment = "#version 150\n#define varying in\n#define texture2D texture\n"
            "out vec4 sfh_output;\n#define OUTPUT(c) sfh_output = c\n"
            "#define TEXTURE_2D_BIAS(t, uv, bias) texture(t, uv, bias)\n";
        const char* es_vertex = "#version 100\n";
        const char* es_fragment = "#version 100\n#define OUTPUT(c) gl_FragColor = c\n"
            "#define TEXTURE_2D_BIAS(t, uv, bias) texture2D(t, uv, bias)\n";
        const char* prefix = angle ? (type == 0x8B31 ? es_vertex : es_fragment)
            : (type == 0x8B31 ? desktop_vertex : desktop_fragment);
        const char* parts[]{prefix, source};
        const auto shader = CreateShader(type);
        ShaderSource(shader, 2, parts, nullptr);
        CompileShader(shader);
        GLint compiled{};
        GetShaderiv(shader, 0x8B81, &compiled);
        GLint log_length{};
        GetShaderiv(shader, 0x8B84, &log_length); // GL_INFO_LOG_LENGTH
        if (!compiled || log_length > 1) {
            std::array<char, 8192> log{};
            GetShaderInfoLog(shader, static_cast<GLsizei>(log.size()), nullptr, log.data());
            std::fprintf(stderr, "%s\n", log.data());
            require_no_warnings(log.data());
        }
        SFH_REQUIRE(compiled);
        return shader;
    }

    void texture_parameters() {
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
    }

#define SFH_DECLARE_SHADER_GL(result, name, arguments) result(APIENTRY* name) arguments{};
    SFH_SHADER_GL_FUNCTIONS(SFH_DECLARE_SHADER_GL)
#undef SFH_DECLARE_SHADER_GL
    void(APIENTRY* gen_vertex_arrays_)(GLsizei, GLuint*){};
    void(APIENTRY* bind_vertex_array_)(GLuint){};
    void(APIENTRY* delete_vertex_arrays_)(GLsizei, const GLuint*){};
    GLuint program_{};
    GLuint vertices_{};
    GLuint vertex_array_{};
    GLuint framebuffer_{};
    GLuint target_{};
    GLuint atlas_{};
};

#undef SFH_SHADER_GL_FUNCTIONS

std::array<float, 16> affine_quad(float u, float v, float ux, float uy, float vx, float vy) {
    constexpr float side = 32;
    return {-1, 1, u, v, -1, -1, u + uy * side, v + vy * side,
        1, 1, u + ux * side, v + vx * side,
        1, -1, u + (ux + uy) * side, v + (vx + vy) * side};
}

float expected_alpha(float coverage, bool dark) {
    const float s = coverage + .16f * coverage * (1 - coverage) * (2 * coverage - 1);
    return dark ? s + .08f * s * (1.f - s) : s;
}

void check_constant(ShaderRenderer& renderer, const Pixels& sample, float u, float v,
                    float ux, float uy, float vx, float vy, float expected) {
    renderer.upload(1, 1, sample);
    const auto pixels = renderer.draw(affine_quad(u, v, ux / 2048, uy / 2048, vx / 2048, vy / 2048), 32);
    if (u >= 1) expected = expected_alpha(expected, false);
    const float tolerance = expected == 0 ? 0.0f : 2.0f;
    for (size_t i = 3; i < pixels.size(); i += 4) {
        SFH_REQUIRE(std::abs(float(pixels[i]) - 255 * expected) <= tolerance);
    }
}

void check_gpu_equations(ShaderRenderer& renderer) {
    Pixels ramp(512 * 4);
    for (int i = 0; i < 256; ++i) ramp[i * 4] = static_cast<uint8_t>(i);
    renderer.upload(512, 1, ramp);
    for (const bool dark : {true, false}) {
        renderer.set_color(dark ? 0x262422 : 0xffffff);
        const auto output = renderer.draw(affine_quad(1, .5f, 1.f / 64, 0, 0, 0));
        int previous = 0;
        for (int i = 0; i < 256; ++i) {
            const int alpha = output[i * 4 + 3];
            SFH_REQUIRE(alpha >= previous && alpha - previous <= 2);
            SFH_REQUIRE(std::abs(alpha - expected_alpha(i / 255.f, dark) * 255) <= 1);
            previous = alpha;
        }
        SFH_REQUIRE(previous == 255);
    }
    check_constant(renderer, {64, 255, 255, 255}, .2f, .2f, 1, 0, 0, 1, 64.0f / 255);
    check_constant(renderer, {96, 255, 255, 0}, 1.2f, .2f, 1, 0, 0, 1, 96.0f / 255);
    for (const float plane : {2 - 4.0f / 2048, 2.2f, 3.2f}) {
        check_constant(renderer, {255, 255, 255, 255}, plane, .2f, 1, 0, 0, 1, 0);
    }
    // Median must survive channel permutations and must differ from the red channel.
    check_constant(renderer, {0, 255, 153, 128}, 4.2f, .2f, 1, 0, 0, 1, 1);
    check_constant(renderer, {255, 0, 153, 128}, 5.2f, .2f, 1, 0, 0, 1, 1);
    const float edge = 135.0f / 255;
    const float coverage = (edge - .5f) * 8 + .5f;
    constexpr float diagonal = .70710678118f;
    check_constant(renderer, {0, 255, 135, 128}, 4.2f, .2f,
        diagonal, -diagonal, diagonal, diagonal, coverage);
    // Cross an encoded UV integer boundary while keeping a one-texel footprint.
    check_constant(renderer, {0, 255, 135, 128}, 5 - 16.0f / 2048, .2f, 1, 0, 0, 1, coverage);
    // At 20 to 28 physical pixels, preserve the RGB median when true distance disagrees.
    check_constant(renderer, {0, 255, 144, 64}, 4.2f, .2f, 48.0f / 20, 0, 0, 1, .729f);
    check_constant(renderer, {0, 255, 112, 204}, 4.2f, .2f, 48.0f / 28, 0, 0, 1, .220f);
    // At a footprint of six the RGB median and true distance average to 0.5.
    check_constant(renderer, {0, 255, 133, 122}, 4.2f, .2f, 6, 0, 0, .5f, .515f);
    check_constant(renderer, {0, 255, 153, 0}, 4.2f, .2f, 2.5f, 0, 0, 1, 0);
    check_constant(renderer, {255, 255, 255, 0}, 4.2f, .2f, 16, 0, 0, 16, 0);
    check_constant(renderer, {255, 255, 255, 0}, 4.2f, 1.2f, 8, 0, 0, 8, 0);
    check_constant(renderer, {255, 255, 255, 0}, 4.2f, 1.2f, 16, 0, 0, 16, 0);
    const float faint = 4.0f / 255;
    const float fade = faint / .125f;
    const float faint_bold = (faint + .06f * faint * (1 - faint)) *
        fade * fade * (3 - 2 * fade);
    check_constant(renderer, {255, 255, 255, 4}, 4.2f, 1.2f, 16, 0, 0, 16, faint_bold);
    check_constant(renderer, {0, 0, 0, 204}, 4.2f, .2f, 16, 0, 0, 16, .8096f);
    const float bold_edge = 115.0f / 255;
    check_constant(renderer, {0, 255, 115, 128}, 4.2f, .2f, 1, 0, 0, 1, (bold_edge - .5f) * 8 + .5f);
    check_constant(renderer, {0, 255, 115, 128}, 4.2f, 1.2f, 1, 0, 0, 1, (bold_edge - .5f) * 8 + .5f);
}

void check_motion_ink(ShaderRenderer& renderer) {
    // Move one opaque stem by half a pixel. Linear filtering splits its ink over two texels.
    Pixels stem(64 * 4);
    stem[16 * 4] = 255;
    renderer.upload(64, 1, stem);
    for (const bool dark : {true, false}) {
        renderer.set_color(dark ? 0x262422 : 0xffffff);
        const auto still = renderer.draw(affine_quad(1.f, .5f, 1.f / 64, 0, 0, 0), 32);
        const auto moving = renderer.draw(affine_quad(1.f + .5f / 64, .5f, 1.f / 64, 0, 0, 0), 32);
        int mass{};
        for (int x = 0; x < 32; ++x) {
            SFH_REQUIRE(still[4 * x + 3] == (x == 16 ? 255 : 0));
            const auto ink = moving[4 * x + 3];
            if (x != 15 && x != 16) SFH_REQUIRE(ink == 0);
            mass += ink;
        }
        SFH_REQUIRE(std::abs(mass - 255) <= (dark ? 12 : 3));
    }
}

void check_rotated_grid(ShaderRenderer& renderer) {
    constexpr int texture_width = 2048;
    constexpr int stripe = 128;
    Pixels atlas(texture_width * 4, 0);
    for (int i = 0; i < texture_width; ++i) {
        atlas[i * 4 + 1] = 255;
        atlas[i * 4 + 3] = 128;
    }
    atlas[stripe * 4 + 2] = 255;
    renderer.upload(texture_width, 1, atlas);
    const auto draw_stripe = [&](float footprint) {
        const float u = 4 + (stripe + .5f - 16.5f * footprint) / texture_width;
        const auto pixels = renderer.draw(affine_quad(u, .2f, footprint / texture_width, 0, 0, 0), 32);
        return pixels[(16 * 32 + 16) * 4 + 3];
    };
    SFH_REQUIRE(draw_stripe(1) == 255);
    // The four offsets are .375 and 1.125 texels from the stripe center.
    // Two samples have median .625 and the other two are fully outside.
    const float coverage = .5f + (.625f - .5f) * (8.0f / 3);
    const float rotated_grid_alpha = .5f * (coverage + .06f * coverage * (1 - coverage));
    SFH_REQUIRE(std::abs(float(draw_stripe(3)) - 255 * expected_alpha(rotated_grid_alpha, false)) <= 2);
}

using Microsoft::WRL::ComPtr;
constexpr int glyph_border = 6;
constexpr float source_em = sfh::DynamicFontAtlas::raster_em;
constexpr float baseline_x = 32;
constexpr float baseline_y = 176;
constexpr int atlas_side = sfh::DynamicFontAtlas::page_size;

std::filesystem::path reference_font() {
    auto path = std::filesystem::path(environment(L"SFH_H4_FONT_FILE"));
    if (path.empty()) {
        path = std::filesystem::path(__FILEW__).parent_path().parent_path()
            / L"config" / L"font-shared" / L"京華老宋体GB.ttf";
    }
    return path;
}

ComPtr<IDWriteFontFace> reference_face(IDWriteFactory& factory, bool bold = false) {
    const auto path = reference_font();
    ComPtr<IDWriteFontFile> file;
    SFH_REQUIRE(SUCCEEDED(factory.CreateFontFileReference(path.c_str(), nullptr, &file)));
    BOOL supported{};
    DWRITE_FONT_FILE_TYPE file_type{};
    DWRITE_FONT_FACE_TYPE face_type{};
    UINT32 faces{};
    SFH_REQUIRE(SUCCEEDED(file->Analyze(&supported, &file_type, &face_type, &faces)));
    SFH_REQUIRE(supported && faces);
    auto* files = file.Get();
    ComPtr<IDWriteFontFace> face;
    const auto style = bold ? DWRITE_FONT_SIMULATIONS_BOLD : DWRITE_FONT_SIMULATIONS_NONE;
    SFH_REQUIRE(SUCCEEDED(factory.CreateFontFace(face_type, 1, &files, 0, style, &face)));
    return face;
}

Pixels dwrite_reference(IDWriteFactory2& factory, IDWriteFontFace& face, UINT16 index,
                        float em, RECT& bounds, bool grid_fit = false) {
    const DWRITE_GLYPH_RUN run{&face, em, 1, &index, nullptr, nullptr, FALSE, 0};
    ComPtr<IDWriteGlyphRunAnalysis> analysis;
    SFH_REQUIRE(SUCCEEDED(factory.CreateGlyphRunAnalysis(&run, nullptr,
        DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL,
        grid_fit ? DWRITE_GRID_FIT_MODE_ENABLED : DWRITE_GRID_FIT_MODE_DISABLED,
        DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, baseline_x, baseline_y, &analysis)));
    constexpr auto texture = DWRITE_TEXTURE_ALIASED_1x1;
    SFH_REQUIRE(SUCCEEDED(analysis->GetAlphaTextureBounds(texture, &bounds)));
    SFH_REQUIRE(bounds.left >= 0 && bounds.top >= 0 && bounds.right <= render_side && bounds.bottom <= render_side);
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    SFH_REQUIRE(width > 0 && height > 0);
    Pixels coverage(static_cast<size_t>(width) * height);
    SFH_REQUIRE(SUCCEEDED(analysis->CreateAlphaTexture(texture, &bounds,
        coverage.data(), static_cast<UINT32>(coverage.size()))));
    Pixels rgba(static_cast<size_t>(render_side) * render_side * 4, 255);
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const auto target = (static_cast<size_t>(bounds.top + y) * render_side + bounds.left + x) * 4;
            rgba[target + 3] = coverage[static_cast<size_t>(y) * width + x];
        }
    }
    return rgba;
}

std::array<float, 16> glyph_quad(const sfh::MsdfBitmap& bitmap, float em, bool bold) {
    const float scale = em / source_em;
    const float left = 2 * (baseline_x + float(bitmap.left - glyph_border) * scale) / render_side - 1;
    const float top = 1 - 2 * (baseline_y + float(bitmap.top - glyph_border) * scale) / render_side;
    const float right = left + 2 * float(bitmap.width + 2 * glyph_border) * scale / render_side;
    const float bottom = top - 2 * float(bitmap.height + 2 * glyph_border) * scale / render_side;
    constexpr float u0 = 4 + 64.0f / 2048;
    const float v0 = (bold ? 1.0f : 0.0f) + 64.0f / 2048;
    const float u1 = u0 + float(bitmap.width + 2 * glyph_border) / 2048;
    const float v1 = v0 + float(bitmap.height + 2 * glyph_border) / 2048;
    return {left, top, u0, v0, left, bottom, u0, v1,
        right, top, u1, v0, right, bottom, u1, v1};
}

void export_comparison(const std::filesystem::path& path, const Pixels& native, const Pixels& shader) {
    // Top-down 32-bit BMP, with native DWrite on the left and shader readback on the right.
    constexpr int width = 2 * render_side;
    Pixels comparison(static_cast<size_t>(width) * render_side * 4, 255);
    for (int y = 0; y < render_side; ++y) {
        for (int x = 0; x < width; ++x) {
            const auto& source = x < render_side ? native : shader;
            const auto from = (static_cast<size_t>(y) * render_side + x % render_side) * 4;
            const auto to = (static_cast<size_t>(y) * width + x) * 4;
            const auto coverage = static_cast<std::uint8_t>(255 - source[from + 3]);
            comparison[to] = comparison[to + 1] = comparison[to + 2] = coverage;
        }
    }
    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    file.bfSize = file.bfOffBits + static_cast<DWORD>(comparison.size());
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = width;
    info.biHeight = -render_side;
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = static_cast<DWORD>(comparison.size());
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(&file), sizeof(file));
    output.write(reinterpret_cast<const char*>(&info), sizeof(info));
    output.write(reinterpret_cast<const char*>(comparison.data()), static_cast<std::streamsize>(comparison.size()));
    SFH_REQUIRE(output);
}

std::array<float, 16> pixel_glyph_quad(const sfh::Glyph& glyph, float uv_scale,
    float pen_x = baseline_x, float pen_y = baseline_y, float target_w = render_side, float target_h = render_side) {
    constexpr float engine_padding = 4;
    const float width = std::ceil((glyph.box_right - glyph.offset_x) * uv_scale) + 2 * engine_padding;
    const float height = std::ceil((glyph.box_bottom - glyph.offset_y) * uv_scale) + 2 * engine_padding;
    const float x = pen_x + std::round(glyph.offset_x * uv_scale) - engine_padding;
    const float y = pen_y + std::round(glyph.offset_y * uv_scale) - engine_padding;
    const float left = 2 * x / target_w - 1;
    const float right = 2 * (x + width) / target_w - 1;
    const float top = 1 - 2 * y / target_h;
    const float bottom = 1 - 2 * (y + height) / target_h;
    const float u0 = (glyph.texture_x - engine_padding) / atlas_side;
    const float v0 = (glyph.texture_y - engine_padding) / atlas_side;
    const float u1 = u0 + width / atlas_side;
    const float v1 = v0 + height / atlas_side;
    return {left, top, u0, v0, left, bottom, u0, v1,
        right, top, u1, v0, right, bottom, u1, v1};
}

void append_quad(std::vector<float>& vertices, const std::array<float, 16>& quad) {
    for (const int j : {0, 4, 8, 8, 4, 12})
        vertices.insert(vertices.end(), quad.begin() + j, quad.begin() + j + 4);
}

void check_reduced_text(ShaderRenderer& renderer, const sfh::MasterFont& western,
                        const Pixels& coverage, sfh::DynamicFontAtlasOptions options) {
    constexpr std::array<uint32_t, 6> text{U'你', U'停', U'了', U'藏', U'岩', U'石'};
    for (const float ratio : {.4265f / 1.875f, .603f / 1.404f, .7f, .9f}) {
        const float em = ratio < .3f ? 64.f : ratio < .5f ? 36.f : 29.f;
        options.bold = ratio < .5f;
        const auto atlas = sfh::DynamicFontAtlas::create(options, {western, coverage},
            em / western.header().units_per_em);
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        SFH_REQUIRE(atlas && atlas->resolve_run(text, glyphs) == 0);
        const auto texture = atlas->upload_page(0);
        SFH_REQUIRE(texture);
        const float uv = atlas->header().uv_scale;
        unsigned low = UINT_MAX, high = 0;
        for (int frame = 0; frame <= 16; ++frame) {
            std::vector<float> vertices;
            float x = 12.f;
            const float y = 38.f - frame / 16.f;
            for (const auto& entry : glyphs) {
                append_quad(vertices, pixel_glyph_quad(entry.glyph, uv, x / ratio, y / ratio,
                    192.f / ratio, 48.f / ratio));
                x += entry.glyph.x_advance * uv * ratio;
            }
            const auto pixels = renderer.draw_text(texture, 192, 48, vertices, 0x262422, 0xf4f2ea);
            unsigned ink = 0;
            for (size_t p = 0; p < pixels.size(); p += 4) ink += 244 - pixels[p];
            low = std::min(low, ink);
            high = std::max(high, ink);
        }
        std::printf("Reduced text scale=%.2f ink variation=%.2f%%\n", ratio, 100. * (high - low) / high);
        SFH_REQUIRE(low > 0 && high < 1.025 * low);
    }
}

void check_pixel_text_ink(ShaderRenderer& renderer, const sfh::MasterFont& western,
                          const Pixels& coverage, const sfh::DynamicFontAtlasOptions& options) {
    constexpr std::array<uint32_t, 4> text{U'一', U'丨', U'永', U'藏'};
    for (const float em : {15.f, 20.f, 24.f, 31.f, 32.f, 33.f, 36.f, 40.f, 48.f}) {
        const auto atlas = sfh::DynamicFontAtlas::create(options, {western, coverage},
            em / western.header().units_per_em);
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        SFH_REQUIRE(atlas && atlas->subpixel() == sfh::FontSubpixel::off);
        const auto page = atlas->resolve_run(text, glyphs);
        SFH_REQUIRE(page);
        const auto mask = atlas->copy_page_coverage(*page);
        const auto texture = atlas->upload_page(*page);
        SFH_REQUIRE(texture && mask && mask->size() == size_t(atlas_side) * atlas_side);
        const float uv = atlas->header().uv_scale;
        renderer.bind_atlas(texture);
        renderer.set_color(0x262422);
        for (size_t i = 0; i < text.size(); ++i) {
            const auto& glyph = glyphs[i].glyph;
            const int x = glyph.texture_x % atlas_side;
            const int y = glyph.texture_y;
            const int width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv));
            const int height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv));
            SFH_REQUIRE(glyph.codepoint == text[i] && glyph.texture_x / atlas_side == 1 &&
                        width > 0 && height > 0 && x + width <= atlas_side && y + height <= atlas_side);
            unsigned atlas_ink{};
            for (int row = y; row < y + height; ++row)
                for (int column = x; column < x + width; ++column)
                    atlas_ink += (*mask)[size_t(row) * atlas_side + column];
            SFH_REQUIRE(atlas_ink > 0);
            const auto pixels = renderer.draw(pixel_glyph_quad(glyph, uv));
            unsigned shader_ink{};
            for (size_t j = 3; j < pixels.size(); j += 4) shader_ink += pixels[j];
            const double ratio = double(shader_ink) / atlas_ink;
            std::printf("Shader %.0fpx U+%04X output/atlas ink=%.4f\n", em, text[i], ratio);
            SFH_REQUIRE(ratio >= .95 && ratio <= 1.08);
            if (i <= 1) {
                const int left = static_cast<int>(baseline_x + std::round(glyph.offset_x * uv));
                const int top = static_cast<int>(baseline_y + std::round(glyph.offset_y * uv));
                SFH_REQUIRE(left >= 0 && top >= 0 && left + width <= render_side && top + height <= render_side);
                const bool horizontal = i == 0;
                int gain{};
                for (int p = 0; p < (horizontal ? height : width); ++p) {
                    const int dx = horizontal ? width / 2 : p;
                    const int dy = horizontal ? p : height / 2;
                    gain += pixels[(size_t(top + dy) * render_side + left + dx) * 4 + 3] -
                            (*mask)[size_t(y + dy) * atlas_side + x + dx];
                }
                std::printf("Shader %.0fpx %s stroke thickness gain=%+.4fpx\n",
                            em, horizontal ? "horizontal" : "vertical", gain / 255.);
                SFH_REQUIRE(std::abs(gain) <= 20);
            }
        }
    }
}

void check_lcd_blending(ShaderRenderer& renderer, const sfh::MasterFont& western,
                        const Pixels& coverage, sfh::DynamicFontAtlasOptions options) {
    constexpr int side = render_side;
    constexpr std::array<uint32_t, 3> text{'A', 0x20, 0x6c38};
    for (auto order : {sfh::FontSubpixel::rgb, sfh::FontSubpixel::bgr}) {
        options.subpixel = order;
        const auto atlas = sfh::DynamicFontAtlas::create(options, {western, coverage},
            24.f / western.header().units_per_em);
        SFH_REQUIRE(atlas && atlas->subpixel() == order);
        std::array<sfh::DynamicAtlasGlyph, text.size()> glyphs{};
        const auto page = atlas->resolve_run(text, glyphs);
        SFH_REQUIRE(page);
        const auto rgba = atlas->copy_page_coverage(*page);
        SFH_REQUIRE(rgba && rgba->size() == size_t(atlas_side) * atlas_side * 4);
        const auto texture = atlas->upload_page(*page);
        SFH_REQUIRE(texture);
        const float uv = atlas->header().uv_scale;
        std::vector<float> vertices;
        Pixels masks(size_t(side) * side * 4);
        bool colored{};
        for (size_t i = 0; i < text.size(); ++i) {
            const auto& glyph = glyphs[i].glyph;
            const int pen = 32 + 64 * static_cast<int>(i);
            append_quad(vertices, pixel_glyph_quad(glyph, uv, static_cast<float>(pen)));
            if (glyph.codepoint == 0x20) continue;
            SFH_REQUIRE(glyph.texture_x / atlas_side == 1);
            const int left = pen + static_cast<int>(std::round(glyph.offset_x * uv));
            const int top = static_cast<int>(baseline_y + std::round(glyph.offset_y * uv));
            const int width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv));
            const int height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv));
            SFH_REQUIRE(width > 0 && height > 0 && left >= 0 && top >= 0 &&
                        left + width <= side && top + height <= side);
            for (int y = 0; y < height; ++y) {
                const size_t src = (size_t(glyph.texture_y + y) * atlas_side + glyph.texture_x % atlas_side) * 4;
                const size_t dst = (size_t(top + y) * side + left) * 4;
                SFH_REQUIRE(src + width * 4 <= rgba->size());
                std::copy_n(rgba->data() + src, width * 4, masks.data() + dst);
                for (int x = 0; x < width; ++x) {
                    const auto* m = masks.data() + dst + x * 4;
                    if (i == 0) SFH_REQUIRE(m[0] == 255 && m[1] == 255 && m[2] == 255 && m[3] == 255);
                    else colored |= m[0] != m[2];
                }
            }
        }
        SFH_REQUIRE(colored);
        for (const bool dark : {true, false}) {
            const unsigned fg = dark ? 0x262422 : 0xffffff;
            const unsigned bg = dark ? 0xf4f2ea : 0x1b4a9e;
            for (float mode : {2.f, 4.f}) {
                for (float opacity : {0.f, .5f, 1.f}) {
                    const auto pixels = renderer.draw_text(texture, side, side, vertices, fg, bg, opacity, mode);
                    for (size_t p = 0; p < pixels.size(); p += 4) {
                        if (mode == 2.f) SFH_REQUIRE(pixels[p + 3] == 255);
                        for (int ch = 0; ch < 3; ++ch) {
                            const int shift = 16 - 8 * ch;
                            const float ink = float((fg >> shift) & 255);
                            const float paper = float((bg >> shift) & 255);
                            const float mask = masks[p + (mode == 2.f ? ch : 3)] / 255.f;
                            const float a = opacity * expected_alpha(mask, dark);
                            SFH_REQUIRE(std::abs(pixels[p + ch] - (paper + a * (ink - paper))) <= 2);
                        }
                    }
                }
            }
        }
        renderer.bind_atlas(texture);
        renderer.set_color(0xffffff, 2.5f);
        const auto raw = renderer.draw(pixel_glyph_quad(glyphs.back().glyph, uv, 160.f));
        for (size_t p = 0; p < raw.size(); p += 4) {
            SFH_REQUIRE(raw[p + 3] == std::max({raw[p], raw[p + 1], raw[p + 2]}));
        }
        atlas->release_textures();
    }
}

void write_png(IWICImagingFactory& wic, IWICBitmapSource* bitmap, const std::filesystem::path& path) {
    ComPtr<IWICStream> stream;
    SFH_REQUIRE(SUCCEEDED(wic.CreateStream(&stream)));
    SFH_REQUIRE(SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)));
    ComPtr<IWICBitmapEncoder> encoder;
    SFH_REQUIRE(SUCCEEDED(wic.CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)));
    SFH_REQUIRE(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
    ComPtr<IWICBitmapFrameEncode> frame;
    SFH_REQUIRE(SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)));
    SFH_REQUIRE(SUCCEEDED(frame->Initialize(nullptr)));
    SFH_REQUIRE(SUCCEEDED(frame->WriteSource(bitmap, nullptr)));
    SFH_REQUIRE(SUCCEEDED(frame->Commit()));
    SFH_REQUIRE(SUCCEEDED(encoder->Commit()));
}

void write_triptych(IWICImagingFactory& wic, const std::filesystem::path& reference,
                    const std::filesystem::path& path, int width, int height,
                    const Pixels& gray, const Pixels& lcd) {
    ComPtr<IWICBitmapDecoder> decoder;
    SFH_REQUIRE(SUCCEEDED(wic.CreateDecoderFromFilename(reference.c_str(), nullptr, GENERIC_READ,
        WICDecodeMetadataCacheOnLoad, &decoder)));
    ComPtr<IWICBitmapFrameDecode> frame;
    SFH_REQUIRE(SUCCEEDED(decoder->GetFrame(0, &frame)));
    UINT columns{}, rows{};
    SFH_REQUIRE(SUCCEEDED(frame->GetSize(&columns, &rows)));
    SFH_REQUIRE(columns && columns % 2 == 0 && columns <= 8192 && rows == static_cast<UINT>(height));
    const int old_width = static_cast<int>(columns / 2);
    const int column = std::max(width, old_width);
    const UINT stride = 3 * column * 4;
    Pixels result(size_t(stride) * rows);
    // The right half of each original PNG is the R2 GPU readback. Keep all three origins aligned.
    ComPtr<IWICFormatConverter> source;
    SFH_REQUIRE(SUCCEEDED(wic.CreateFormatConverter(&source)));
    SFH_REQUIRE(SUCCEEDED(source->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)));
    const WICRect right{old_width, 0, old_width, height};
    SFH_REQUIRE(SUCCEEDED(source->CopyPixels(&right, stride, static_cast<UINT>(result.size()), result.data())));
    for (int y = 0; y < height; ++y) {
        auto* row = result.data() + y * stride;
        for (int x = old_width; x < 3 * column; ++x) std::memcpy(row + 4 * x, gray.data(), 4);
        const size_t offset = size_t(y) * width * 4;
        std::memcpy(row + column * 4, gray.data() + offset, width * 4);
        std::memcpy(row + column * 8, lcd.data() + offset, width * 4);
        for (int x = 0; x < 3 * column; ++x) row[4 * x + 3] = 255;
    }
    ComPtr<IWICBitmap> bitmap;
    SFH_REQUIRE(SUCCEEDED(wic.CreateBitmapFromMemory(column * 3, rows, GUID_WICPixelFormat32bppRGBA,
        stride, static_cast<UINT>(result.size()), result.data(), &bitmap)));
    write_png(wic, bitmap.Get(), path);
}

void export_samples(const std::filesystem::path& directory, const OffscreenContext& context,
                    ShaderRenderer& renderer, const sfh::MasterFont& western, const Pixels& coverage,
                    sfh::DynamicFontAtlasOptions options, IDWriteFactory2& factory, bool s2) {
    std::filesystem::create_directories(directory);
    const std::filesystem::path reference(environment(L"SFH_S2_R2_DIR"));
    if (s2) SFH_REQUIRE(std::filesystem::is_directory(reference) && !std::filesystem::equivalent(reference, directory));
    ComPtr<IWICImagingFactory> wic;
    SFH_REQUIRE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&wic))));
    ComPtr<ID2D1Factory> d2d;
    SFH_REQUIRE(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())));
    ComPtr<IDWriteRenderingParams2> params;
    SFH_REQUIRE(SUCCEEDED(factory.CreateCustomRenderingParams(1.8f, .55f, .55f, 0,
        DWRITE_PIXEL_GEOMETRY_FLAT, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
        DWRITE_GRID_FIT_MODE_ENABLED, &params)));
    constexpr std::array<std::wstring_view, 3> original_lines{
        L"你沉默地观察着他。这乞丐显然已经疯了，他",
        L"“他们藏在岩石里，大人。他们藏在岩石里。”",
        L"像囊永藏岩",
    };
    constexpr std::array<std::wstring_view, 3> s2_lines{
        L"你沉默地观察着他。这乞丐显然已经疯了",
        L"“他们藏在岩石里，大人。”",
        L"一三目永藏囊鬱龍像",
    };
    const auto& lines = s2 ? s2_lines : original_lines;
    std::vector<UINT32> text;
    for (const auto line : lines) text.insert(text.end(), line.begin(), line.end());
    for (const bool bold : {false, true}) {
        const auto face = reference_face(factory, bold);
        std::vector<UINT16> indices(text.size());
        SFH_REQUIRE(SUCCEEDED(face->GetGlyphIndices(text.data(), static_cast<UINT32>(text.size()), indices.data())));
        options.bold = bold;
        const auto base = sfh::DynamicFontAtlas::create(options, {western, coverage});
        SFH_REQUIRE(base);
        for (const int size : {16, 22, 24, 29, 36, 48, 64, 96, 128}) {
            if (s2 && (size == 36 || size > 48)) continue;
            const float em = static_cast<float>(size);
            const auto atlas = base->create_pixel_atlas(western, em / western.header().units_per_em);
            SFH_REQUIRE(atlas && atlas->uses_pixel_coverage());
            const float uv = atlas->header().uv_scale;
            std::vector<sfh::DynamicAtlasGlyph> glyphs(text.size());
            const auto page = atlas->resolve_run(text, glyphs);
            SFH_REQUIRE(page);
            const auto texture = atlas->upload_page(*page);
            SFH_REQUIRE(texture);
            // Give both renderers the same integer pen positions to compare ink independently of spacing.
            std::vector<float> advances;
            for (const auto& entry : glyphs) advances.push_back(std::round(entry.glyph.x_advance * uv));
            const int margin = size / 4;
            const int pitch = size + margin;
            const int height = 3 * pitch;
            int width = 0;
            size_t index = 0;
            for (const auto line : lines) {
                int length = 2 * margin;
                for (size_t i = 0; i < line.size(); ++i) length += static_cast<int>(advances[index++]);
                width = std::max(width, length);
            }
            const auto make_vertices = [&] {
                std::vector<float> result;
                size_t at = 0;
                float y = em;
                for (const auto line : lines) {
                    float x = static_cast<float>(margin);
                    for (size_t i = 0; i < line.size(); ++i, ++at) {
                        const auto& glyph = glyphs[at].glyph;
                        SFH_REQUIRE(std::round(glyph.x_advance * uv) == advances[at]);
                        append_quad(result, pixel_glyph_quad(glyph, uv, x, y,
                            static_cast<float>(width), static_cast<float>(height)));
                        x += advances[at];
                    }
                    y += pitch;
                }
                return result;
            };
            const auto vertices = make_vertices();
            std::unique_ptr<sfh::DynamicFontAtlas> rgb_atlas;
            GLuint rgb_texture{};
            std::vector<float> rgb_vertices;
            if (s2) {
                auto rgb_options = options;
                rgb_options.subpixel = sfh::FontSubpixel::rgb;
                rgb_atlas = sfh::DynamicFontAtlas::create(rgb_options, {western, coverage}, uv);
                SFH_REQUIRE(rgb_atlas && rgb_atlas->subpixel() == sfh::FontSubpixel::rgb);
                const auto rgb_page = rgb_atlas->resolve_run(text, glyphs);
                SFH_REQUIRE(rgb_page);
                rgb_texture = rgb_atlas->upload_page(*rgb_page);
                SFH_REQUIRE(rgb_texture);
                rgb_vertices = make_vertices();
            }
            for (const bool dark : {true, false}) {
                const unsigned fg = dark ? 0x262422 : 0xffffff;
                const unsigned bg = dark ? 0xf4f2ea : 0x1b4a9e;
                auto pixels = renderer.draw_text(texture, width, height, vertices, fg, bg);
                const auto path = directory / (std::string(context.name()) + (dark ? "-paper-" : "-blue-")
                    + (bold ? "bold-" : "regular-") + std::to_string(size) + ".png");
                if (s2) {
                    const auto lcd = renderer.draw_text(rgb_texture, width, height, rgb_vertices, fg, bg, 1.f, 2.f);
                    write_triptych(*wic.Get(), reference / path.filename(), path, width, height, pixels, lcd);
                    continue;
                }
                ComPtr<IWICBitmap> bitmap;
                SFH_REQUIRE(SUCCEEDED(wic->CreateBitmap(2 * width, height, GUID_WICPixelFormat32bppPBGRA,
                    WICBitmapCacheOnLoad, &bitmap)));
                ComPtr<ID2D1RenderTarget> target;
                const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
                SFH_REQUIRE(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bitmap.Get(), properties, &target)));
                target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                target->SetTextRenderingParams(params.Get());
                ComPtr<ID2D1SolidColorBrush> brush;
                SFH_REQUIRE(SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(fg), &brush)));
                target->BeginDraw();
                target->Clear(D2D1::ColorF(bg));
                index = 0;
                float y = em;
                for (const auto line : lines) {
                    const DWRITE_GLYPH_RUN run{face.Get(), em, static_cast<UINT32>(line.size()),
                        indices.data() + index, advances.data() + index, nullptr, FALSE, 0};
                    target->DrawGlyphRun({static_cast<float>(margin), y}, &run, brush.Get(), DWRITE_MEASURING_MODE_NATURAL);
                    index += line.size();
                    y += pitch;
                }
                SFH_REQUIRE(SUCCEEDED(target->EndDraw()));
                target.Reset();
                for (size_t i = 0; i < pixels.size(); i += 4) {
                    std::swap(pixels[i], pixels[i + 2]);
                    pixels[i + 3] = 255;
                }
                WICRect right{width, 0, width, height};
                ComPtr<IWICBitmapLock> lock;
                SFH_REQUIRE(SUCCEEDED(bitmap->Lock(&right, WICBitmapLockWrite, &lock)));
                UINT stride{}, bytes{};
                BYTE* data{};
                SFH_REQUIRE(SUCCEEDED(lock->GetStride(&stride)));
                SFH_REQUIRE(SUCCEEDED(lock->GetDataPointer(&bytes, &data)));
                const size_t row_bytes = static_cast<size_t>(width) * 4;
                SFH_REQUIRE(bytes >= (height - 1) * stride + row_bytes);
                for (int row = 0; row < height; ++row)
                    std::memcpy(data + row * stride, pixels.data() + row * row_bytes, row_bytes);
                lock.Reset();
                write_png(*wic.Get(), bitmap.Get(), path);
            }
        }
    }
}

void check_pixel_atlas(const OffscreenContext& context, ShaderRenderer& renderer) {
    // Match the test font's calibrated CJK em to a native game em of 1024 units.
    constexpr float calibration_em = 64;
    constexpr int western_side = 32;
    constexpr std::array<sfh::DiskGlyph, 3> western_glyphs{{
        {'A', 448, 64, -448, 320, -256, 5, 7, 0},
        {0x20, 256, 0, 0, 0, 0, 17, 27, 0},
        {0xa0, 256, 0, 0, 0, 0, 17, 27, 0},
    }};
    sfh::DiskHeader header{};
    std::memcpy(header.magic, "fontex02", 8);
    header.glyph_count = static_cast<uint16_t>(western_glyphs.size());
    header.line_height = 1024;
    header.baseline = 768;
    header.padding = 2;
    header.units_per_em = 1024;
    header.atlas_size = western_side;
    header.uv_scale = calibration_em / header.units_per_em;
    std::array<std::byte, sizeof(header) + sizeof(western_glyphs)> bytes{};
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + sizeof(header), western_glyphs.data(), sizeof(western_glyphs));
    const auto western = sfh::parse_font(bytes, {western_side, western_side});
    SFH_REQUIRE(western.ok());
    const Pixels western_coverage(western_side * western_side, 255);

    ComPtr<IDWriteFactory2> factory;
    SFH_REQUIRE(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf()))));
    const auto face = reference_face(*factory.Get());
    const std::filesystem::path export_directory(environment(L"SFH_H8_SHADER_EXPORT_DIR"));
    if (!export_directory.empty()) std::filesystem::create_directories(export_directory);

    sfh::DynamicFontAtlasOptions options;
    options.primary.file = reference_font();
    options.calibration = sfh::DynamicFontCalibration{calibration_em, 0};
    const auto base = sfh::DynamicFontAtlas::create(options, {*western.font, western_coverage});
    SFH_REQUIRE(base && !base->uses_pixel_coverage());

    constexpr std::array<std::uint32_t, 5> codepoints{0x6c38, 0x56ca, 0x50cf, 0x20, 0xa0};
    for (const int em : {20, 27}) {
        const float physical_uv_scale = static_cast<float>(em) / western.font->header().units_per_em;
        const auto atlas = base->create_pixel_atlas(*western.font, physical_uv_scale);
        SFH_REQUIRE(atlas && atlas->uses_pixel_coverage());
        const auto uv_scale = atlas->header().uv_scale;
        SFH_REQUIRE(uv_scale == physical_uv_scale);
        SFH_REQUIRE(uv_scale * atlas->header().units_per_em == static_cast<float>(em));
        std::array<sfh::DynamicAtlasGlyph, codepoints.size()> glyphs{};
        const auto page = atlas->resolve_run(codepoints, glyphs);
        SFH_REQUIRE(page);
        const auto coverage = atlas->copy_page_coverage(*page);
        SFH_REQUIRE(coverage && coverage->size() == size_t(atlas_side) * atlas_side);
        const auto texture = atlas->upload_page(*page);
        SFH_REQUIRE(texture);
        renderer.bind_atlas(texture);
        for (const auto& entry : glyphs) {
            const auto& glyph = entry.glyph;
            if (glyph.codepoint == 0x20 || glyph.codepoint == 0xa0) {
                SFH_REQUIRE(glyph.texture_x == sfh::DynamicFontAtlas::blank_texture_x);
                SFH_REQUIRE(glyph.texture_y == 0 && glyph.x_advance > 0);
                continue;
            }
            SFH_REQUIRE(glyph.texture_x / atlas_side == 1);
            const int atlas_x = glyph.texture_x % atlas_side;
            const int atlas_y = glyph.texture_y;
            UINT16 index{};
            SFH_REQUIRE(SUCCEEDED(face->GetGlyphIndices(&glyph.codepoint, 1, &index)) && index);
            RECT reference_bounds{};
            const auto native = dwrite_reference(*factory.Get(), *face.Get(), index, static_cast<float>(em),
                reference_bounds, true);
            renderer.set_color(0x262422);
            const auto shader = renderer.draw(pixel_glyph_quad(glyph, uv_scale));
            const int left = static_cast<int>(baseline_x + std::round(glyph.offset_x * uv_scale));
            const int top = static_cast<int>(baseline_y + std::round(glyph.offset_y * uv_scale));
            const int width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv_scale));
            const int height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv_scale));
            SFH_REQUIRE(std::abs(left - reference_bounds.left) <= 3 && std::abs(top - reference_bounds.top) <= 3);
            SFH_REQUIRE(atlas_x + width <= atlas_side && atlas_y + height <= atlas_side);
            unsigned native_ink{}, shader_ink{};
            for (int y = 0; y < render_side; ++y) {
                for (int x = 0; x < render_side; ++x) {
                    const auto output = shader[(size_t(y) * render_side + x) * 4 + 3];
                    native_ink += native[(size_t(y) * render_side + x) * 4 + 3];
                    const int dx = x - left;
                    const int dy = y - top;
                    if (dx < 0 || dy < 0 || dx >= width || dy >= height) {
                        SFH_REQUIRE(output == 0);
                        continue;
                    }
                    const auto expected = (*coverage)[size_t(atlas_y + dy) * atlas_side + atlas_x + dx];
                    SFH_REQUIRE(std::abs(output - 255 * expected_alpha(expected / 255.f, true)) <= 1);
                    SFH_REQUIRE((expected == 0) == (output == 0));
                    shader_ink += output;
                }
            }
            SFH_REQUIRE(native_ink && shader_ink > native_ink * .65 && shader_ink < native_ink * 1.8);
            std::printf("H8 %s U+%04X %dpx pixel_atlas_ink_ratio=%.4f\n",
                context.name(), glyph.codepoint, em, double(shader_ink) / native_ink);
            if (!export_directory.empty()) {
                std::array<char, 96> name{};
                std::snprintf(name.data(), name.size(), "h8-%s-u%04x-%dpx-dwrite_atlas.bmp",
                    context.name(), glyph.codepoint, em);
                export_comparison(export_directory / name.data(), native, shader);
            }
        }
        renderer.set_color(0xffffff);
        sfh::Glyph separator{};
        separator.codepoint = 0x200b;
        separator.texture_x = sfh::DynamicFontAtlas::blank_texture_x;
        // Sample a fully opaque texture through the quads, including their -4 UV expansion.
        renderer.upload(1, 1, {255, 255, 255, 255});
        for (const auto& glyph : {glyphs[3].glyph, glyphs[4].glyph, separator}) {
            const auto result = renderer.draw(pixel_glyph_quad(glyph, uv_scale));
            const auto center = (size_t(baseline_y) * render_side + size_t(baseline_x)) * 4;
            SFH_REQUIRE(result[center] == 255); // The shader ran inside the expanded quad.
            for (size_t i = 3; i < result.size(); i += 4) SFH_REQUIRE(result[i] == 0);
        }
    }
    check_lcd_blending(renderer, *western.font, western_coverage, options);
    check_pixel_text_ink(renderer, *western.font, western_coverage, options);
    check_reduced_text(renderer, *western.font, western_coverage, options);
    auto samples = environment(L"SFH_S2_COMPARISON_DIR");
    const bool s2 = !samples.empty();
    if (samples.empty()) samples = environment(L"SFH_R2_COMPARISON_DIR");
    if (samples.empty()) samples = environment(L"SFH_R1_COMPARISON_DIR");
    if (!samples.empty()) {
        const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SFH_REQUIRE(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE);
        export_samples(samples, context, renderer, *western.font, western_coverage, options, *factory.Get(), s2);
        if (SUCCEEDED(hr)) CoUninitialize();
    }
}

void check_reference(const OffscreenContext& context, ShaderRenderer& renderer) {
    ComPtr<IDWriteFactory2> factory;
    SFH_REQUIRE(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf()))));
    const auto face = reference_face(*factory.Get());
    const auto export_value = environment(L"SFH_H4_SHADER_EXPORT_DIR");
    const std::filesystem::path export_directory(export_value);
    if (!export_directory.empty()) std::filesystem::create_directories(export_directory);

    for (const UINT32 codepoint : {0x6C38u, 0x56CAu, 0x0041u}) {
        UINT16 index{};
        SFH_REQUIRE(SUCCEEDED(face->GetGlyphIndices(&codepoint, 1, &index)) && index);
        const auto bitmap = sfh::generate_msdf(*face.Get(), index, source_em, false, glyph_border, 8.0f);
        SFH_REQUIRE(bitmap && bitmap->width > 0 && bitmap->height > 0);
        const int width = bitmap->width + 2 * glyph_border;
        const int height = bitmap->height + 2 * glyph_border;
        SFH_REQUIRE(width + 64 < 2048 && height + 64 < 2048);
        SFH_REQUIRE(bitmap->rgba.size() == static_cast<size_t>(width) * height * 4);
        Pixels atlas(size_t{2048} * 2048 * 4, 0);
        for (int y = 0; y < height; ++y) {
            std::copy_n(bitmap->rgba.data() + static_cast<size_t>(y) * width * 4, size_t(width) * 4,
                atlas.data() + (size_t(y + 64) * 2048 + 64) * 4);
        }
        renderer.upload(2048, 2048, atlas);
        for (const int points : {12, 18, 28, 48, 96}) {
            const float em = float(points) * (96.0f / 72.0f);
            RECT bounds{};
            const auto native = dwrite_reference(*factory.Get(), *face.Get(), index, em, bounds);
            const auto shader = renderer.draw(glyph_quad(*bitmap, em, false));
            const auto bold = renderer.draw(glyph_quad(*bitmap, em, true));
            double native_mass{}, shader_mass{}, error{};
            unsigned background_max{};
            for (int y = 0; y < render_side; ++y) {
                for (int x = 0; x < render_side; ++x) {
                    const auto i = (static_cast<size_t>(y) * render_side + x) * 4 + 3;
                    native_mass += native[i];
                    shader_mass += shader[i];
                    error += std::abs(int(native[i]) - int(shader[i]));
                    SFH_REQUIRE(int(bold[i]) + 1 >= int(shader[i]));
                    if (x < bounds.left - 3 || x >= bounds.right + 3 ||
                        y < bounds.top - 3 || y >= bounds.bottom + 3) {
                        background_max = std::max(background_max, unsigned(bold[i]));
                    }
                }
            }
            SFH_REQUIRE(native_mass > 0 && shader_mass > 0);
            const double ink_ratio = shader_mass / native_mass;
            const double normalized_error = error / native_mass;
            std::printf("H4 %s U+%04X %dpt ink_ratio=%.4f relative_L1=%.4f bold_background=%u\n",
                context.name(), codepoint, points, ink_ratio, normalized_error, background_max);
            if (!export_directory.empty()) {
                std::array<char, 96> name{};
                std::snprintf(name.data(), name.size(), "h4-%s-u%04x-%dpt-dwrite_shader.bmp",
                    context.name(), codepoint, points);
                export_comparison(export_directory / name.data(), native, shader);
            }
            SFH_REQUIRE(ink_ratio > .65 && ink_ratio < 1.45);
            SFH_REQUIRE(normalized_error < .65);
            SFH_REQUIRE(background_max <= 2);
        }
    }
}

}

SFH_TEST(font_shader_replaces_only_the_native_monochrome_font_program) {
    const auto* vertex = "uniform mat3 transform; attribute vec2 pos; attribute vec2 texCoord; varying vec2 _texCoord; void main() { vec3 tpos = transform * vec3(pos, 1.0); gl_Position = vec4(tpos.xy, 0.0, 1.0); _texCoord = texCoord; }";
    const auto* fragment = "uniform vec4 color; varying vec2 _texCoord; uniform sampler2D tex; void main() { float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r; vec4 c = vec4(color.rgb, color.a * alpha); OUTPUT(c); }";
    const auto selected = sfh::distance_font_shader(vertex, fragment);
    SFH_REQUIRE(selected.has_value());
    SFH_REQUIRE(!sfh::distance_font_shader(vertex, "uniform sampler2D rgbkTex; void main() {}"));
    SFH_REQUIRE(!sfh::distance_font_shader("unrelated vertex program", fragment));
    const std::string_view output{selected->fragment};
    SFH_REQUIRE(output.find("TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r") != output.npos);
    SFH_REQUIRE(output.find("opacity * mask.r") != output.npos);
    SFH_REQUIRE(output.find("dFdx(_texCoord)") != output.npos);
    SFH_REQUIRE(output.find("dFdy(_texCoord)") != output.npos);
}

SFH_TEST(font_shader_decodes_western_pixel_blank_and_mtsdf_planes) {
    const std::string_view output{shader_sources().fragment};
    SFH_REQUIRE(output.find("if (_texCoord.x < 1.0)") != output.npos);
    SFH_REQUIRE(output.find("pixelPlaneEnd = 2.0 - 4.0 / 2048.0") != output.npos);
    SFH_REQUIRE(output.find("texture2D(tex, fract(_texCoord))") != output.npos);
    SFH_REQUIRE(output.find("else if (_texCoord.x >= 4.0)") != output.npos);
    SFH_REQUIRE(output.find("max(min(s.r, s.g), min(max(s.r, s.g), s.b))") != output.npos);
    SFH_REQUIRE(output.find("smoothstep(4.0, 8.0, footprint)") != output.npos);
    SFH_REQUIRE(output.find("if (footprint > 1.15)") != output.npos);
    SFH_REQUIRE(output.find("0.125 * dx + 0.375 * dy") != output.npos);
    SFH_REQUIRE(output.find("0.375 * dx - 0.125 * dy") != output.npos);
    SFH_REQUIRE(output.find("max(8.0 / max(footprint, 0.0001), 1.0)") != output.npos);
    SFH_REQUIRE(output.find("distanceValue - 0.5") != output.npos);
    SFH_REQUIRE(output.find("mactypeAlpha(") != output.npos);
    SFH_REQUIRE(output.find("smoothstep(0.0, 0.125, s.a)") != output.npos);
    SFH_REQUIRE(output.find("plane ==") == output.npos);
    SFH_REQUIRE(output.find("4096.0") == output.npos);
    SFH_REQUIRE(output.find("fwidth") == output.npos);
}

SFH_TEST(font_shader_gl32_gpu_readback) {
    const OffscreenContext context(false);
    SFH_REQUIRE(context.available());
    ShaderRenderer renderer(context);
    check_gpu_equations(renderer);
    check_motion_ink(renderer);
    check_rotated_grid(renderer);
    check_reference(context, renderer);
    check_pixel_atlas(context, renderer);
}

SFH_TEST(font_shader_angle_gpu_readback) {
    const OffscreenContext context(true);
    if (!context.available()) {
        SFH_REQUIRE(environment(L"SFH_S2_COMPARISON_DIR").empty());
        return;
    }
    ShaderRenderer renderer(context);
    check_gpu_equations(renderer);
    check_motion_ink(renderer);
    check_rotated_grid(renderer);
    check_reference(context, renderer);
    check_pixel_atlas(context, renderer);
}
