#include "sfh/dpi_window_hook.h"
#include "sfh/font_hooks.h"
#include "sfh/hook_slot.h"
#include "sfh/objc_objects.h"
#include "native_test_paths.h"
#include "test_objc_stub.h"

#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <fstream>
#include <semaphore>
#include <thread>
#include <vector>

namespace sfh {
extern thread_local ULONGLONG motion_test_time;
extern thread_local unsigned test_window_dpi;
}

namespace {
using namespace sfh;
using test::StubRuntime;

// Proxy registration is process-wide. Each child stages one set of game methods.
void child(const wchar_t* mode) {
    wchar_t executable[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    SFH_REQUIRE(length && length < MAX_PATH);
    std::wstring command = L"\"" + std::wstring(executable) + L"\" --filter font_hook_dynamic_runtime_child";
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_DYNAMIC_HOOK_CHILD", mode));
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        0, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"SFH_DYNAMIC_HOOK_CHILD", nullptr);
    SFH_REQUIRE(created && WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0);
    DWORD code{};
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &code));
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    SFH_REQUIRE(code == 0);
}

const auto config_dir = test::fixtures().parent_path().parent_path() / L"config";
Config settings(std::string_view mode) {
    const auto root = std::filesystem::path(L"out") / (L"sfh_font_" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(root / L"mods");
    std::filesystem::create_directories(root / L"fonts");
    const auto ini = root / L"mods/SorceryFontHook.ini";
    if (mode == "eager" || mode == "lazy") {
        std::filesystem::copy_file(config_dir / L"SorceryFontHook.release.ini", ini);
    } else {
        std::ofstream output(ini);
        output << "[general]\nfont_root=fonts\nmax_resource_bytes=1048576\n";
        if (mode == "locale" || mode == "lcd" || mode == "bold_italic") output << "font_scale=1.25\n";
        if (mode == "jis" || mode == "lcd") output << "typography_mode=strict\n";
        if (mode == "dpi_off") output << "high_dpi=off\n";
        if (mode == "lcd") output << "body_italic_style=italic\n";
        if (mode == "bold_italic") output << "body_italic_style=bold_italic\n";
        output << "map_label_scale=1.5\n[fonts]\nBaskerville=zh_Baskerville\nHelvetica=zh_Helvetica\n";
    }
    auto loaded = load_config(root);
    std::filesystem::remove(ini);
    for (auto path : {root / L"mods", root / L"fonts", root}) std::filesystem::remove(path);
    SFH_REQUIRE(loaded.config);
    return std::move(*loaded.config);
}

std::shared_ptr<const MasterFont> western_font() {
    struct FontBytes {
        DiskHeader header{};
        DiskGlyph glyphs[5]{};
    } bytes;
    auto& header = bytes.header;
    std::memcpy(header.magic, "fontex02", 8);
    header.glyph_count = std::size(bytes.glyphs);
    header.units_per_em = 1000;
    header.atlas_size = 1024;
    header.uv_scale = .05f;
    constexpr uint32_t characters[]{'?', ' ', 'A', 'B', 0x20000};
    for (uint16_t i = 0; i < header.glyph_count; ++i) {
        bytes.glyphs[i] = {characters[i], 64, 0, 0, 64, 64, i};
    }
    auto parsed = parse_font(std::as_bytes(std::span{&bytes, 1}), {1024, 1024});
    SFH_REQUIRE(parsed.ok());
    return std::shared_ptr<const MasterFont>{std::move(parsed.font)};
}

struct Point { float x{}, y{}; };
struct Bounds { Point origin, size; };
struct Transform { float a, b, c, d, tx, ty; };
using Color = std::array<float, 4>;
struct Run {
    void* data{};
    uint32_t start{}, end{};
    Point origin{};
    float* positions{};
    Color color{};
    ObjcId url{}, image{}, proxy{};
};
struct Font { ObjcId data, name; };
struct Label {
    ObjcId list{};
    float width{};
    Point cursor{};
    ObjcId style{};
    unsigned lines{2};
};

ObjcId id(void* object) { return reinterpret_cast<ObjcId>(object); }
Run& part(ObjcId object) { return *reinterpret_cast<Run*>(object); }
StubRuntime& runtime() { return *StubRuntime::active; }

template<class Result = void, class... Args>
Result send(ObjcId self, const char* name, Args... args) {
    auto& rt = runtime();
    const auto sel = rt.selector(name);
    const auto imp = rt.lookup(rt.object_class(self), sel);
    SFH_REQUIRE(imp);
    return typed_imp<Result (*)(ObjcId, Selector, Args...)>(imp)(self, sel, args...);
}

constexpr auto run_name = "runForChars:size:kerning:";
constexpr auto init_name = "initWithName:data:";
constexpr auto program_name = "initWithVertex:fragment:mask:";
constexpr auto factory_name = "fontWithName:size:";
constexpr auto label_draw = "renderWithBoundsToGL:alpha:";
constexpr auto image_draw = "renderGLWithSize:transform:alpha:";
constexpr auto split_name = "splitAtWidth:leaving:";
constexpr auto set_screen = "setBounds:applicationFrame:scale:";

int data_storage, string_storage, marker, markup, program, screen, window, mouse, map_view, image;
ObjcId data = id(&data_storage);
ObjcId name_string = id(&string_storage);
Font body{data, name_string}, scaled{data, name_string}, bold{data, name_string}, emphasis{data, name_string};
ObjcId font = id(&body);
ObjcId bold_italic = id(&emphasis);
const char* face = "Baskerville";
float points = 18, run_size, factory_size, tracking;
int delegates, deallocations, relayouts;
bool fail_init, skip_glyphs, reenter, nested_style;
std::string fragment;
std::function<void()> block, check_blend, layout;
std::function<void(Transform)> draw_label;
std::deque<Run> allocated;
std::map<ObjcId, int> references;
std::vector<Glyph> glyphs;
std::vector<int16_t> kern;
std::vector<uint8_t> tokens;
std::u32string characters;
std::vector<float> split_widths;
std::vector<ObjcId> line;
uint32_t alignment;
Label label{id(&line), 0, {}, id(&alignment)};
Transform rendered{};
float opacity, screen_scale, panel_scale = 1.f;
Bounds screen_bounds, application_frame;
Point pointer, wheel, tile_size;
ObjcId background = id(&image);

ObjcId make_run(std::u16string_view text, float space = 0, ObjcId receiver = font) {
    return send<ObjcId>(receiver, run_name, reinterpret_cast<const uint16_t*>(text.data()),
                        static_cast<uint32_t>(text.size()), space);
}

void render(ObjcId run, Transform transform) {
    send(run, "renderWithBoundsToGL:color:", transform, Color{0, 0, 0, .75f});
}

ObjcId allocate(ObjcId cls, Selector) {
    const auto object = id(&allocated.emplace_back());
    runtime().objects[object] = reinterpret_cast<ObjcClass>(cls);
    references[object] = 1;
    return object;
}

ObjcId retain(ObjcId self, Selector) {
    ++references[self];
    return self;
}

void release(ObjcId self) {
    auto& count = references.at(self);
    SFH_REQUIRE(count > 0);
    if (--count == 0) send(self, "dealloc");
}

ObjcId original_run(ObjcId self, Selector, const uint16_t* text, uint32_t length, float space) {
    ++delegates;
    if (block) block();
    if (self == id(&scaled)) {
        SFH_REQUIRE(std::u16string_view(reinterpret_cast<const char16_t*>(text), length) == u"goat’s");
        SFH_REQUIRE(space == 1.5f);
    }
    return self;
}

ObjcId init_run(ObjcId self, Selector, ObjcId proxy, float size, float space, const char* bytes, uint32_t length) {
    auto& run = part(self);
    run.data = self;
    run.end = length;
    run.proxy = retain(proxy, nullptr);
    run_size = size;
    tracking = space;
    characters.clear();
    glyphs.clear();
    kern.clear();
    tokens.assign(bytes, bytes + length);
    if (skip_glyphs) return self;
    for (uint32_t i = 0; i < length; ++i) {
        auto glyph = send<const Glyph*>(proxy, "dataForGlyph:", tokens[i]);
        SFH_REQUIRE(glyph);
        glyphs.push_back(*glyph);
        characters.push_back(glyph->codepoint);
        if (i) kern.push_back(send<int16_t>(proxy, "kerningForGlyph1:glyph2:", tokens[i - 1], tokens[i]));
    }
    if (std::exchange(reenter, false)) SFH_REQUIRE(make_run(u"丹") == font);
    return self;
}

ObjcId subrun(ObjcId self, Selector, ObjcId parent, int begin, int end) {
    auto& run = part(self);
    run = part(parent);
    run.proxy = nullptr;
    run.start = begin;
    run.end = end;
    return self;
}

ObjcId split(ObjcId self, Selector, float width, ObjcId* rest) {
    const int at = alignment ? (split_widths.empty() ? 2 : 5) : 3;
    split_widths.push_back(width);
    const auto cls = id(runtime().object_class(self));
    *rest = subrun(allocate(cls, nullptr), nullptr, self, at + 1, part(self).end);
    return subrun(allocate(cls, nullptr), nullptr, self, part(self).start, at);
}

constexpr uint32_t texture_2d = 0x0DE1;
void(WINAPI* gen_textures)(int, uint32_t*);
void(WINAPI* bind_texture)(uint32_t, uint32_t);
void(WINAPI* delete_textures)(int, const uint32_t*);
uint32_t texture_name;

uint32_t new_texture() {
    uint32_t name{};
    gen_textures(1, &name);
    bind_texture(texture_2d, name);
    return name;
}

void method(ObjcClass cls, const char* name, const char* type, auto fn) {
    SFH_REQUIRE(runtime().add_method(cls, name, callback_imp(+fn), type));
}

void add_lines(ObjcClass run, ObjcClass view) {
    auto& rt = runtime();
    rt.add_ivar(run, "_runData", offsetof(Run, data), "^v");
    rt.add_ivar(run, "_start", offsetof(Run, start), "I");
    rt.add_ivar(run, "_end", offsetof(Run, end), "I");
    rt.add_ivar(run, "_origin", offsetof(Run, origin), "{CGPoint=ff}");
    rt.add_ivar(run, "_positions", offsetof(Run, positions), "^f");
    rt.add_ivar(run, "_textColor", offsetof(Run, color), "(_GLKVector4=[4f])");
    rt.add_ivar(run, "_image", offsetof(Run, image));
    method(run, "url", "@8@0:4", [](ObjcId self, Selector) { return part(self).url; });
    method(run, "image", "@8@0:4", [](ObjcId self, Selector) { return part(self).image; });
    method(run, "setUrl:", "v12@0:4@8", [](ObjcId self, Selector, ObjcId url) { part(self).url = url; });
    method(run, "setImage:", "v12@0:4@8", [](ObjcId self, Selector, ObjcId value) { part(self).image = value; });
    method(run, "initWithRun:start:end:", "@20@0:4@8i12i16", subrun);
    method(run, split_name, "@16@0:4f8^@12", split);
    method(run, "dealloc", "v8@0:4", [](ObjcId self, Selector) {
        if (auto proxy = std::exchange(part(self).proxy, nullptr)) release(proxy);
    });
    method(run, "renderWithBoundsToGL:color:", "v48@0:4{CGAffineTransform=ffffff}8(_GLKVector4={?=ffff}{?=ffff}{?=ffff}[4f])32",
           [](ObjcId, Selector, Transform bounds, Color color) {
        rendered = bounds;
        opacity = color[3];
        if (check_blend) check_blend();
    });
    auto cls = rt.add_class("AP_Label", view, sizeof(Label));
    rt.objects[id(&label)] = cls;
    rt.add_ivar(cls, "_currentLineRuns", offsetof(Label, list));
    rt.add_ivar(cls, "_layoutWidth", offsetof(Label, width), "f");
    rt.add_ivar(cls, "_cursor", offsetof(Label, cursor), "{CGPoint=ff}");
    rt.add_ivar(cls, "_currentStyle", offsetof(Label, style));
    rt.add_ivar(cls, "_numberOfLines", offsetof(Label, lines), "I");
    method(cls, "finishCurrentLine", "v8@0:4", [](ObjcId, Selector) {});
    method(cls, label_draw, "v36@0:4{CGAffineTransform=ffffff}8f32", [](ObjcId, Selector, Transform t, float) {
        draw_label(t);
    });
    method(cls, "setNeedsTextLayout", "v8@0:4", [](ObjcId, Selector) { ++relayouts; });
    method(cls, "scaledTextLayoutWithWidth:", "v12@0:4f8", [](ObjcId, Selector, float) { layout(); });
    auto list = rt.add_class("NSMutableArray");
    rt.objects[label.list] = list;
    method(list, "count", "I8@0:4", [](ObjcId, Selector) { return static_cast<uint32_t>(line.size()); });
    method(list, "objectAtIndex:", "@12@0:4I8", [](ObjcId, Selector, unsigned i) { return line.at(i); });
    method(list, "replaceObjectAtIndex:withObject:", "v16@0:4I8@12", [](ObjcId, Selector, unsigned i, ObjcId value) {
        release(std::exchange(line.at(i), retain(value, nullptr)));
    });
    rt.objects[label.style] = rt.add_class("Style");
    method(rt.object_class(label.style), "alignment", "i8@0:4", [](ObjcId, Selector) { return alignment; });
}

void add_screen(ObjcClass view, bool window_only) {
    auto& rt = runtime();
    auto app = rt.add_class("AP_Window");
    rt.objects[id(&window)] = app;
    method(app, "update", "i8@0:4", [](ObjcId, Selector) { return 7; });
    if (window_only) return;
    auto display = rt.add_class("UIScreen");
    rt.objects[id(&screen)] = display;
    rt.add_class_method(display, "mainScreen", callback_imp(+[](ObjcId, Selector) { return id(&screen); }), "@8@0:4");
    method(display, "scale", "f8@0:4", [](ObjcId, Selector) { return screen_scale; });
    method(display, set_screen, "v44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8{CGRect={CGPoint=ff}{CGSize=ff}}24f40",
           [](ObjcId, Selector, Bounds bounds, Bounds frame, float scale) {
        screen_bounds = bounds;
        application_frame = frame;
        screen_scale = scale;
    });
    rt.objects[id(&mouse)] = rt.add_class("Real_UITouch");
    rt.objects[id(&map_view)] = rt.add_class("MapView");
    method(app, "mouseMoved:withEvent:", "v20@0:4{CGPoint=ff}8@16", [](ObjcId, Selector, Point p, ObjcId) { pointer = p; });
    method(rt.object_class(id(&mouse)), "setLocation:", "v16@0:4{CGPoint=ff}8", [](ObjcId, Selector, Point p) { pointer = p; });
    method(rt.object_class(id(&map_view)), "handleMouseWheelX:Y:mousePos:", "i24@0:4f8f12{CGPoint=ff}16",
           [](ObjcId, Selector, float x, float y, Point p) {
        pointer = p;
        wheel = {x, y};
        return 3;
    });
    rt.objects[id(&panel_scale)] = view;
    method(view, "superview", "@8@0:4", [](ObjcId self, Selector) {
        return self == id(&label) ? id(&panel_scale) : nullptr;
    });
    method(view, "transform", "{CGAffineTransform=ffffff}8@0:4", [](ObjcId self, Selector) {
        const auto scale = self == id(&label) ? 1.f : panel_scale;
        return Transform{scale, 0, 0, scale, 0, 0};
    });
}

void add_game(std::string_view mode) {
    auto& rt = runtime();
    auto base = rt.add_class("NSObject");
    rt.add_class_method(base, "alloc", callback_imp(&allocate), "@8@0:4");
    method(base, "init", "@8@0:4", [](ObjcId self, Selector) -> ObjcId {
        if (!fail_init) return self;
        release(self);
        return nullptr;
    });
    method(base, "retain", "@8@0:4", retain);
    method(base, "autorelease", "@8@0:4", [](ObjcId self, Selector) { return self; });
    method(base, "release", "Vv8@0:4", [](ObjcId self, Selector) { release(self); });
    method(base, "dealloc", "v8@0:4", [](ObjcId self, Selector) {
        if (self == data) {
            ++deallocations;
            if (block) block();
        }
    });
    auto string = rt.add_class("NSString", base);
    rt.objects[name_string] = string;
    method(string, "UTF8String", "r*8@0:4", [](ObjcId, Selector) { return face; });
    rt.add_class_method(string, "stringWithUTF8String:", callback_imp(+[](ObjcId, Selector, const char*) {
        return name_string;
    }), "@12@0:4r*8");
    rt.add_class_method(rt.add_class("NSData"), "dataWithBytes:length:", callback_imp(+[](ObjcId, Selector, const void*, uint32_t) {
        return data;
    }), "@16@0:4r^v8I12");
    auto source = rt.add_class("AP_Font_Data", base);
    rt.objects[data] = source;
    method(source, init_name, "@16@0:4@8@12", [](ObjcId self, Selector, ObjcId, ObjcId) { return self; });
    rt.add_method(source, "header", nullptr, "r^{Header=[8c]ssssssssf[2s]}8@0:4");
    rt.add_method(source, "texture", nullptr, "@8@0:4");
    rt.add_method(source, "dataForGlyph:", nullptr, "r^{Glyph=IsssssSS}12@0:4C8");
    rt.add_method(source, "kerningForGlyph1:glyph2:", nullptr, "s16@0:4C8C12");
    rt.add_method(source, "glyphForChar:", nullptr, "C12@0:4I8");
    rt.add_method(source, "charForGlyph:", nullptr, "I12@0:4C8");
    rt.add_method(source, "isWordBreak:", nullptr, "i12@0:4C8");
    rt.add_method(source, "isLineBreak:", nullptr, "i12@0:4C8");
    auto ui = rt.add_class("UIFont", base, sizeof(Font));
    for (auto item : {font, id(&bold), id(&emphasis), id(&scaled)}) rt.objects[item] = ui;
    rt.add_ivar(ui, "_fontData", offsetof(Font, data));
    rt.add_ivar(ui, "_fontName", offsetof(Font, name));
    method(ui, run_name, "@20@0:4^S8I12f16", original_run);
    method(ui, "pointSize", "f8@0:4", [](ObjcId, Selector) { return points; });
    if (mode != "locale") {
        rt.add_class_method(ui, factory_name, callback_imp(+[](ObjcId, Selector, ObjcId name, float size) {
            factory_size = size;
            return name ? id(&scaled) : id(&bold);
        }), "@16@0:4@8f12");
    }
    rt.objects[id(&marker)] = rt.add_class("MapMarkerView");
    method(rt.object_class(id(&marker)), "restyleIfNeeded", "v8@0:4", [](ObjcId self, Selector) {
        if (std::exchange(nested_style, false)) send(self, "restyleIfNeeded");
        send<ObjcId>(id(runtime().object_class(font)), factory_name, ObjcId{}, 10.f);
    });
    auto set = rt.add_class("INKMarkupFontSet");
    rt.objects[id(&markup)] = set;
    method(set, "italic", "@8@0:4", [](ObjcId, Selector) { return font; });
    method(set, "bold", "@8@0:4", [](ObjcId, Selector) { return id(&bold); });
    method(set, "boldItalic", "@8@0:4", [](ObjcId, Selector) { return bold_italic; });
    auto texture = rt.add_class("AP_GLTexture", base);
    method(texture, "initWithName:target:", "@16@0:4@8I12", [](ObjcId self, Selector, ObjcId, unsigned target) {
        SFH_REQUIRE(target == texture_2d && !texture_name);
        texture_name = new_texture();
        return self;
    });
    method(texture, "name", "I8@0:4", [](ObjcId, Selector) { return texture_name; });
    method(texture, "fixWidth:height:", "v16@0:4i8i12", [](ObjcId, Selector, int w, int h) {
        SFH_REQUIRE(w == 2048 && h == 2048);
    });
    method(texture, "dealloc", "v8@0:4", [](ObjcId, Selector) {
        delete_textures(1, &texture_name);
        texture_name = 0;
    });
    rt.objects[id(&program)] = rt.add_class("AP_GLProgram");
    method(rt.object_class(id(&program)), program_name, "@20@0:4r*8r*12i16",
           [](ObjcId self, Selector, const char*, const char* source_text, int) {
        fragment = source_text;
        return self;
    });
    auto run = rt.add_class("AP_Font_Run", base, sizeof(Run));
    method(run, "initWithData:pointSize:kerning:glyphs:length:", "@28@0:4@8f12f16*20I24", init_run);
    auto view = rt.add_class("AP_View", base);
    rt.objects[id(&background)] = view;
    rt.add_ivar(view, "_backgroundImage", 0);
    method(view, "inFlightBounds", "{CGRect={CGPoint=ff}{CGSize=ff}}8@0:4", [](ObjcId, Selector) {
        return Bounds{{}, {768, 512}};
    });
    method(view, label_draw, "v36@0:4{CGAffineTransform=ffffff}8f32", [](ObjcId, Selector, Transform t, float alpha) {
        send(background, image_draw, Point{256, 256}, t, alpha);
    });
    rt.objects[background] = rt.add_class("AP_Image");
    method(rt.object_class(background), image_draw, "v44@0:4{CGSize=ff}8{CGAffineTransform=ffffff}16f40",
           [](ObjcId, Selector, Point size, Transform t, float) {
        tile_size = size;
        rendered = t;
    });
    add_lines(run, view);
    if (mode == "retina" || mode == "dpi_off" || mode == "locale") add_screen(view, mode == "locale");
}

ObjcId dynamic_run(std::u16string_view text, float space = 0, ObjcId receiver = font) {
    auto run = make_run(text, space, receiver);
    SFH_REQUIRE(run && runtime().object_class(run) == runtime().api().objc_getClass("AP_Font_Run"));
    return run;
}

void check_locale(LocaleState& locale) {
    struct Listener {
        int index;
        LocaleState& locale;
        std::vector<int>& calls;
        ObjcId run{};
    };
    std::vector<int> calls;
    Listener first{1, locale, calls}, second{2, locale, calls};
    auto record = +[](void* context, LocaleMode mode) noexcept {
        auto& listener = *static_cast<Listener*>(context);
        listener.calls.push_back(mode == LocaleMode::en ? listener.index : -listener.index);
        if (listener.index == 1 && mode == LocaleMode::en) {
            listener.locale.toggle();
            render(listener.run, {});
        }
    };
    SFH_REQUIRE(locale.register_refresh_listener(&first, record));
    SFH_REQUIRE(locale.register_refresh_listener(&second, record));
    SFH_REQUIRE(locale.toggle_virtual_key() == 'Q' && locale.toggle_enabled());
    const auto generation = locale.generation();
    const auto mixed = [&] {
        auto run = dynamic_run(u"A丹");
        SFH_REQUIRE(characters == U"A\u200b丹" && run_size == 1.25f * points);
        return run;
    };
    locale.set_mode(LocaleMode::zh);
    SFH_REQUIRE(locale.generation() == generation);
    release(dynamic_run(u"A"));
    auto run = mixed();
    render(run, {});
    release(run);
    locale.toggle();
    locale.set_mode(LocaleMode::en);
    SFH_REQUIRE(locale.generation() == generation + 1 && make_run(u"A") == font);
    first.run = mixed();
    SFH_REQUIRE(calls.empty());
    send<int>(id(&window), "update");
    render(first.run, {.002f, 0, 0, -.002f, 0, .0048f});
    SFH_REQUIRE((calls == std::vector{1, 2}) && rendered.ty == .0048f);
    release(first.run);
    SFH_REQUIRE(locale.mode() == LocaleMode::zh && locale.generation() == generation + 2);
    run = mixed();
    send<int>(id(&window), "update");
    render(run, {});
    render(run, {});
    SFH_REQUIRE((calls == std::vector{1, 2, -1, -2}));
    release(run);
    release(dynamic_run(u"A"));
    SFH_REQUIRE(characters == U"A" && delegates == 1);
    locale.unregister_refresh_listener(&first);
    locale.unregister_refresh_listener(&second);
}

void check_style(LocaleState& locale, std::string_view mode) {
    const auto italic = [] { return send<ObjcId>(id(&markup), "italic"); };
    face = "Journal";
    SFH_REQUIRE(italic() == font);
    face = "Baskerville-Italic";
    if (mode == "bold_italic") {
        SFH_REQUIRE(italic() == bold_italic);
        bold_italic = nullptr;
        SFH_REQUIRE(italic() == id(&bold));
        SFH_REQUIRE(make_run(u"goat’s", 1.5f) == id(&scaled) && factory_size == points * 1.25f);
        factory_size = 0;
        SFH_REQUIRE(make_run(u"goat’s", 1.5f) == id(&scaled) && factory_size == 0);
    } else SFH_REQUIRE(italic() == id(&bold));
    nested_style = true;
    send(id(&marker), "restyleIfNeeded");
    SFH_REQUIRE(factory_size == 15);
    send(id(&marker), "restyleIfNeeded");
    SFH_REQUIRE(factory_size == 15);
    locale.toggle();
    SFH_REQUIRE(italic() == font && make_run(u"goat’s", 1.5f) == font);
    send(id(&marker), "restyleIfNeeded");
    SFH_REQUIRE(factory_size == 10);
}

void check_routes(FontHookState& hooks) {
    send<ObjcId>(id(&program), program_name, "uniform mat3 transform; _texCoord = texCoord;",
                 "float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r; color.a * alpha", 0);
    SFH_REQUIRE(fragment.find("dFdx") != fragment.npos && fragment.find("median") != fragment.npos);
    send<ObjcId>(id(&program), program_name, "other", "other", 1);
    SFH_REQUIRE(fragment == "other");
    SFH_REQUIRE(make_run(u"ABC…—’") == font && allocated.empty());
    SFH_REQUIRE(make_run(u"A丹\u0378") == font && delegates == 2 && allocated.empty());
    const char16_t invalid[]{0xd800, 0};
    SFH_REQUIRE(make_run(invalid) == font && delegates == 3);
    send(data, "dealloc");
    SFH_REQUIRE(!hooks.identities().find(data));
    fail_init = true;
    SFH_REQUIRE(make_run(u"A丹") == font && delegates == 4);
    fail_init = false;
    skip_glyphs = true;
    SFH_REQUIRE(make_run(u"A丹") == font && delegates == 5);
    skip_glyphs = false;
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville") && hooks.identities().find(data) == "Baskerville");
    reenter = true;
    auto run = dynamic_run(u"A丹B");
    SFH_REQUIRE(delegates == 6 && characters == U"A\u200b丹\u200bB");
    auto page = part(run).proxy;
    SFH_REQUIRE(!send<ObjcId>(page, "texture"));
    release(run);
    run = dynamic_run(u"A丹B");
    SFH_REQUIRE(part(run).proxy == page && characters == U"A\u200b丹\u200bB");
    release(run);
    release(dynamic_run(u"A\U00020000"));
    SFH_REQUIRE(characters == U"A\u200b\U00020000");
    release(dynamic_run(u"A丹\r\nA"));
    SFH_REQUIRE(characters == U"A\u200b丹\r\nA" && tokens == std::vector<uint8_t>({0, 1, 0, 0, 3, 0}));
    for (auto index : {1, 3, 4}) SFH_REQUIRE(glyphs[index].texture_x == DynamicFontAtlas::blank_texture_x);
    SFH_REQUIRE(glyphs.front().x_advance == 64 && glyphs[2].texture_x / 2048 == 4);
}

void check_lines(DynamicFontAtlas& atlas) {
    release(dynamic_run(u"A丹"));
    const auto han = atlas.resolve(u'丹');
    SFH_REQUIRE(han && glyphs[1].x_advance == std::lround(han->metrics.em_units / 6.f));
    const auto before = kern;
    release(dynamic_run(u"A丹", 1.25f));
    SFH_REQUIRE(tracking == 1.25f && kern[0] == before[0] - std::lround(tracking * 1000 / points));
    SFH_REQUIRE(kern[1] == before[1]);
    for (bool punctuation : {true, false}) {
        alignment = punctuation;
        const auto source = dynamic_run(punctuation ? u"（丹 文，丹" : u"丹文丹");
        const auto original = glyphs;
        const int count = punctuation ? 5 : 3;
        int advance = glyphs[count - 1].x_advance;
        for (int i = 0; i + 1 < count; ++i) advance += glyphs[i].x_advance + kern[i];
        const float natural = advance * points / 1000;
        label.width = natural + (punctuation ? -.15f * points : 2.f);
        label.cursor = {natural, 11};
        part(source).origin = {7, 11};
        ObjcId tail{};
        split_widths.clear();
        const auto head = send<ObjcId>(source, split_name, label.width, &tail);
        SFH_REQUIRE(head && tail && split_widths.size() == (punctuation ? 2u : 1u));
        if (punctuation) SFH_REQUIRE(split_widths.back() >= natural && part(tail).start == 6);
        auto& styled = part(head);
        styled.color = {.25f, .5f, .75f, 1};
        styled.url = name_string;
        styled.image = background;
        line = {head};
        release(source);
        send(id(&label), "finishCurrentLine");
        SFH_REQUIRE(line.front() != head);
        const auto& rebuilt = part(line.front());
        SFH_REQUIRE(rebuilt.origin.x == 7 && rebuilt.origin.y == 11 && rebuilt.color == styled.color);
        SFH_REQUIRE(rebuilt.url == name_string && rebuilt.image == background);
        if (punctuation) {
            SFH_REQUIRE(characters == U"（丹 文，" && glyphs.front().offset_x < original.front().offset_x);
            SFH_REQUIRE(glyphs.back().x_advance < original[4].x_advance);
        } else {
            SFH_REQUIRE(characters == U"丹\u200b文" && glyphs[1].x_advance > 0);
            SFH_REQUIRE(std::abs(label.cursor.x - label.width) <= .5f);
        }
        release(line.front());
        release(line.front());
        // Reuse the deallocated address with the same data pointer.
        references[source] = 1;
        split_widths.clear();
        send<ObjcId>(source, split_name, label.width, &tail);
        SFH_REQUIRE(split_widths.size() == 1);
        release(source);
        for (auto& item : allocated) {
            if (item.data == source && references[id(&item)]) release(id(&item));
        }
    }
}

void check_em(ObjcId run, float expected) {
    const auto header = send<const Header*>(part(run).proxy, "header");
    SFH_REQUIRE(header && std::abs(header->uv_scale * header->units_per_em - expected) < .1f);
}

void check_dpi(bool enabled) {
    for (auto dpi : {96u, 144u, 192u}) {
        test_window_dpi = dpi;
        for (auto native : {1.f, 2.f}) {
            const auto target = enabled ? (std::max)(native, dpi / 96.f) : native;
            const auto ratio = native / target;
            send(id(&screen), set_screen, Bounds{{}, {2560, 1440}}, Bounds{{0, 24}, {2560, 1416}}, native);
            SFH_REQUIRE(screen_scale == target && application_frame.origin.y == 24 * ratio);
            SFH_REQUIRE(int(screen_bounds.size.x * target) == int(2560 * native));
            SFH_REQUIRE(int(screen_bounds.size.y * target) == int(1440 * native));
            SFH_REQUIRE(int(application_frame.size.y * target) == int(1416 * native));
            SFH_REQUIRE(send<int>(id(&window), "update") == 7);
            send(id(&mouse), "setLocation:", Point{240, 360});
            SFH_REQUIRE(pointer.x == 240 * ratio && pointer.y == 360 * ratio);
            send(id(&window), "mouseMoved:withEvent:", Point{360, 240}, id(&label));
            SFH_REQUIRE(pointer.x == 360 * ratio && pointer.y == 240 * ratio);
            SFH_REQUIRE(send<int>(id(&map_view), "handleMouseWheelX:Y:mousePos:", -2.f, 3.f, Point{96, 480}) == 3);
            SFH_REQUIRE(pointer.x == 96 * ratio && pointer.y == 480 * ratio && wheel.x == -2 && wheel.y == 3);
            panel_scale = .5f;
            layout = [target] {
                auto run = dynamic_run(u"威能。");
                check_em(run, points * target * panel_scale);
                release(run);
            };
            send(id(&label), "scaledTextLayoutWithWidth:", 500.f);
            auto outside = dynamic_run(u"威能");
            check_em(outside, points * target);
            release(outside);
        }
    }
}

template <typename Function>
Function gl_entry(HMODULE module, const char* name) {
    const auto entry = GetProcAddress(module, name);
    SFH_REQUIRE(entry != nullptr);
    return std::bit_cast<Function>(entry);
}

void texture_api(HMODULE gl) {
    gen_textures = gl_entry<decltype(gen_textures)>(gl, "glGenTextures");
    bind_texture = gl_entry<decltype(bind_texture)>(gl, "glBindTexture");
    delete_textures = gl_entry<decltype(delete_textures)>(gl, "glDeleteTextures");
}

void require_dynamic_rgba_pixels(const std::vector<uint8_t>& actual,
                                 const std::vector<uint8_t>& expected, float uv_scale) {
    SFH_REQUIRE(actual.size() == expected.size());
    // GL leaves unused atlas space uninitialized. Check each drawn glyph and
    // the transparent guard sampled by AP_Font_Run, in all four channels.
    for (const auto& glyph : glyphs) {
        const auto width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv_scale));
        const auto height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv_scale));
        if (!width || !height) continue;
        const int x = glyph.texture_x % 2048;
        const int y = glyph.texture_y % 2048;
        SFH_REQUIRE(x >= 5 && y >= 5 && x + width + 5 <= 2048 && y + height + 5 <= 2048);
        for (int row = y - 5; row < y + height + 5; ++row) {
            const auto offset = (size_t(row) * 2048 + x - 5) * 4;
            const auto bytes = size_t(width + 10) * 4;
            SFH_REQUIRE(std::memcmp(actual.data() + offset, expected.data() + offset, bytes) == 0);
        }
    }
}

void check_angle_rgba_readback(HMODULE gles, const DynamicFontAtlas& atlas,
                               uint32_t texture) {
    const auto gen = gl_entry<void(WINAPI*)(int, uint32_t*)>(gles, "glGenFramebuffers");
    const auto bind = gl_entry<void(WINAPI*)(uint32_t, uint32_t)>(gles, "glBindFramebuffer");
    const auto attach = gl_entry<void(WINAPI*)(uint32_t, uint32_t, uint32_t, uint32_t, int)>(
        gles, "glFramebufferTexture2D");
    const auto status = gl_entry<uint32_t(WINAPI*)(uint32_t)>(gles, "glCheckFramebufferStatus");
    const auto read = gl_entry<void(WINAPI*)(int, int, int, int, uint32_t, uint32_t, void*)>(
        gles, "glReadPixels");
    const auto get = gl_entry<void(WINAPI*)(uint32_t, int*)>(gles, "glGetIntegerv");
    const auto remove = gl_entry<void(WINAPI*)(int, const uint32_t*)>(gles, "glDeleteFramebuffers");
    const auto error = gl_entry<uint32_t(WINAPI*)()>(gles, "glGetError");
    constexpr uint32_t framebuffer = 0x8D40;
    constexpr uint32_t rgba = 0x1908;
    constexpr uint32_t unsigned_byte = 0x1401;
    const auto expected = atlas.copy_page_coverage(0);
    const auto side = atlas.header().atlas_size;
    SFH_REQUIRE(expected && expected->size() == size_t(side) * side * 4);
    std::vector<uint8_t> actual(expected->size());
    int previous{};
    get(0x8CA6, &previous);
    uint32_t target{};
    gen(1, &target);
    bind(framebuffer, target);
    attach(framebuffer, 0x8CE0, texture_2d, texture, 0);
    SFH_REQUIRE(status(framebuffer) == 0x8CD5);
    read(0, 0, side, side, rgba, unsigned_byte, actual.data());
    SFH_REQUIRE(error() == 0);
    bind(framebuffer, static_cast<uint32_t>(previous));
    remove(1, &target);
    require_dynamic_rgba_pixels(actual, *expected, atlas.header().uv_scale);
}

void check_angle(FontHookState& hooks, HookGate& gate, DynamicFontAtlas& atlas) {
    const auto run = dynamic_run(u"A丹\r\nA");
    const auto page = part(run).proxy;
    const auto game = test::game_directory();
    const auto egl = LoadLibraryExW((game / L"libEGL.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    const auto gles = LoadLibraryExW((game / L"libGLESv2.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    SFH_REQUIRE(egl && gles);
    const auto get_display = gl_entry<void*(WINAPI*)(void*)>(egl, "eglGetDisplay");
    const auto initialize = gl_entry<unsigned(WINAPI*)(void*, int*, int*)>(egl, "eglInitialize");
    const auto choose_config = gl_entry<unsigned(WINAPI*)(void*, const int*, void**, int, int*)>(egl, "eglChooseConfig");
    const auto create_surface = gl_entry<void*(WINAPI*)(void*, void*, const int*)>(egl, "eglCreatePbufferSurface");
    const auto create_context = gl_entry<void*(WINAPI*)(void*, void*, void*, const int*)>(egl, "eglCreateContext");
    const auto make_current = gl_entry<unsigned(WINAPI*)(void*, void*, void*, void*)>(egl, "eglMakeCurrent");
    const auto destroy_context = gl_entry<unsigned(WINAPI*)(void*, void*)>(egl, "eglDestroyContext");
    const auto destroy_surface = gl_entry<unsigned(WINAPI*)(void*, void*)>(egl, "eglDestroySurface");
    const auto terminate = gl_entry<unsigned(WINAPI*)(void*)>(egl, "eglTerminate");
    constexpr int config_attrs[]{0x3033, 1, 0x3040, 4, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038};
    constexpr int pbuffer_attrs[]{0x3057, 1, 0x3056, 1, 0x3038};
    constexpr int context_attrs[]{0x3098, 2, 0x3038};
    const auto display = get_display(nullptr);
    SFH_REQUIRE(display && initialize(display, nullptr, nullptr));
    void* config{};
    int count{};
    SFH_REQUIRE(choose_config(display, config_attrs, &config, 1, &count) && count == 1);
    const auto surface = create_surface(display, config, pbuffer_attrs);
    const auto context = create_context(display, config, nullptr, context_attrs);
    SFH_REQUIRE(surface && context && make_current(display, surface, surface, context));
    texture_api(gles);
    const auto is_texture = gl_entry<unsigned char(WINAPI*)(uint32_t)>(gles, "glIsTexture");
    const auto prior = new_texture();
    const auto draw = [page] { return send<ObjcId>(page, "texture"); };
    bind_texture(0, prior);
    const auto texture = draw();
    const auto name = texture_name;
    SFH_REQUIRE(texture && is_texture(name) && !atlas.pending_uploads(0));
    SFH_REQUIRE(DynamicFontAtlas::bound_texture_2d() == prior);
    check_angle_rgba_readback(gles, atlas, name);
    points = 23;
    const auto repeated = dynamic_run(u"A丹\r\nA", 2.5f);
    SFH_REQUIRE(part(repeated).proxy == page && !atlas.pending_uploads(0) && run_size == points && tracking == 2.5f);
    release(repeated);
    const auto second = dynamic_run(u"A文\r\nA");
    SFH_REQUIRE(part(second).proxy == page && atlas.pending_uploads(0));
    gate.disable();
    SFH_REQUIRE(gate.wait_idle(1000) && hooks.release_cached_proxies_after_idle());
    const auto other_context = create_context(display, config, nullptr, context_attrs);
    SFH_REQUIRE(other_context && make_current(display, surface, surface, other_context));
    SFH_REQUIRE(!draw() && atlas.pending_uploads(0));
    SFH_REQUIRE(make_current(display, surface, surface, context));
    bind_texture(0, name);
    SFH_REQUIRE(draw() == texture && texture_name == name && !atlas.pending_uploads(0));
    check_angle_rgba_readback(gles, atlas, name);
    release(run);
    SFH_REQUIRE(is_texture(name) && draw() == texture);
    release(second);
    SFH_REQUIRE(!texture_name && !is_texture(name));
    delete_textures(1, &prior);
    SFH_REQUIRE(make_current(display, nullptr, nullptr, nullptr));
    SFH_REQUIRE(destroy_context(display, other_context) && destroy_context(display, context));
    SFH_REQUIRE(destroy_surface(display, surface) && terminate(display));
}

void check_render(HMODULE gl) {
    const auto viewport = gl_entry<void(WINAPI*)(int, int, int, int)>(gl, "glViewport");
    viewport(0, 0, 2000, 1078);
    SFH_REQUIRE(DynamicFontAtlas::viewport_info().main_framebuffer);
    const auto tile = [](int col, int row) {
        const float dx = 479.375f / 1000, dy = -479.375f / 539;
        const Transform t{dx / 256, 0, 0, dy / 256, -1 + col * dx, 1 + row * dy};
        send(id(&background), label_draw, t, .5f);
        SFH_REQUIRE(tile_size.x == 256 && tile_size.y == 256);
        return rendered;
    };
    const auto first = tile(0, 0);
    SFH_REQUIRE(std::abs((first.tx + 256 * first.a - tile(1, 0).tx) * 1000) < .01f);
    SFH_REQUIRE(std::abs((first.ty + 256 * first.d - tile(0, 1).ty) * 539) < .01f);
    SFH_REQUIRE(std::abs(256 * first.a * 1000 - 479) < .01f);
    SFH_REQUIRE(std::abs(256 * first.d * 539 + 479) < .01f);
    motion_test_time = 1000;
    points = 16;
    Transform bounds{.001f, 0, 0, -1.f / 539, .0037f, .0048f};
    const auto initial = dynamic_run(u"威能");
    const auto normal = glyphs.back().x_advance;
    face = "Baskerville-Italic";
    SFH_REQUIRE(send<ObjcId>(id(&markup), "italic") == font);
    release(dynamic_run(u"威能"));
    SFH_REQUIRE(glyphs.back().x_advance == normal + 167);
    draw_label = [initial](Transform t) { render(initial, t); };
    send(id(&label), label_draw, bounds, .75f);
    motion_test_time += 120;
    send(id(&label), label_draw, bounds, .75f);
    SFH_REQUIRE(relayouts == 1);
    release(initial);
    const auto run = dynamic_run(u"A威A");
    SFH_REQUIRE(characters == U"A\u200b威\u200bA" && run_size == 20);
    check_em(run, 20);
    part(run).origin = {13.2f, 24.7f};
    const auto aligned = [&](float prefix) {
        const float x = (rendered.tx + bounds.a * (13.2f - prefix) + 1.f) * 1000;
        const float y = (rendered.ty + bounds.d * 24.7f + 1.f) * 539;
        SFH_REQUIRE(std::abs(x - std::round(x)) < .01f && std::abs(y - std::round(y)) < .01f);
    };
    render(run, bounds);
    aligned(0);
    const auto wgl_proc = gl_entry<PROC(WINAPI*)(LPCSTR)>(gl, "wglGetProcAddress");
    if (!GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
        const auto get = gl_entry<void(WINAPI*)(uint32_t, int*)>(gl, "glGetIntegerv");
        const auto get_float = gl_entry<void(WINAPI*)(uint32_t, float*)>(gl, "glGetFloatv");
        const auto set_color = std::bit_cast<void(WINAPI*)(float, float, float, float)>(wgl_proc("glBlendColor"));
        const auto set_func = std::bit_cast<void(WINAPI*)(unsigned, unsigned, unsigned, unsigned)>(
            wgl_proc("glBlendFuncSeparate"));
        SFH_REQUIRE(set_color && set_func);
        const auto get_blend = [&] {
            std::array<int, 4> factors{};
            get(0x80c9, &factors[0]);
            get(0x80c8, &factors[1]);
            get(0x80cb, &factors[2]);
            get(0x80ca, &factors[3]);
            std::array<float, 4> color{};
            get_float(0x8005, color.data());
            return std::pair{factors, color};
        };
        set_color(.25f, .5f, .75f, .25f);
        set_func(0x0302, 0x0303, 1, 0);
        const auto previous = get_blend();
        check_blend = [&] {
            const auto [factors, color] = get_blend();
            SFH_REQUIRE(factors == (std::array<int, 4>{0x8001, 0x0301, 0, 1}));
            SFH_REQUIRE(color == (std::array<float, 4>{0, 0, 0, 1}));
        };
        render(run, bounds);
        SFH_REQUIRE(opacity == 2.75f && get_blend() == previous);
        check_blend = [&] { SFH_REQUIRE(get_blend() == previous); };
        auto stretched = bounds;
        stretched.a *= 1.1f;
        render(run, stretched);
        SFH_REQUIRE(opacity == 4.75f);
        part(run).image = background;
        render(run, bounds);
        SFH_REQUIRE(opacity == .75f);
        part(run).image = nullptr;
        check_blend = {};
    }
    bounds.tx += .00015f;
    render(run, bounds);
    SFH_REQUIRE(rendered.tx == bounds.tx && rendered.ty != bounds.ty);
    motion_test_time += 120;
    render(run, bounds);
    aligned(0);
    float positions[]{0, 123.5f};
    part(run).positions = positions;
    const auto child_run = allocate(id(runtime().object_class(run)), nullptr);
    SFH_REQUIRE(send<ObjcId>(child_run, "initWithRun:start:end:", run, 1, 4) == child_run);
    render(child_run, bounds);
    aligned(positions[1]);
    release(child_run);
    release(run);
    send(id(&marker), "restyleIfNeeded");
    const auto map_run = dynamic_run(u"威能", 0, id(&bold));
    SFH_REQUIRE(glyphs.back().texture_x / 2048 == 4);
    render(map_run, bounds);
    SFH_REQUIRE(rendered.tx == bounds.tx && rendered.ty == bounds.ty);
    release(map_run);
}

void check_wgl(FontHookState& hooks, HookGate& gate, DynamicFontAtlas& atlas, bool lcd) {
    const auto run = dynamic_run(u"A丹");
    const auto gl = LoadLibraryW(L"opengl32.dll");
    SFH_REQUIRE(gl);
    const auto create = gl_entry<HGLRC(WINAPI*)(HDC)>(gl, "wglCreateContext");
    const auto current = gl_entry<BOOL(WINAPI*)(HDC, HGLRC)>(gl, "wglMakeCurrent");
    const auto destroy = gl_entry<BOOL(WINAPI*)(HGLRC)>(gl, "wglDeleteContext");
    const auto hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 2000, 1078,
                                       nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SFH_REQUIRE(hwnd);
    const auto dc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 32;
    format.cAlphaBits = 8;
    const auto pixel_format = ChoosePixelFormat(dc, &format);
    SFH_REQUIRE(pixel_format && SetPixelFormat(dc, pixel_format, &format));
    const auto context = create(dc);
    SFH_REQUIRE(context && current(dc, context));
    texture_api(gl);
    const auto read = gl_entry<void(WINAPI*)(uint32_t, int, uint32_t, uint32_t, void*)>(gl, "glGetTexImage");
    const auto error = gl_entry<uint32_t(WINAPI*)()>(gl, "glGetError");
    const auto expected = atlas.copy_page_coverage(0);
    SFH_REQUIRE(expected && expected->size() == size_t(2048) * 2048 * 4);
    const auto prior = new_texture();
    SFH_REQUIRE(send<ObjcId>(part(run).proxy, "texture"));
    SFH_REQUIRE(atlas.pending_uploads(0) == 0 && DynamicFontAtlas::bound_texture_2d() == prior);
    std::vector<uint8_t> actual(expected->size());
    bind_texture(texture_2d, texture_name);
    read(texture_2d, 0, 0x1908, 0x1401, actual.data());
    SFH_REQUIRE(error() == 0);
    require_dynamic_rgba_pixels(actual, *expected, atlas.header().uv_scale);
    if (lcd) check_render(gl);
    gate.disable();
    SFH_REQUIRE(gate.wait_idle(1000) && hooks.release_cached_proxies_after_idle());
    release(run);
    SFH_REQUIRE(!texture_name);
    delete_textures(1, &prior);
    SFH_REQUIRE(current(nullptr, nullptr) && destroy(context));
    SFH_REQUIRE(ReleaseDC(hwnd, dc) && DestroyWindow(hwnd));
}

void check_drain(FontHookState& hooks, HookGate& gate, HookTransaction& transaction) {
    const auto sel = runtime().selector(run_name);
    const auto captured = typed_imp<decltype(&font_run_hook)>(runtime().lookup(runtime().object_class(font), sel));
    const uint16_t han[]{u'丹'};
    gate.disable();
    for (bool dealloc : {true, false}) {
        std::binary_semaphore entered{0}, resume{0};
        block = [&] {
            entered.release();
            resume.acquire();
        };
        std::thread worker([&] {
            if (dealloc) send(data, "dealloc");
            else SFH_REQUIRE(captured(font, sel, han, 1, 0) == font);
        });
        SFH_REQUIRE(entered.try_acquire_for(std::chrono::seconds{5}));
        if (!dealloc) SFH_REQUIRE(transaction.rollback());
        SFH_REQUIRE(!gate.wait_idle(0));
        resume.release();
        worker.join();
        block = {};
        SFH_REQUIRE(gate.wait_idle(1000));
    }
    hooks.retire_after_rollback();
    const auto before = delegates;
    SFH_REQUIRE(captured(font, sel, han, 1, 0) == font && delegates == before + 1);
    SFH_REQUIRE(hooks.identities().find(data));
    const auto freed = deallocations;
    font_data_dealloc_hook(data, runtime().selector("dealloc"));
    SFH_REQUIRE(deallocations == freed + 1);
    auto method_release = runtime().find_method(runtime().object_class(font), runtime().selector("release"));
    method_release->encoding = "v8@0:4";
    SFH_REQUIRE(!hooks.release_cached_proxies_after_idle());
    method_release->encoding = "Vv8@0:4";
}

void startup(FontHookState& hooks, DynamicFontAtlasOptions options, bool lazy) {
    options.primary.file = config_dir / L"font-shared/京華老宋体GB.ttf";
    options.calibration = DynamicFontCalibration{86.f, -7.466f};
    const auto game = test::game_directory();
    if (lazy) {
        for (auto name : vector_font_profiles) SFH_REQUIRE(hooks.bind_lazy_dynamic_atlas(name, options, game));
    } else {
        const auto originals = load_original_western_fonts(game);
        SFH_REQUIRE(originals);
        for (auto name : vector_font_profiles) {
            const auto& original = (*originals)[vector_font_profile_index(name)];
            auto atlas = DynamicFontAtlas::create(options, {*original.master, original.coverage});
            SFH_REQUIRE(hooks.bind_dynamic_atlas(name, original.master, std::move(atlas)));
        }
    }
}
} // namespace

SFH_TEST(font_hook_dynamic_runtime_child) {
    char value[32]{};
    if (!GetEnvironmentVariableA("SFH_DYNAMIC_HOOK_CHILD", value, sizeof(value))) return;
    const std::string_view mode(value);
    StubRuntime rt;
    add_game(mode);
    auto api = rt.api();
    RuntimeBridge bridge(api);
    ProxyRegistry proxies(api);
    auto cls = register_proxy_class(bridge, proxies);
    SFH_REQUIRE(cls);
    const auto config = settings(mode);
    HookGate gate;
    LocaleState locale({});
    SharedDeallocHub labels;
    DpiWindowHookState windows(api, config, &locale);
    const auto entry = rt.find_method(rt.object_class(font), rt.selector(run_name));
    const auto init = rt.find_method(rt.object_class(data), rt.selector(init_name));
    const auto original_init = init->implementation;
    if (mode == "failure") {
        FontHookState invalid(api, labels, windows, config, proxies, cls);
        const auto encoding = std::exchange(entry->encoding, "v8@0:4");
        SFH_REQUIRE(!invalid.prepare(bridge, gate));
        entry->encoding = encoding;
        api.method_setImplementation = [](ObjcMethod method, Imp imp) -> Imp {
            const auto old = std::exchange(method->implementation, imp);
            return imp == callback_imp(&font_run_hook) ? nullptr : old;
        };
    }
    FontHookState hooks(api, labels, windows, config, proxies, cls, nullptr, &locale);
    DynamicFontAtlasOptions options;
    options.primary.file = config_dir / L"font-shared/ChillDuanHeiSongPro_Regular.otf";
    options.calibration = DynamicFontCalibration{mode == "lcd" ? 50.f : 48.f, 0};
    if (mode == "lcd") {
        options.italic = true;
        options.subpixel = FontSubpixel::rgb;
    }
    DynamicFontAtlas* atlas{};
    const bool profiles = mode == "eager" || mode == "lazy";
    if (profiles) startup(hooks, options, mode == "lazy");
    else if (mode == "lazy_missing") SFH_REQUIRE(hooks.bind_lazy_dynamic_atlas("Baskerville", options, L"out/absent"));
    else {
        const auto western = western_font();
        const std::vector<uint8_t> coverage(1024 * 1024, 100);
        auto created = DynamicFontAtlas::create(options, {*western, coverage});
        atlas = created.get();
        SFH_REQUIRE(atlas && hooks.bind_dynamic_atlas("Baskerville", western, std::move(created)));
    }
    SFH_REQUIRE(windows.prepare(bridge, gate));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    HookTransaction transaction(api);
    SFH_REQUIRE(windows.stage(transaction));
    if (mode == "failure") {
        SFH_REQUIRE(!hooks.stage(transaction) && transaction.rollback());
        SFH_REQUIRE(entry->implementation == callback_imp(&original_run));
        SFH_REQUIRE(init->implementation == original_init);
        SFH_REQUIRE(make_run(u"丹") == font && delegates == 1);
        hooks.retire_after_rollback();
        windows.retire_after_rollback();
        return;
    }
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(entry->implementation == callback_imp(&font_run_hook));
    SFH_REQUIRE(init->implementation == callback_imp(&font_data_init_hook));
    gate.enable();
    const ObjcObjects objects(api);
    const std::array<std::byte, 3> bytes{};
    SFH_REQUIRE(objects.init_font_data(data, objects.string_with_utf8(face), objects.data_with_bytes(bytes)) == data);
    SFH_REQUIRE(hooks.identities().find(data) == face);
    if (profiles) {
        for (auto name : vector_font_profiles) SFH_REQUIRE(hooks.mapping_enabled(name));
    } else if (mode == "lazy_missing") {
        SFH_REQUIRE(hooks.mapping_enabled(face) && make_run(u"A丹") == font && !hooks.mapping_enabled(face));
    } else if (mode == "locale") check_locale(locale);
    else if (mode == "jis") check_lines(*atlas);
    else if (mode == "bold" || mode == "bold_italic") check_style(locale, mode);
    else if (mode == "retina" || mode == "dpi_off") check_dpi(mode == "retina");
    else if (mode == "gl") check_angle(hooks, gate, *atlas);
    else if (mode == "lcd" || mode == "wgl") check_wgl(hooks, gate, *atlas, mode == "lcd");
    else {
        check_routes(hooks);
        check_drain(hooks, gate, transaction);
    }
    gate.disable();
    SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
    hooks.retire_after_rollback();
    windows.retire_after_rollback();
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(entry->implementation == callback_imp(&original_run));
    SFH_REQUIRE(init->implementation == original_init);
    for (const auto& item : references) SFH_REQUIRE(item.second == 0);
}

SFH_TEST(font_hook_render_refresh_switches_language_and_preserves_mixed_runs) {
    child(L"locale");
}

SFH_TEST(font_hook_h5_runs_in_isolated_runtime) {
    child(L"jis");
}

SFH_TEST(font_hook_dynamic_routes_without_context_and_falls_back_as_run) {
    for (auto mode : {L"cpu", L"lazy_missing", L"failure"}) child(mode);
}

SFH_TEST(font_hooks_markup_italic_applies_configured_body_style_only_in_chinese) {
    for (auto mode : {L"bold", L"bold_italic"}) child(mode);
}

SFH_TEST(font_hook_h8_routes_and_emphasis) {
    for (auto mode : {L"retina", L"dpi_off", L"lcd"}) child(mode);
}

SFH_TEST(font_hook_dynamic_wgl_reads_back_rgba_page) {
    child(L"wgl");
}

SFH_TEST(font_hook_dynamic_draw_uploads_game_texture_and_keeps_it_with_run) {
    auto game = test::game_directory();
    if (std::filesystem::exists(game / L"libEGL.dll") && std::filesystem::exists(game / L"libGLESv2.dll")) child(L"gl");
}

SFH_TEST(font_hook_nine_profiles_startup) {
    for (auto mode : {L"eager", L"lazy"}) child(mode);
}
