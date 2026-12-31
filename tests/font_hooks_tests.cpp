#include "sfh/dynamic_font_atlas.h"
#include "sfh/font_hooks.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/objc_objects.h"
#include "native_test_paths.h"
#include "test_framework.h"

#include <Windows.h>
#include <psapi.h>

#include <cstddef>
#include <cstdint>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <bit>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace sfh {
extern thread_local ULONGLONG motion_test_time;
extern thread_local unsigned test_window_dpi;
}

namespace {

using Bytes = std::vector<std::byte>;

template <typename Pointer>
Pointer pointer_at(uintptr_t value) {
    return reinterpret_cast<Pointer>(value);
}

template <typename Function>
sfh::Imp as_imp(Function function) {
    static_assert(sizeof(Function) == sizeof(sfh::Imp));
    return std::bit_cast<sfh::Imp>(function);
}

struct H5Point { float x{}, y{}; };
struct RenderTransform { float a, b, c, d, tx, ty; };
struct RenderColor { float rgba[4]; };
struct TileView { sfh::ObjcId background; H5Point extent; };
struct TileBounds { H5Point origin, size; };

struct H5Run {
    sfh::ObjcClass isa{};
    void* data{};
    uint32_t start{}, end{};
    H5Point origin{};
    float* positions{};
    char data_storage{};
    sfh::ObjcId proxy{};
    int references{};
    RenderColor color{};
    sfh::ObjcId url{}, image{};
};

struct H5Label {
    sfh::ObjcClass isa{};
    sfh::ObjcId runs{};
    float width{};
    H5Point cursor{};
    sfh::ObjcId style{};
    uint32_t line_count{};
};

struct H5Fake {
    H5Run run, rebuilt;
    std::array<H5Run, 4> split_runs;
    H5Label label;
    std::vector<sfh::ObjcId> line_runs;
    std::vector<int16_t> kerning;
    bool capture{true};
    bool bad_method{}, bad_ivar{};
    bool has_positions{};
    int splits{}, deallocations{}, finishes{}, replacements{};
    std::vector<float> split_widths;
    float finished_cursor_x{};
    uint32_t original_split_at{}, retried_split_at{};
    int alignment{};
    RenderTransform rendered{};
    H5Point tile_size{};
    float screen_scale{}, parent_scale{1.f}, root_scale{1.f};
    TileBounds screen_bounds{}, application_frame{};
    H5Point pointer{}, wheel{};
    std::function<void()> layout;
    int label_deallocations{};
    float rendered_opacity{};
    std::function<void()> check_blend;
    std::function<void(RenderTransform)> draw_label;
    int relayouts{};
    bool drawing_label{};
    std::array<int, 40> page_references{};
    bool multi_page{};
};

H5Fake* h5_fake{};

enum : uintptr_t {
    h5_split = 32, h5_finish, h5_dealloc, h5_count, h5_at, h5_replace, h5_alignment,
    h8_render, font_data_dealloc, p2_label_render, p2_invalidate_layout, r2_init_run,
    label_dealloc, view_draw, image_draw, flight_bounds, get_url, set_url, get_image, set_image,
    main_screen, screen_scale, set_screen, window_update, touch_location, mouse_hover, map_wheel,
    layout_text, view_transform, parent_view, h5_method_limit,
};

constexpr uintptr_t h5_label_class = 119, h5_array_class = 120, h5_style_class = 121;

sfh::ObjcId h5_id(void* object) {
    return reinterpret_cast<sfh::ObjcId>(object);
}

int* page_references(sfh::ObjcId object) {
    if (h5_fake && h5_fake->multi_page) {
        for (auto& count : h5_fake->page_references)
            if (object == h5_id(&count)) return &count;
    }
    return nullptr;
}

H5Run* h5_get_run(sfh::ObjcId object) {
    if (!h5_fake) return nullptr;
    if (object == h5_id(&h5_fake->run)) return &h5_fake->run;
    if (object == h5_id(&h5_fake->rebuilt)) return &h5_fake->rebuilt;
    for (auto& run : h5_fake->split_runs) {
        if (object == h5_id(&run)) return &run;
    }
    return nullptr;
}

int object_lookup_calls{};
int object_release_calls{};
int original_run_calls{};
int original_dealloc_calls{};
int proxy_alloc_calls{};
int proxy_init_calls{};
int proxy_retain_count{};
int run_retain_count{};
int autorelease_calls{};
int observed_glyph_calls{};
int super_lookup_calls{};
int stale_init_calls{};
int stale_run_calls{};
int texture_getter_calls{};
int super_texture_lookup_calls{};
int texture_retain_count{};
int proxy_texture_calls_to_emit{};
bool dynamic_texture_class{};
uint32_t (*generate_test_texture)(){};
void (*delete_test_texture)(uint32_t){};
uint32_t dynamic_texture_name{};
int dynamic_texture_retain_count{};
int dynamic_texture_creations{};
int dynamic_texture_width{};
int dynamic_texture_height{};
int method_set_calls{};
int fail_method_set_call{};
int font_data_add_calls{};
bool bad_release_encoding{};
bool bad_run_init_encoding{};
bool bad_point_size_encoding{};
bool emit_glyph_calls{};
bool reenter_run_hook{};
bool proxy_class_registered{};
bool stale_pre_read_imps{};
bool fail_font_data_add{};
bool invoke_dealloc_during_add{};
bool bad_texture_encoding{};
bool block_original_run{};
bool block_original_dealloc{};
bool missing_super_texture_imp{};
bool fail_page_proxy_init{};
bool missing_marker_class{};
const char* utf8_value{"Baskerville"};
sfh::ObjcId object_argument{};
sfh::ObjcId font_data_result{};
sfh::ObjcId run_proxy{};
sfh::ObjcId second_run_proxy{};
bool allocate_second_run{};
sfh::ObjcId super_texture_value{};
float size_argument{};
float point_size_value{18.0f};
float kerning_argument{};
uint32_t length_argument{};
std::array<sfh::Imp, h5_method_limit> hook_methods{};
float marker_factory_size{};
bool nested_marker_style{};
using MarkerFactoryFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, float);
sfh::ObjcId original_marker_factory(sfh::ObjcId self, sfh::Selector, sfh::ObjcId, float size) {
    marker_factory_size = size;
    return self;
}
void original_marker_style(sfh::ObjcId self, sfh::Selector command) {
    if (nested_marker_style) {
        nested_marker_style = false;
        std::bit_cast<void (*)(sfh::ObjcId, sfh::Selector)>(hook_methods[22])(self, command);
    }
    std::bit_cast<MarkerFactoryFn>(hook_methods[23])(self, nullptr, nullptr, 10.0f);
}
std::string program_fragment;
sfh::ObjcId original_program(sfh::ObjcId self, sfh::Selector, const char*, const char* fragment, int) {
    program_fragment = fragment;
    return self;
}
std::array<sfh::Imp, 21> proxy_methods{};
std::vector<uintptr_t> method_set_order;
std::vector<uint32_t> observed_codepoints;
std::vector<sfh::Glyph> observed_glyphs;
std::vector<uint8_t> observed_tokens;
uint16_t observed_atlas_size{};
float observed_uv_scale{};
std::vector<std::string> class_lookup_names;
HANDLE blocked_run_entered{};
HANDLE blocked_run_release{};
sfh::ObjcId blocked_run_result{};
HANDLE blocked_dealloc_entered{};
HANDLE blocked_dealloc_release{};
sfh::ObjcClass added_font_data_class{};
sfh::Selector added_font_data_selector{};
std::string added_font_data_encoding;

std::vector<uint32_t> observed_visible_codepoints() {
    std::vector<uint32_t> visible;
    for (const auto codepoint : observed_codepoints) {
        if (codepoint != 0x200Bu) visible.push_back(codepoint);
    }
    return visible;
}

sfh::Selector object_selector(const char* name) {
    if (std::strcmp(name, "stringWithUTF8String:") == 0) return pointer_at<sfh::Selector>(1);
    if (std::strcmp(name, "dataWithBytes:length:") == 0) return pointer_at<sfh::Selector>(2);
    if (std::strcmp(name, "alloc") == 0) return pointer_at<sfh::Selector>(3);
    if (std::strcmp(name, "initWithName:data:") == 0) return pointer_at<sfh::Selector>(4);
    if (std::strcmp(name, "initWithData:pointSize:kerning:glyphs:length:") == 0) {
        return pointer_at<sfh::Selector>(5);
    }
    if (std::strcmp(name, "autorelease") == 0) return pointer_at<sfh::Selector>(6);
    if (std::strcmp(name, "release") == 0) return pointer_at<sfh::Selector>(7);
    if (std::strcmp(name, "UTF8String") == 0) return pointer_at<sfh::Selector>(8);
    if (std::strcmp(name, "runForChars:size:kerning:") == 0) return pointer_at<sfh::Selector>(9);
    if (std::strcmp(name, "dealloc") == 0) return pointer_at<sfh::Selector>(10);
    if (std::strcmp(name, "header") == 0) return pointer_at<sfh::Selector>(11);
    if (std::strcmp(name, "texture") == 0) return pointer_at<sfh::Selector>(12);
    if (std::strcmp(name, "dataForGlyph:") == 0) return pointer_at<sfh::Selector>(13);
    if (std::strcmp(name, "kerningForGlyph1:glyph2:") == 0) return pointer_at<sfh::Selector>(14);
    if (std::strcmp(name, "glyphForChar:") == 0) return pointer_at<sfh::Selector>(15);
    if (std::strcmp(name, "charForGlyph:") == 0) return pointer_at<sfh::Selector>(16);
    if (std::strcmp(name, "isWordBreak:") == 0) return pointer_at<sfh::Selector>(17);
    if (std::strcmp(name, "isLineBreak:") == 0) return pointer_at<sfh::Selector>(18);
    if (std::strcmp(name, "retain") == 0) return pointer_at<sfh::Selector>(19);
    if (std::strcmp(name, "pointSize") == 0) return pointer_at<sfh::Selector>(20);
    if (std::strcmp(name, "initWithVertex:fragment:mask:") == 0) return pointer_at<sfh::Selector>(21);
    if (std::strcmp(name, "restyleIfNeeded") == 0) return pointer_at<sfh::Selector>(22);
    if (std::strcmp(name, "fontWithName:size:") == 0) return pointer_at<sfh::Selector>(23);
    if (std::strcmp(name, "italic") == 0) return pointer_at<sfh::Selector>(24);
    if (std::strcmp(name, "bold") == 0) return pointer_at<sfh::Selector>(25);
    if (std::strcmp(name, "normal") == 0) return pointer_at<sfh::Selector>(26);
    if (std::strcmp(name, "boldItalic") == 0) return pointer_at<sfh::Selector>(27);
    if (std::strcmp(name, "initWithName:target:") == 0) return pointer_at<sfh::Selector>(28);
    if (std::strcmp(name, "name") == 0) return pointer_at<sfh::Selector>(29);
    if (std::strcmp(name, "fixWidth:height:") == 0) return pointer_at<sfh::Selector>(30);
    if (std::strcmp(name, "init") == 0) return pointer_at<sfh::Selector>(31);
    return nullptr;
}

sfh::ObjcClass object_class(const char* name) {
    if (name) class_lookup_names.emplace_back(name);
    if (std::strcmp(name, "NSString") == 0) return pointer_at<sfh::ObjcClass>(101);
    if (std::strcmp(name, "NSData") == 0) return pointer_at<sfh::ObjcClass>(102);
    if (std::strcmp(name, "AP_Font_Data") == 0) return pointer_at<sfh::ObjcClass>(111);
    if (std::strcmp(name, "UIFont") == 0) return pointer_at<sfh::ObjcClass>(112);
    if (std::strcmp(name, "AP_Font_Run") == 0) return pointer_at<sfh::ObjcClass>(113);
    if (std::strcmp(name, "AP_GLProgram") == 0) return pointer_at<sfh::ObjcClass>(114);
    if (!missing_marker_class && std::strcmp(name, "MapMarkerView") == 0) {
        return pointer_at<sfh::ObjcClass>(115);
    }
    if (dynamic_texture_class && std::strcmp(name, "AP_GLTexture") == 0) {
        return pointer_at<sfh::ObjcClass>(117);
    }
    if (dynamic_texture_class && std::strcmp(name, "NSObject") == 0) {
        return pointer_at<sfh::ObjcClass>(118);
    }
    if (hook_methods[24] && std::strcmp(name, "INKMarkupFontSet") == 0) {
        return pointer_at<sfh::ObjcClass>(116);
    }
    return nullptr;
}

sfh::ObjcClass object_get_class(sfh::ObjcId object) {
    if (object == pointer_at<sfh::ObjcId>(401)) return pointer_at<sfh::ObjcClass>(111);
    if (object == pointer_at<sfh::ObjcId>(402)) return pointer_at<sfh::ObjcClass>(112);
    if (object == pointer_at<sfh::ObjcId>(303)) return pointer_at<sfh::ObjcClass>(103);
    if (object == pointer_at<sfh::ObjcId>(304)) return pointer_at<sfh::ObjcClass>(113);
    if (object == pointer_at<sfh::ObjcId>(307)) return pointer_at<sfh::ObjcClass>(113);
    if (object == pointer_at<sfh::ObjcId>(306)) return pointer_at<sfh::ObjcClass>(117);
    return pointer_at<sfh::ObjcClass>(200);
}

sfh::ObjcMethod object_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (selector == object_selector("runForChars:size:kerning:") &&
        cls != pointer_at<sfh::ObjcClass>(112)) {
        return nullptr;
    }
    if (cls == pointer_at<sfh::ObjcClass>(111) && selector == object_selector("dealloc") &&
        hook_methods[font_data_dealloc]) return pointer_at<sfh::ObjcMethod>(font_data_dealloc);
    return pointer_at<sfh::ObjcMethod>(reinterpret_cast<uintptr_t>(selector));
}

std::filesystem::path make_hook_config_root(std::string_view font_scale = "1.0",
                                            std::string_view body_italic_style = "bold",
                                            const wchar_t* directory = nullptr) {
    const auto root = std::filesystem::temp_directory_path() / (directory ? directory : L"sfh_task7_hook_config");
    std::error_code error;
    if (!directory) std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / L"mods", error);
    std::filesystem::create_directories(root / L"fonts", error);
    std::ofstream output(root / L"mods" / L"SorceryFontHook.ini", std::ios::binary);
    output << "[general]\nfont_scale=" << font_scale << "\nbody_italic_style=" << body_italic_style << '\n';
    if (directory) output << "typography_mode=strict\n";
    output << "font_root=fonts\nmax_resource_bytes=1048576\n"
              "[fonts]\nBaskerville=zh_Baskerville\nHelvetica=zh_Helvetica\n";
    return root;
}

const char* object_encoding(sfh::ObjcMethod method) {
    switch (reinterpret_cast<uintptr_t>(method)) {
    case 1: return "@12@0:4r*8";
    case 2: return "@16@0:4r^v8I12";
    case 3: return "@8@0:4";
    case 4: return "@16@0:4@8@12";
    case 5: return bad_run_init_encoding ? "@24@0:4@8f12f16*20" :
        "@28@0:4@8f12f16*20I24";
    case 6: return "@8@0:4";
    case 7: return bad_release_encoding ? "v12@0:4I8" : "Vv8@0:4";
    case 8: return "r*8@0:4";
    case 9: return "@20@0:4^S8I12f16";
    case 10:
    case font_data_dealloc: return "v8@0:4";
    case 11: return "r^{Header=[8c]ssssssssf[2s]}8@0:4";
    case 12: return bad_texture_encoding ? "v8@0:4" : "@8@0:4";
    case 13: return "r^{Glyph=IsssssSS}12@0:4C8";
    case 14: return "s16@0:4C8C12";
    case 15: return "C12@0:4I8";
    case 16: return "I12@0:4C8";
    case 17: return "i12@0:4C8";
    case 18: return "i12@0:4C8";
    case 19: return "@8@0:4";
    case 20: return bad_point_size_encoding ? "d8@0:4" : "f8@0:4";
    case 21: return "@20@0:4r*8r*12i16";
    case 22: return "v8@0:4";
    case 23: return "@16@0:4@8f12";
    case 24:
    case 25:
    case 26:
    case 27: return "@8@0:4";
    case 28: return "@16@0:4@8I12";
    case 29: return "I8@0:4";
    case 30: return "v16@0:4i8i12";
    case 31: return "@8@0:4";
    default: return nullptr;
    }
}

sfh::ObjcId return_string(sfh::ObjcId, sfh::Selector, const char*) {
    return pointer_at<sfh::ObjcId>(301);
}

sfh::ObjcId return_data(sfh::ObjcId, sfh::Selector, const void*, uint32_t length) {
    length_argument = length;
    return pointer_at<sfh::ObjcId>(302);
}

sfh::ObjcId return_alloc(sfh::ObjcId receiver, sfh::Selector) {
    if (receiver == reinterpret_cast<sfh::ObjcId>(pointer_at<sfh::ObjcClass>(113))) {
        if (h5_fake) {
            auto& run = h5_fake->run.references == 0 ? h5_fake->run : h5_fake->rebuilt;
            SFH_REQUIRE(run.references == 0);
            run.isa = pointer_at<sfh::ObjcClass>(113);
            run.references = 1;
            return h5_id(&run);
        }
        if (allocate_second_run) return pointer_at<sfh::ObjcId>(307);
        run_retain_count = 1;
        return pointer_at<sfh::ObjcId>(304);
    }
    if (receiver == reinterpret_cast<sfh::ObjcId>(pointer_at<sfh::ObjcClass>(117))) {
        dynamic_texture_retain_count = 1;
        return pointer_at<sfh::ObjcId>(306);
    }
    ++proxy_alloc_calls;
    if (h5_fake && h5_fake->multi_page) {
        auto& references = h5_fake->page_references.at(proxy_alloc_calls - 1);
        references = 1;
        return h5_id(&references);
    }
    proxy_retain_count = 1;
    return pointer_at<sfh::ObjcId>(303);
}

sfh::ObjcId return_font_data(sfh::ObjcId self, sfh::Selector, sfh::ObjcId name,
                             sfh::ObjcId) {
    if (self == pointer_at<sfh::ObjcId>(303)) ++proxy_init_calls;
    object_argument = name;
    return font_data_result ? font_data_result : self;
}

sfh::ObjcId return_init(sfh::ObjcId self, sfh::Selector) {
    if (fail_page_proxy_init) {
        --proxy_retain_count;
        return nullptr;
    }
    return self;
}

sfh::ObjcId return_font_run(sfh::ObjcId self, sfh::Selector, sfh::ObjcId data,
                            float size, float kerning, const char* tokens, uint32_t length) {
    object_argument = data;
    if (self == pointer_at<sfh::ObjcId>(307)) second_run_proxy = data;
    else run_proxy = data;
    if (auto* count = page_references(data)) ++*count;
    else ++proxy_retain_count;
    size_argument = size;
    kerning_argument = kerning;
    length_argument = length;
    if (h5_fake) {
        auto* run = h5_get_run(self);
        SFH_REQUIRE(run);
        auto& fake = *h5_fake;
        run->data = &run->data_storage;
        run->start = 0;
        run->end = length;
        run->origin = {};
        run->positions = nullptr;
        run->proxy = data;
        static const auto glyph_selector = object_selector("dataForGlyph:");
        static const auto kern_selector = object_selector("kerningForGlyph1:glyph2:");
        using GlyphFn = const sfh::Glyph* (*)(sfh::ObjcId, sfh::Selector, uint8_t);
        using KernFn = int16_t (*)(sfh::ObjcId, sfh::Selector, uint8_t, uint8_t);
        const auto glyph_for = std::bit_cast<GlyphFn>(proxy_methods[13]);
        const auto kern_for = std::bit_cast<KernFn>(proxy_methods[14]);
        if (fake.capture) {
            observed_codepoints.clear();
            observed_glyphs.clear();
            observed_tokens.assign(tokens, tokens + length);
            fake.kerning.clear();
        }
        for (uint32_t index = 0; index < length; ++index) {
            const auto token = static_cast<uint8_t>(tokens[index]);
            const auto* glyph = glyph_for(data, glyph_selector, token);
            if (glyph && fake.capture) {
                observed_codepoints.push_back(glyph->codepoint);
                observed_glyphs.push_back(*glyph);
            }
            if (index != 0) {
                const auto previous = static_cast<uint8_t>(tokens[index - 1]);
                const auto kern = kern_for(data, kern_selector, previous, token);
                if (fake.capture) fake.kerning.push_back(kern);
            }
        }
    } else if (emit_glyph_calls) {
        const auto* header = sfh::proxy_header(data, object_selector("header"));
        observed_atlas_size = header ? header->atlas_size : 0;
        observed_uv_scale = header ? header->uv_scale : 0.0f;
        observed_glyphs.clear();
        observed_tokens.assign(tokens, tokens + length);
        using GlyphFn = const sfh::Glyph* (*)(sfh::ObjcId, sfh::Selector, uint8_t);
        const auto selector = object_selector("dataForGlyph:");
        const auto implementation = proxy_methods[13];
        for (uint32_t index = 0; implementation && index < length; ++index) {
            const auto* glyph = std::bit_cast<GlyphFn>(implementation)(
                data, selector, static_cast<uint8_t>(tokens[index]));
            ++observed_glyph_calls;
            if (glyph) {
                observed_codepoints.push_back(glyph->codepoint);
                observed_glyphs.push_back(*glyph);
            }
        }
    }
    for (int call = 0; call < proxy_texture_calls_to_emit; ++call) {
        SFH_REQUIRE(sfh::proxy_texture(data, object_selector("texture")) == nullptr);
    }
    if (reenter_run_hook) {
        reenter_run_hook = false;
        const uint16_t nested[] = {uint16_t(u'A'), 0};
        SFH_REQUIRE(sfh::font_run_hook(pointer_at<sfh::ObjcId>(402),
            object_selector("runForChars:size:kerning:"), nested, 1, 0.0f)
            == pointer_at<sfh::ObjcId>(500));
    }
    return self;
}

sfh::ObjcId return_autorelease(sfh::ObjcId self, sfh::Selector) {
    ++autorelease_calls;
    return self;
}
void original_dealloc(sfh::ObjcId, sfh::Selector) {
    ++original_dealloc_calls;
    if (block_original_dealloc) {
        SetEvent(blocked_dealloc_entered);
        WaitForSingleObject(blocked_dealloc_release, INFINITE);
    }
}
sfh::ObjcId stale_init(sfh::ObjcId self, sfh::Selector, sfh::ObjcId, sfh::ObjcId) {
    ++stale_init_calls;
    return self;
}
sfh::ObjcId return_retain(sfh::ObjcId self, sfh::Selector) {
    if (auto* run = h5_get_run(self)) ++run->references;
    if (self == pointer_at<sfh::ObjcId>(305)) ++texture_retain_count;
    if (self == pointer_at<sfh::ObjcId>(306)) ++dynamic_texture_retain_count;
    return self;
}
sfh::ObjcId return_super_texture(sfh::ObjcId, sfh::Selector) {
    ++texture_getter_calls;
    return super_texture_value;
}
sfh::ObjcId stale_run(sfh::ObjcId, sfh::Selector, const uint16_t*, uint32_t, float) {
    ++stale_run_calls;
    return pointer_at<sfh::ObjcId>(501);
}

void count_release(sfh::ObjcId self, sfh::Selector) {
    ++object_release_calls;
    if (auto* count = page_references(self)) {
        SFH_REQUIRE(*count > 0);
        if (--*count == 0) sfh::proxy_dealloc(self, object_selector("dealloc"));
        return;
    }
    if (auto* run = h5_get_run(self)) {
        SFH_REQUIRE(run->references > 0);
        if (--run->references == 0) {
            using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
            std::bit_cast<DeallocFn>(hook_methods[h5_dealloc])(self, object_selector("dealloc"));
            if (run->proxy) count_release(run->proxy, object_selector("release"));
            run->proxy = nullptr;
        }
    } else if (self == pointer_at<sfh::ObjcId>(304)) {
        --run_retain_count;
        if (run_proxy) {
            --proxy_retain_count;
            if (proxy_retain_count == 0 && hook_methods[10]) {
                if (proxy_class_registered) {
                    sfh::proxy_dealloc(run_proxy, object_selector("dealloc"));
                } else {
                    using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
                    std::bit_cast<DeallocFn>(hook_methods[10])(
                        run_proxy, object_selector("dealloc"));
                }
            }
        }
        run_proxy = nullptr;
    } else if (self == pointer_at<sfh::ObjcId>(307)) {
        const auto proxy = second_run_proxy;
        second_run_proxy = nullptr;
        count_release(proxy, object_selector("release"));
    } else if (self == pointer_at<sfh::ObjcId>(303)) {
        --proxy_retain_count;
        if (proxy_retain_count == 0 && hook_methods[10]) {
            if (proxy_class_registered) {
                sfh::proxy_dealloc(self, object_selector("dealloc"));
            } else {
                using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
                std::bit_cast<DeallocFn>(hook_methods[10])(
                    self, object_selector("dealloc"));
            }
        }
    } else if (self == pointer_at<sfh::ObjcId>(305)) {
        --texture_retain_count;
    } else if (self == pointer_at<sfh::ObjcId>(306)) {
        if (--dynamic_texture_retain_count == 0) {
            if (dynamic_texture_name && delete_test_texture) delete_test_texture(dynamic_texture_name);
            dynamic_texture_name = 0;
        }
    }
}

sfh::ObjcId return_dynamic_texture(sfh::ObjcId self, sfh::Selector, sfh::ObjcId, uint32_t target) {
    SFH_REQUIRE(target == 0x0DE1u);
    ++dynamic_texture_creations;
    dynamic_texture_name = generate_test_texture ? generate_test_texture() : 0;
    return self;
}

uint32_t return_dynamic_texture_name(sfh::ObjcId, sfh::Selector) { return dynamic_texture_name; }

void record_dynamic_texture_size(sfh::ObjcId, sfh::Selector, int width, int height) {
    dynamic_texture_width = width;
    dynamic_texture_height = height;
}
const char* return_utf8(sfh::ObjcId self, sfh::Selector) {
    return self == pointer_at<sfh::ObjcId>(507) ? "Journal" : utf8_value;
}
float return_point_size(sfh::ObjcId, sfh::Selector) { return point_size_value; }

sfh::ObjcId original_run(sfh::ObjcId, sfh::Selector, const uint16_t*, uint32_t, float) {
    ++original_run_calls;
    if (block_original_run) {
        SetEvent(blocked_run_entered);
        WaitForSingleObject(blocked_run_release, INFINITE);
    }
    return pointer_at<sfh::ObjcId>(500);
}

DWORD WINAPI call_blocked_run(void*) {
    const uint16_t text[] = {0x4E39u, 0};
    blocked_run_result = sfh::font_run_hook(pointer_at<sfh::ObjcId>(402),
        object_selector("runForChars:size:kerning:"), text, 1, 1.5f);
    return 0;
}

DWORD WINAPI call_blocked_dealloc(void*) {
    sfh::font_data_dealloc_hook(pointer_at<sfh::ObjcId>(401), object_selector("dealloc"));
    return 0;
}


sfh::Imp object_method_implementation(sfh::ObjcMethod method) {
    const auto index = reinterpret_cast<uintptr_t>(method);
    if (stale_pre_read_imps) {
        if (index == 4) return as_imp(&stale_init);
        if (index == 9) return as_imp(&stale_run);
    }
    return hook_methods[index];
}

sfh::Imp set_object_method(sfh::ObjcMethod method, sfh::Imp replacement) {
    ++method_set_calls;
    method_set_order.push_back(reinterpret_cast<uintptr_t>(method));
    if (method_set_calls == fail_method_set_call) return nullptr;
    const auto index = reinterpret_cast<uintptr_t>(method);
    const auto original = hook_methods[index];
    hook_methods[index] = replacement;
    return original;
}

sfh::ObjcIvar object_ivar(sfh::ObjcClass cls, const char* name) {
    if (cls != pointer_at<sfh::ObjcClass>(112)) return nullptr;
    if (std::strcmp(name, "_fontData") == 0) return pointer_at<sfh::ObjcIvar>(501);
    if (std::strcmp(name, "_fontName") == 0) return pointer_at<sfh::ObjcIvar>(502);
    return nullptr;
}

sfh::ObjcId object_get_ivar(sfh::ObjcId object, sfh::ObjcIvar ivar) {
    if (object == pointer_at<sfh::ObjcId>(404) && ivar == pointer_at<sfh::ObjcIvar>(502)) {
        return pointer_at<sfh::ObjcId>(507);
    }
    if (object != pointer_at<sfh::ObjcId>(402)) return nullptr;
    if (ivar == pointer_at<sfh::ObjcIvar>(501)) return pointer_at<sfh::ObjcId>(401);
    if (ivar == pointer_at<sfh::ObjcIvar>(502)) return pointer_at<sfh::ObjcId>(301);
    return nullptr;
}

sfh::Imp object_lookup(sfh::ObjcId receiver, sfh::Selector selector) {
    ++object_lookup_calls;
    switch (reinterpret_cast<uintptr_t>(selector)) {
    case 1: return as_imp(&return_string);
    case 2: return as_imp(&return_data);
    case 3: return as_imp(&return_alloc);
    case 4: return hook_methods[4] ? hook_methods[4] : as_imp(&return_font_data);
    case 5: return as_imp(&return_font_run);
    case 6: return as_imp(&return_autorelease);
    case 7: return as_imp(&count_release);
    case 8: return as_imp(&return_utf8);
    case 9: return hook_methods[9] ? hook_methods[9] : as_imp(&original_run);
    case 10:
        if (object_get_class(receiver) == pointer_at<sfh::ObjcClass>(111) &&
            hook_methods[font_data_dealloc]) {
            return hook_methods[font_data_dealloc];
        }
        return hook_methods[10] ? hook_methods[10] : as_imp(&original_dealloc);
    case 13: return proxy_methods[13];
    case 19: return as_imp(&return_retain);
    case 20: return as_imp(&return_point_size);
    case 24: return hook_methods[24];
    case 25: return hook_methods[25];
    case 26: return hook_methods[26];
    case 27: return hook_methods[27];
    case 28: return as_imp(&return_dynamic_texture);
    case 29: return as_imp(&return_dynamic_texture_name);
    case 30: return as_imp(&record_dynamic_texture_size);
    default: return nullptr;
    }
}

sfh::Imp object_lookup_super(sfh::ObjcSuper* super, sfh::Selector selector) {
    if (selector == object_selector("dealloc")) {
        ++super_lookup_calls;
        if (super->super_class == pointer_at<sfh::ObjcClass>(118)) return hook_methods[10];
        return hook_methods[font_data_dealloc] ? hook_methods[font_data_dealloc] : hook_methods[10];
    }
    if (selector == object_selector("texture")) {
        ++super_texture_lookup_calls;
        return missing_super_texture_imp ? nullptr : as_imp(&return_super_texture);
    }
    return nullptr;
}

sfh::ObjcClass allocate_proxy_class(sfh::ObjcClass, const char*, size_t) {
    return pointer_at<sfh::ObjcClass>(103);
}

sfh::ObjcBool add_proxy_method(sfh::ObjcClass cls, sfh::Selector selector,
                               sfh::Imp implementation, const char* encoding) {
    const auto index = reinterpret_cast<uintptr_t>(selector);
    if (index >= proxy_methods.size()) return 0;
    if (cls == pointer_at<sfh::ObjcClass>(103)) {
        proxy_methods[index] = implementation;
        return 1;
    }
    if (cls != pointer_at<sfh::ObjcClass>(111)) return 0;
    ++font_data_add_calls;
    added_font_data_class = cls;
    added_font_data_selector = selector;
    added_font_data_encoding = encoding ? encoding : "";
    if (fail_font_data_add || hook_methods[font_data_dealloc]) return 0;
    if (invoke_dealloc_during_add) {
        using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
        std::bit_cast<DeallocFn>(implementation)(pointer_at<sfh::ObjcId>(401), selector);
    }
    hook_methods[font_data_dealloc] = implementation;
    return 1;
}

void register_proxy_pair(sfh::ObjcClass) { proxy_class_registered = true; }
void dispose_proxy_pair(sfh::ObjcClass) {}

sfh::RuntimeApi object_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &object_class;
    api.sel_registerName = &object_selector;
    api.class_getSuperclass = [](sfh::ObjcClass cls) -> sfh::ObjcClass {
        return cls == pointer_at<sfh::ObjcClass>(111) ? pointer_at<sfh::ObjcClass>(118) : nullptr;
    };
    api.class_getInstanceMethod = &object_method;
    api.method_getImplementation = &object_method_implementation;
    api.method_getTypeEncoding = &object_encoding;
    api.method_setImplementation = &set_object_method;
    api.object_getClass = &object_get_class;
    api.class_getInstanceVariable = &object_ivar;
    api.object_getIvar = &object_get_ivar;
    api.objc_msg_lookup = &object_lookup;
    api.objc_msg_lookup_super = &object_lookup_super;
    api.objc_allocateClassPair = &allocate_proxy_class;
    api.class_addMethod = &add_proxy_method;
    api.objc_registerClassPair = &register_proxy_pair;
    api.objc_disposeClassPair = &dispose_proxy_pair;
    return api;
}

struct H5Ivar {
    const char* name;
    std::ptrdiff_t offset;
    const char* encoding;
};

constexpr H5Ivar h5_run_ivars[]{
    {"_runData", offsetof(H5Run, data), "^v"},
    {"_start", offsetof(H5Run, start), "I"},
    {"_end", offsetof(H5Run, end), "I"},
    {"_origin", offsetof(H5Run, origin), "{CGPoint=ff}"},
    {"_positions", offsetof(H5Run, positions), "^f"},
    {"_textColor", offsetof(H5Run, color), "(_GLKVector4=[4f])"},
    {"_image", offsetof(H5Run, image), "@"},
};

constexpr H5Ivar h5_label_ivars[]{
    {"_currentLineRuns", offsetof(H5Label, runs), "@"},
    {"_layoutWidth", offsetof(H5Label, width), "f"},
    {"_cursor", offsetof(H5Label, cursor), "{CGPoint=ff}"},
    {"_currentStyle", offsetof(H5Label, style), "@"},
    {"_numberOfLines", offsetof(H5Label, line_count), "I"},
};

sfh::ObjcId original_init_with_run(sfh::ObjcId self, sfh::Selector, sfh::ObjcId parent, int start, int end) {
    auto* child = h5_get_run(self);
    const auto* source = h5_get_run(parent);
    SFH_REQUIRE(child && source && child->references == 0);
    child->isa = source->isa;
    child->data = source->data;
    child->start = static_cast<uint32_t>(start);
    child->end = static_cast<uint32_t>(end);
    child->origin = source->origin;
    child->positions = source->positions;
    child->references = 1;
    return self;
}

sfh::ObjcId h5_original_split(sfh::ObjcId self, sfh::Selector, float width, sfh::ObjcId* leaving) {
    auto& fake = *h5_fake;
    auto* source = h5_get_run(self);
    SFH_REQUIRE(source && leaving && fake.splits < 2);
    auto& first = fake.split_runs[2 * fake.splits];
    auto& last = fake.split_runs[2 * fake.splits + 1];
    const auto split = fake.splits++ == 0 ? fake.original_split_at : fake.retried_split_at;
    fake.split_widths.push_back(width);
    *leaving = original_init_with_run(h5_id(&last), nullptr, self, split + 1, source->end);
    return original_init_with_run(h5_id(&first), nullptr, self, source->start, split);
}

void h5_original_dealloc(sfh::ObjcId self, sfh::Selector) {
    SFH_REQUIRE(h5_get_run(self));
    ++h5_fake->deallocations;
}

void h5_original_finish(sfh::ObjcId self, sfh::Selector) {
    SFH_REQUIRE(self == h5_id(&h5_fake->label));
    ++h5_fake->finishes;
    h5_fake->finished_cursor_x = h5_fake->label.cursor.x;
}

uint32_t h5_line_run_count(sfh::ObjcId self, sfh::Selector) {
    SFH_REQUIRE(self == h5_id(&h5_fake->line_runs));
    return static_cast<uint32_t>(h5_fake->line_runs.size());
}

sfh::ObjcId h5_line_run_at(sfh::ObjcId self, sfh::Selector, uint32_t index) {
    SFH_REQUIRE(self == h5_id(&h5_fake->line_runs));
    SFH_REQUIRE(index < h5_fake->line_runs.size());
    return h5_fake->line_runs[index];
}

void h5_replace_line_run(sfh::ObjcId self, sfh::Selector, uint32_t index, sfh::ObjcId run) {
    const auto previous = h5_line_run_at(self, nullptr, index);
    return_retain(run, nullptr);
    h5_fake->line_runs[index] = run;
    count_release(previous, nullptr);
    ++h5_fake->replacements;
}

int h5_style_alignment(sfh::ObjcId self, sfh::Selector) {
    SFH_REQUIRE(self == h5_id(&h5_fake->alignment));
    return h5_fake->alignment;
}

sfh::RuntimeApi h5_object_api() {
    auto api = object_api();
    api.objc_getClass = [](const char* name) {
        if (hook_methods[set_screen]) {
            if (std::strcmp(name, "UIScreen") == 0) return pointer_at<sfh::ObjcClass>(124);
            if (std::strcmp(name, "AP_Window") == 0) return pointer_at<sfh::ObjcClass>(125);
            if (std::strcmp(name, "Real_UITouch") == 0) return pointer_at<sfh::ObjcClass>(126);
            if (std::strcmp(name, "MapView") == 0) return pointer_at<sfh::ObjcClass>(127);
        }
        if (hook_methods[view_draw] && std::strcmp(name, "AP_View") == 0) return pointer_at<sfh::ObjcClass>(122);
        if (hook_methods[image_draw] && std::strcmp(name, "AP_Image") == 0) return pointer_at<sfh::ObjcClass>(123);
        if (std::strcmp(name, "AP_Label") == 0) return pointer_at<sfh::ObjcClass>(h5_label_class);
        if (std::strcmp(name, "NSMutableArray") == 0) return pointer_at<sfh::ObjcClass>(h5_array_class);
        return object_class(name);
    };
    api.sel_registerName = [](const char* name) {
        if (std::strcmp(name, "mainScreen") == 0) return pointer_at<sfh::Selector>(main_screen);
        if (std::strcmp(name, "scale") == 0) return pointer_at<sfh::Selector>(screen_scale);
        if (std::strcmp(name, "setBounds:applicationFrame:scale:") == 0) return pointer_at<sfh::Selector>(set_screen);
        if (std::strcmp(name, "update") == 0) return pointer_at<sfh::Selector>(window_update);
        if (std::strcmp(name, "setLocation:") == 0) return pointer_at<sfh::Selector>(touch_location);
        if (std::strcmp(name, "mouseMoved:withEvent:") == 0) return pointer_at<sfh::Selector>(mouse_hover);
        if (std::strcmp(name, "handleMouseWheelX:Y:mousePos:") == 0) return pointer_at<sfh::Selector>(map_wheel);
        if (std::strcmp(name, "scaledTextLayoutWithWidth:") == 0) return pointer_at<sfh::Selector>(layout_text);
        if (std::strcmp(name, "transform") == 0) return pointer_at<sfh::Selector>(view_transform);
        if (std::strcmp(name, "superview") == 0) return pointer_at<sfh::Selector>(parent_view);
        if (std::strcmp(name, "url") == 0) return pointer_at<sfh::Selector>(get_url);
        if (std::strcmp(name, "setUrl:") == 0) return pointer_at<sfh::Selector>(set_url);
        if (std::strcmp(name, "image") == 0) return pointer_at<sfh::Selector>(get_image);
        if (std::strcmp(name, "setImage:") == 0) return pointer_at<sfh::Selector>(set_image);
        if (std::strcmp(name, "inFlightBounds") == 0) return pointer_at<sfh::Selector>(flight_bounds);
        if (std::strcmp(name, "renderGLWithSize:transform:alpha:") == 0) return pointer_at<sfh::Selector>(image_draw);
        if (hook_methods[r2_init_run] && std::strcmp(name, "initWithRun:start:end:") == 0)
            return pointer_at<sfh::Selector>(r2_init_run);
        if (hook_methods[h8_render] && std::strcmp(name, "renderWithBoundsToGL:color:") == 0)
            return pointer_at<sfh::Selector>(h8_render);
        if (hook_methods[p2_label_render] && std::strcmp(name, "renderWithBoundsToGL:alpha:") == 0)
            return pointer_at<sfh::Selector>(p2_label_render);
        if (hook_methods[p2_invalidate_layout] && std::strcmp(name, "setNeedsTextLayout") == 0)
            return pointer_at<sfh::Selector>(p2_invalidate_layout);
        if (std::strcmp(name, "splitAtWidth:leaving:") == 0) return pointer_at<sfh::Selector>(h5_split);
        if (std::strcmp(name, "finishCurrentLine") == 0) return pointer_at<sfh::Selector>(h5_finish);
        if (std::strcmp(name, "count") == 0) return pointer_at<sfh::Selector>(h5_count);
        if (std::strcmp(name, "objectAtIndex:") == 0) return pointer_at<sfh::Selector>(h5_at);
        if (std::strcmp(name, "replaceObjectAtIndex:withObject:") == 0) return pointer_at<sfh::Selector>(h5_replace);
        if (std::strcmp(name, "alignment") == 0) return pointer_at<sfh::Selector>(h5_alignment);
        return object_selector(name);
    };
    api.object_getClass = [](sfh::ObjcId object) {
        if (page_references(object)) return pointer_at<sfh::ObjcClass>(103);
        if (const auto* run = h5_get_run(object)) return run->isa;
        if (object == h5_id(&h5_fake->label)) return h5_fake->label.isa;
        if (object == h5_id(&h5_fake->line_runs)) return pointer_at<sfh::ObjcClass>(h5_array_class);
        if (object == h5_id(&h5_fake->alignment)) return pointer_at<sfh::ObjcClass>(h5_style_class);
        return object_get_class(object);
    };
    api.class_getInstanceMethod = [](sfh::ObjcClass cls, sfh::Selector selector) {
        const auto method = reinterpret_cast<uintptr_t>(selector);
        const auto result = pointer_at<sfh::ObjcMethod>(method);
        if (method == 10 && cls == pointer_at<sfh::ObjcClass>(h5_label_class))
            return hook_methods[label_dealloc] ? pointer_at<sfh::ObjcMethod>(label_dealloc) : nullptr;
        if (method == p2_label_render && cls == pointer_at<sfh::ObjcClass>(122))
            return pointer_at<sfh::ObjcMethod>(view_draw);
        if (method == 10 && cls == pointer_at<sfh::ObjcClass>(113)) {
            return pointer_at<sfh::ObjcMethod>(h5_dealloc);
        }
        switch (method) {
        case r2_init_run:
        case h8_render:
        case h5_split: return cls == pointer_at<sfh::ObjcClass>(113) ? result : nullptr;
        case p2_label_render:
        case p2_invalidate_layout:
        case h5_finish: return cls == pointer_at<sfh::ObjcClass>(h5_label_class) ? result : nullptr;
        case h5_count:
        case h5_at:
        case h5_replace: return cls == pointer_at<sfh::ObjcClass>(h5_array_class) ? result : nullptr;
        case h5_alignment: return cls == pointer_at<sfh::ObjcClass>(h5_style_class) ? result : nullptr;
        default: return object_method(cls, selector);
        }
    };
    api.method_getTypeEncoding = [](sfh::ObjcMethod method) -> const char* {
        switch (reinterpret_cast<uintptr_t>(method)) {
        case r2_init_run: return "@20@0:4@8i12i16";
        case main_screen: case parent_view: return "@8@0:4";
        case screen_scale: return "f8@0:4";
        case set_screen: return "v44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8{CGRect={CGPoint=ff}{CGSize=ff}}24f40";
        case window_update: return "i8@0:4";
        case touch_location: return "v16@0:4{CGPoint=ff}8";
        case mouse_hover: return "v20@0:4{CGPoint=ff}8@16";
        case map_wheel: return "i24@0:4f8f12{CGPoint=ff}16";
        case layout_text: return "v12@0:4f8";
        case view_transform: return "{CGAffineTransform=ffffff}8@0:4";
        case get_url: case get_image: return "@8@0:4";
        case set_url: case set_image: return "v12@0:4@8";
        case label_dealloc: return "v8@0:4";
        case flight_bounds: return "{CGRect={CGPoint=ff}{CGSize=ff}}8@0:4";
        case image_draw: return "v44@0:4{CGSize=ff}8{CGAffineTransform=ffffff}16f40";
        case view_draw:
        case p2_label_render: return "v36@0:4{CGAffineTransform=ffffff}8f32";
        case h8_render: return "v48@0:4{CGAffineTransform=ffffff}8(_GLKVector4={?=ffff}{?=ffff}{?=ffff}[4f])32";
        case h5_split: return h5_fake->bad_method ? "@16@0:4i8^@12" : "@16@0:4f8^@12";
        case h5_dealloc:
        case p2_invalidate_layout:
        case h5_finish: return "v8@0:4";
        case h5_count: return "I8@0:4";
        case h5_at: return "@12@0:4I8";
        case h5_replace: return "v16@0:4I8@12";
        case h5_alignment: return "i8@0:4";
        default: return object_encoding(method);
        }
    };
    api.class_getInstanceVariable = [](sfh::ObjcClass cls, const char* name) -> sfh::ObjcIvar {
        std::span<const H5Ivar> ivars;
        static H5Ivar background{"_backgroundImage", offsetof(TileView, background), "@"};
        if (cls == pointer_at<sfh::ObjcClass>(122) && std::strcmp(name, background.name) == 0)
            return reinterpret_cast<sfh::ObjcIvar>(&background);
        if (!h5_fake->has_positions && std::strcmp(name, "_positions") == 0) return nullptr;
        if (cls == pointer_at<sfh::ObjcClass>(113)) ivars = h5_run_ivars;
        else if (cls == pointer_at<sfh::ObjcClass>(h5_label_class)) ivars = h5_label_ivars;
        else return object_ivar(cls, name);
        for (const auto& ivar : ivars) {
            if (std::strcmp(ivar.name, name) == 0) {
                return reinterpret_cast<sfh::ObjcIvar>(const_cast<H5Ivar*>(&ivar));
            }
        }
        return nullptr;
    };
    api.ivar_getOffset = [](sfh::ObjcIvar ivar) -> std::ptrdiff_t {
        if (reinterpret_cast<uintptr_t>(ivar) <= 502) return 0;
        return reinterpret_cast<const H5Ivar*>(ivar)->offset;
    };
    api.ivar_getTypeEncoding = [](sfh::ObjcIvar ivar) -> const char* {
        if (reinterpret_cast<uintptr_t>(ivar) <= 502) return "@";
        const auto* entry = reinterpret_cast<const H5Ivar*>(ivar);
        return h5_fake->bad_ivar && entry == &h5_run_ivars[2] ? "f" : entry->encoding;
    };
    api.class_getInstanceSize = [](sfh::ObjcClass cls) -> size_t {
        if (cls == pointer_at<sfh::ObjcClass>(113)) return sizeof(H5Run);
        if (cls == pointer_at<sfh::ObjcClass>(122)) return sizeof(TileView);
        if (cls == pointer_at<sfh::ObjcClass>(h5_label_class)) return sizeof(H5Label);
        return 0;
    };
    api.object_getIvar = [](sfh::ObjcId object, sfh::ObjcIvar ivar) {
        if (h5_fake->multi_page && object == pointer_at<sfh::ObjcId>(405))
            return object_get_ivar(pointer_at<sfh::ObjcId>(402), ivar);
        if (object == h5_id(&h5_fake->label)) {
            const auto* entry = reinterpret_cast<const H5Ivar*>(ivar);
            if (entry == &h5_label_ivars[0]) return h5_fake->label.runs;
            if (entry == &h5_label_ivars[3]) return h5_fake->label.style;
            return sfh::ObjcId{};
        }
        return object_get_ivar(object, ivar);
    };
    api.objc_msg_lookup = [](sfh::ObjcId object, sfh::Selector selector) {
        switch (reinterpret_cast<uintptr_t>(selector)) {
        case r2_init_run: return hook_methods[r2_init_run];
        case main_screen: return as_imp(+[](sfh::ObjcId, sfh::Selector) { return h5_id(h5_fake); });
        case screen_scale: return as_imp(+[](sfh::ObjcId, sfh::Selector) { return h5_fake->screen_scale; });
        case parent_view: return as_imp(+[](sfh::ObjcId view, sfh::Selector) -> sfh::ObjcId {
            if (view == h5_id(&h5_fake->label)) return h5_id(&h5_fake->parent_scale);
            if (view == h5_id(&h5_fake->parent_scale)) return h5_id(&h5_fake->root_scale);
            return nullptr;
        });
        case view_transform: return as_imp(+[](sfh::ObjcId view, sfh::Selector) {
            const auto scale = view == h5_id(&h5_fake->label) ? 1.f : *reinterpret_cast<float*>(view);
            return RenderTransform{scale, 0, 0, scale, 25, 75};
        });
        case flight_bounds: return as_imp(+[](sfh::ObjcId view, sfh::Selector) -> TileBounds {
            return {{}, reinterpret_cast<TileView*>(view)->extent};
        });
        case get_url: case get_image: return as_imp(+[](sfh::ObjcId run, sfh::Selector sel) {
            return sel == pointer_at<sfh::Selector>(get_url) ? h5_get_run(run)->url : h5_get_run(run)->image;
        });
        case set_url: case set_image: return as_imp(+[](sfh::ObjcId run, sfh::Selector sel, sfh::ObjcId value) {
            if (sel == pointer_at<sfh::Selector>(set_url)) h5_get_run(run)->url = value;
            else h5_get_run(run)->image = value;
        });
        case h5_split: return hook_methods[h5_split];
        case h5_finish: return hook_methods[h5_finish];
        case p2_invalidate_layout: return hook_methods[p2_invalidate_layout];
        case h5_count: return as_imp(&h5_line_run_count);
        case h5_at: return as_imp(&h5_line_run_at);
        case h5_replace: return as_imp(&h5_replace_line_run);
        case h5_alignment: return as_imp(&h5_style_alignment);
        case 10: if (h5_get_run(object)) return hook_methods[h5_dealloc]; break;
        }
        return object_lookup(object, selector);
    };
    return api;
}

std::shared_ptr<const sfh::MasterFont> make_master(const std::vector<uint32_t>& codepoints) {
    sfh::DiskHeader header{};
    std::memcpy(header.magic, "fontex02", 8);
    header.glyph_count = static_cast<uint16_t>(codepoints.size());
    header.units_per_em = 1000;
    header.atlas_size = 1024;
    header.uv_scale = 0.05f;

    Bytes bytes(sizeof(header) + codepoints.size() * sizeof(sfh::DiskGlyph));
    std::memcpy(bytes.data(), &header, sizeof(header));
    for (size_t index = 0; index < codepoints.size(); ++index) {
        sfh::DiskGlyph glyph{};
        glyph.codepoint = codepoints[index];
        glyph.x_advance = 64;
        glyph.box_right = 64;
        glyph.box_bottom = 64;
        glyph.texture_x = static_cast<uint16_t>(index);
        if (h5_fake && (glyph.codepoint == 0xFF08 || glyph.codepoint == 0xFF0C)) {
            glyph.x_advance = 1000;
            glyph.offset_x = 200;
            glyph.box_right = 800;
        }
        std::memcpy(bytes.data() + sizeof(header) + index * sizeof(glyph), &glyph,
                    sizeof(glyph));
    }

    auto parsed = sfh::parse_font(bytes, {header.atlas_size, header.atlas_size});
    SFH_REQUIRE(parsed.ok());
    return std::shared_ptr<const sfh::MasterFont>{std::move(parsed.font)};
}

std::unique_ptr<sfh::DynamicFontAtlas> make_dynamic_atlas(const sfh::MasterFont& western) {
    const auto side = western.header().atlas_size;
    const std::vector<uint8_t> coverage(size_t(side) * side, 100);
    sfh::DynamicFontAtlasOptions options;
    options.primary.file = sfh::test::fixtures().parent_path().parent_path() / L"config"
        / L"font-shared" / L"ChillDuanHeiSongPro_Regular.otf";
    options.calibration = sfh::DynamicFontCalibration{48.0f, 0.0f};
    auto atlas = sfh::DynamicFontAtlas::create(options, {western, coverage});
    SFH_REQUIRE(atlas);
    return atlas;
}

void reset_hook_fake() {
    hook_methods.fill(nullptr);
    proxy_methods.fill(nullptr);
    hook_methods[4] = as_imp(&return_font_data);
    hook_methods[9] = as_imp(&original_run);
    hook_methods[10] = as_imp(&original_dealloc);
    hook_methods[21] = as_imp(&original_program);
    hook_methods[31] = as_imp(&return_init);
    object_release_calls = 0;
    original_run_calls = 0;
    original_dealloc_calls = 0;
    proxy_alloc_calls = 0;
    proxy_init_calls = 0;
    proxy_retain_count = 0;
    run_retain_count = 0;
    autorelease_calls = 0;
    observed_glyph_calls = 0;
    super_lookup_calls = 0;
    stale_init_calls = 0;
    stale_run_calls = 0;
    texture_getter_calls = 0;
    super_texture_lookup_calls = 0;
    texture_retain_count = 0;
    proxy_texture_calls_to_emit = 0;
    dynamic_texture_class = false;
    generate_test_texture = nullptr;
    delete_test_texture = nullptr;
    dynamic_texture_name = 0;
    dynamic_texture_retain_count = 0;
    dynamic_texture_creations = 0;
    dynamic_texture_width = 0;
    dynamic_texture_height = 0;
    second_run_proxy = nullptr;
    allocate_second_run = false;
    observed_atlas_size = 0;
    observed_uv_scale = 0.0f;
    method_set_calls = 0;
    fail_method_set_call = 0;
    font_data_add_calls = 0;
    bad_release_encoding = false;
    bad_run_init_encoding = false;
    bad_point_size_encoding = false;
    emit_glyph_calls = false;
    reenter_run_hook = false;
    proxy_class_registered = false;
    stale_pre_read_imps = false;
    fail_font_data_add = false;
    invoke_dealloc_during_add = false;
    bad_texture_encoding = false;
    block_original_run = false;
    block_original_dealloc = false;
    missing_super_texture_imp = false;
    fail_page_proxy_init = false;
    missing_marker_class = false;
    utf8_value = "Baskerville";
    object_argument = nullptr;
    font_data_result = nullptr;
    run_proxy = nullptr;
    super_texture_value = pointer_at<sfh::ObjcId>(305);
    size_argument = 0;
    point_size_value = 18.0f;
    kerning_argument = 0;
    length_argument = 0;
    method_set_order.clear();
    observed_codepoints.clear();
    class_lookup_names.clear();
    blocked_run_entered = nullptr;
    blocked_run_release = nullptr;
    blocked_run_result = nullptr;
    blocked_dealloc_entered = nullptr;
    blocked_dealloc_release = nullptr;
    added_font_data_class = nullptr;
    added_font_data_selector = nullptr;
    added_font_data_encoding.clear();
}

bool is_success_child() {
    return GetEnvironmentVariableW(L"SFH_TASK7_SUCCESS_CHILD", nullptr, 0) != 0;
}


bool is_stage_failure_child() {
    return GetEnvironmentVariableW(L"SFH_TASK7_STAGE_FAILURE_CHILD", nullptr, 0) != 0;
}

bool is_init_failure_child() {
    return GetEnvironmentVariableW(L"SFH_TASK16_INIT_FAILURE_CHILD", nullptr, 0) != 0;
}

bool is_add_failure_child() {
    return GetEnvironmentVariableW(L"SFH_TASK16_ADD_FAILURE_CHILD", nullptr, 0) != 0;
}

DWORD run_hook_child_process(const wchar_t* environment_name,
                             const wchar_t* filter = L"font_hook_success_child",
                             const wchar_t* environment_value = L"1",
                             DWORD creation_flags = CREATE_NO_WINDOW) {
    std::array<wchar_t, MAX_PATH> executable{};
    const auto length = GetModuleFileNameW(nullptr, executable.data(),
                                           static_cast<DWORD>(executable.size()));
    SFH_REQUIRE(length != 0 && length < executable.size());
    std::wstring command = L"\"" + std::wstring(executable.data(), length) +
        L"\" --filter " + filter;
    SFH_REQUIRE(SetEnvironmentVariableW(environment_name, environment_value) != 0);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        creation_flags, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(environment_name, nullptr);
    SFH_REQUIRE(created != 0);
    SFH_REQUIRE(WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0);
    DWORD exit_code = 1;
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code) != 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return exit_code;
}

DWORD run_success_child_process() {
    return run_hook_child_process(L"SFH_TASK7_SUCCESS_CHILD");
}

DWORD run_stage_failure_child_process() {
    return run_hook_child_process(L"SFH_TASK7_STAGE_FAILURE_CHILD");
}

DWORD run_init_failure_child_process() {
    return run_hook_child_process(L"SFH_TASK16_INIT_FAILURE_CHILD");
}

DWORD run_add_failure_child_process() {
    return run_hook_child_process(L"SFH_TASK16_ADD_FAILURE_CHILD");
}

bool is_local_dealloc_child() {
    return GetEnvironmentVariableW(L"SFH_TASK16_LOCAL_DEALLOC_CHILD", nullptr, 0) != 0;
}

DWORD run_local_dealloc_child_process() {
    std::array<wchar_t, MAX_PATH> executable{};
    const auto length = GetModuleFileNameW(nullptr, executable.data(),
                                           static_cast<DWORD>(executable.size()));
    SFH_REQUIRE(length != 0 && length < executable.size());
    std::wstring command = L"\"" + std::wstring(executable.data(), length) +
        L"\" --filter font_hook_proxy_lookup_mismatch";
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_TASK16_LOCAL_DEALLOC_CHILD", L"1") != 0);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"SFH_TASK16_LOCAL_DEALLOC_CHILD", nullptr);
    SFH_REQUIRE(created != 0);
    SFH_REQUIRE(WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0);
    DWORD exit_code = 1;
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code) != 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return exit_code;
}

bool is_uifont_owner_child() {
    return GetEnvironmentVariableW(L"SFH_TASK14_UIFONT_OWNER_CHILD", nullptr, 0) != 0;
}

DWORD run_uifont_owner_child_process() {
    std::array<wchar_t, MAX_PATH> executable{};
    const auto length = GetModuleFileNameW(nullptr, executable.data(),
                                           static_cast<DWORD>(executable.size()));
    SFH_REQUIRE(length != 0 && length < executable.size());
    std::wstring command = L"\"" + std::wstring(executable.data(), length) +
        L"\" --filter font_hook_targets_uifont_ap_category_owner";
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_TASK14_UIFONT_OWNER_CHILD", L"1") != 0);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"SFH_TASK14_UIFONT_OWNER_CHILD", nullptr);
    SFH_REQUIRE(created != 0);
    SFH_REQUIRE(WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0);
    DWORD exit_code = 1;
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code) != 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return exit_code;
}

SFH_TEST(font_hook_object_helpers_validate_and_send_exact_typed_messages) {
    const auto api = object_api();
    sfh::ObjcObjects objects(api);
    const std::array<std::byte, 3> bytes{};
    const std::array<uint8_t, 2> tokens{1, 2};
    const auto allocated = pointer_at<sfh::ObjcId>(303);
    const auto name = objects.string_with_utf8("zh_Baskerville");
    const auto data = objects.data_with_bytes(bytes);

    SFH_REQUIRE(name == pointer_at<sfh::ObjcId>(301));
    SFH_REQUIRE(data == pointer_at<sfh::ObjcId>(302));
    SFH_REQUIRE(length_argument == bytes.size());
    SFH_REQUIRE(objects.alloc(pointer_at<sfh::ObjcClass>(103)) == allocated);
    SFH_REQUIRE(objects.init_font_data(allocated, name, data) == allocated);
    SFH_REQUIRE(object_argument == name);
    SFH_REQUIRE(objects.init_font_run(allocated, data, 18.0f, 1.5f, tokens) == allocated);
    SFH_REQUIRE(object_argument == data);
    SFH_REQUIRE(size_argument == 18.0f);
    SFH_REQUIRE(kerning_argument == 1.5f);
    SFH_REQUIRE(length_argument == tokens.size());
    SFH_REQUIRE(objects.autorelease(allocated) == allocated);
    SFH_REQUIRE(std::strcmp(objects.utf8_string(name), "Baskerville") == 0);
    SFH_REQUIRE(objects.release(allocated));
    SFH_REQUIRE(object_release_calls == 1);

    const auto lookups_before_mismatch = object_lookup_calls;
    bad_release_encoding = true;
    SFH_REQUIRE(!objects.release(allocated));
    bad_release_encoding = false;
    SFH_REQUIRE(object_lookup_calls == lookups_before_mismatch);
}

}

SFH_TEST(font_hook_identity_registry_records_and_erases_object_names) {
    sfh::FontIdentityRegistry identities;
    const auto object = reinterpret_cast<sfh::ObjcId>(uintptr_t{0x1234});

    SFH_REQUIRE(identities.record(object, "Baskerville"));
    SFH_REQUIRE(identities.find(object) == "Baskerville");
    identities.erase(object);
    SFH_REQUIRE(!identities.find(object));
}

SFH_TEST(font_hook_scales_only_marker_font_creation_without_compounding) {
    reset_hook_fake();
    hook_methods[22] = as_imp(&original_marker_style);
    hook_methods[23] = as_imp(&original_marker_factory);
    const auto root = make_hook_config_root("1.0\nmap_label_scale=1.5");
    const auto config = sfh::load_config(root);
    SFH_REQUIRE(config.config.has_value());
    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    sfh::HookGate gate;
    sfh::FontHookState hooks(api, *config.config, proxies, pointer_at<sfh::ObjcClass>(103));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    gate.enable();
    const auto factory = std::bit_cast<MarkerFactoryFn>(hook_methods[23]);
    const auto style = std::bit_cast<void (*)(sfh::ObjcId, sfh::Selector)>(hook_methods[22]);
    factory(nullptr, nullptr, nullptr, 10.0f);
    SFH_REQUIRE(marker_factory_size == 10.0f);
    nested_marker_style = true;
    style(nullptr, nullptr);
    SFH_REQUIRE(marker_factory_size == 15.0f);
    style(nullptr, nullptr);
    SFH_REQUIRE(marker_factory_size == 15.0f);
    factory(nullptr, nullptr, nullptr, 10.0f);
    SFH_REQUIRE(marker_factory_size == 10.0f);
    gate.disable();
    style(nullptr, nullptr);
    SFH_REQUIRE(marker_factory_size == 10.0f);
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
}

SFH_TEST(font_hook_scales_western_run_with_original_uifont) {
    reset_hook_fake();
    missing_marker_class = true;
    hook_methods[23] = as_imp(+[](sfh::ObjcId self, sfh::Selector command, sfh::ObjcId name, float size) {
        SFH_REQUIRE(self == pointer_at<sfh::ObjcId>(112) && command == object_selector("fontWithName:size:"));
        SFH_REQUIRE(name == pointer_at<sfh::ObjcId>(301));
        marker_factory_size = size;
        return pointer_at<sfh::ObjcId>(406);
    });
    hook_methods[9] = as_imp(+[](sfh::ObjcId self, sfh::Selector, const uint16_t* chars, uint32_t length, float kern) {
        const std::u16string_view expected = u"goat’s";
        SFH_REQUIRE(length == expected.size() && kern == 1.5f);
        for (size_t i = 0; i < length; ++i) SFH_REQUIRE(chars[i] == expected[i]);
        ++original_run_calls;
        return self;
    });
    const auto config = sfh::load_config(make_hook_config_root("1.15"));
    SFH_REQUIRE(config.config);
    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::FontHookState hooks(api, *config.config, proxies, pointer_at<sfh::ObjcClass>(103), nullptr, &locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    gate.enable();

    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto scaled = pointer_at<sfh::ObjcId>(406);
    const uint16_t text[]{u'g', u'o', u'a', u't', 0x2019, u's'};
    const auto run = [&] {
        return sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"), text, std::size(text), 1.5f);
    };
    SFH_REQUIRE(run() == scaled);
    SFH_REQUIRE(std::abs(marker_factory_size - point_size_value * 1.15f) < 1e-5f);
    marker_factory_size = 0.f;
    SFH_REQUIRE(run() == scaled && marker_factory_size == 0.f);
    locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(run() == font && marker_factory_size == 0.f && original_run_calls == 3);

    gate.disable();
    SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
    hooks.retire_after_rollback();
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
}

SFH_TEST(font_hooks_markup_italic_applies_configured_body_style_only_in_chinese) {
    std::array<char, 16> mode{};
    const auto mode_length = GetEnvironmentVariableA("SFH_MARKUP_ITALIC_CHILD", mode.data(),
        static_cast<DWORD>(mode.size()));
    if (mode_length == 0) {
        for (const auto style : {L"bold", L"bold_italic", L"italic"}) {
            SFH_REQUIRE(run_hook_child_process(L"SFH_MARKUP_ITALIC_CHILD",
                L"font_hooks_markup_italic_applies_configured_body_style_only_in_chinese",
                style) == 0);
        }
        return;
    }
    SFH_REQUIRE(mode_length < mode.size());
    const std::string_view style{mode.data(), mode_length};

    struct MarkupFontSet {
        sfh::ObjcId italic;
        sfh::ObjcId bold;
        sfh::ObjcId bold_italic;
        sfh::ObjcId normal;
    };
    reset_hook_fake();
    hook_methods[24] = as_imp(+[](sfh::ObjcId self, sfh::Selector) {
        return reinterpret_cast<const MarkupFontSet*>(self)->italic;
    });
    hook_methods[25] = as_imp(+[](sfh::ObjcId self, sfh::Selector) {
        return reinterpret_cast<const MarkupFontSet*>(self)->bold;
    });
    hook_methods[26] = as_imp(+[](sfh::ObjcId self, sfh::Selector) {
        return reinterpret_cast<const MarkupFontSet*>(self)->normal;
    });
    hook_methods[27] = as_imp(+[](sfh::ObjcId self, sfh::Selector) {
        return reinterpret_cast<const MarkupFontSet*>(self)->bold_italic;
    });
    const auto original_italic = hook_methods[24];
    const auto italic_font = pointer_at<sfh::ObjcId>(402);
    const auto bold_font = pointer_at<sfh::ObjcId>(403);
    const auto journal_font = pointer_at<sfh::ObjcId>(404);
    const auto bold_italic_font = pointer_at<sfh::ObjcId>(405);
    MarkupFontSet body{italic_font, bold_font, bold_italic_font, nullptr};
    MarkupFontSet journal{journal_font, bold_font, bold_italic_font, nullptr};
    MarkupFontSet title{italic_font, bold_font, bold_italic_font, italic_font};
    const auto config = sfh::load_config(make_hook_config_root("1.0", style));
    SFH_REQUIRE(config.config.has_value());
    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({static_cast<std::uint8_t>('Q'), sfh::LocaleMode::zh});
    sfh::FontHookState hooks(api, *config.config, proxies,
                             pointer_at<sfh::ObjcClass>(103), nullptr, &locale);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(hook_methods[24] != original_italic);
    gate.enable();

    const auto font_for = [&](MarkupFontSet& set, const char* property) {
        const auto receiver = reinterpret_cast<sfh::ObjcId>(&set);
        const auto selector = bridge.selector(property);
        using Getter = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector);
        return std::bit_cast<Getter>(api.objc_msg_lookup(receiver, selector))(receiver, selector);
    };
    utf8_value = "Baskerville-Italic";
    if (style == "bold_italic") {
        SFH_REQUIRE(font_for(body, "italic") == bold_italic_font);
        body.bold_italic = nullptr;
        SFH_REQUIRE(font_for(body, "italic") == bold_font);
        body.bold_italic = bold_italic_font;
    } else {
        SFH_REQUIRE(font_for(body, "italic") == (style == "bold" ? bold_font : italic_font));
    }
    locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(font_for(body, "italic") == italic_font);
    locale.set_mode(sfh::LocaleMode::zh);
    SFH_REQUIRE(font_for(journal, "italic") == journal_font);
    SFH_REQUIRE(font_for(title, "normal") == italic_font);

    gate.disable();
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
}

SFH_TEST(font_hook_targets_uifont_ap_category_owner) {
    if (!is_uifont_owner_child()) {
        SFH_REQUIRE(run_uifont_owner_child_process() == 0);
        return;
    }

    reset_hook_fake();
    SFH_REQUIRE(object_class("AP_Font") == nullptr);
    SFH_REQUIRE(object_class("UIFont") == pointer_at<sfh::ObjcClass>(112));
    class_lookup_names.clear();
    const auto root = make_hook_config_root();
    const auto config = sfh::load_config(root);
    SFH_REQUIRE(config.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(config.config.has_value());
    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    sfh::HookGate gate;
    sfh::FontHookState hooks(api, *config.config, proxies,
                             pointer_at<sfh::ObjcClass>(103));

    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(font_data_add_calls == 1);
    SFH_REQUIRE(added_font_data_class == pointer_at<sfh::ObjcClass>(111));
    SFH_REQUIRE(added_font_data_selector == object_selector("dealloc"));
    SFH_REQUIRE(added_font_data_encoding == "v8@0:4");
    SFH_REQUIRE(hook_methods[font_data_dealloc] == as_imp(&sfh::font_data_dealloc_hook));
    SFH_REQUIRE(method_set_order == std::vector<uintptr_t>({4, 9}));
    SFH_REQUIRE(class_lookup_names == std::vector<std::string>({
        "AP_Font_Data", "UIFont", "AP_Font_Run", "NSString", "NSString", "NSData",
        "AP_Font_Run", "INKMarkupFontSet"}));

    gate.disable();
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
}

SFH_TEST(font_hook_proxy_lookup_mismatch_delegates_once) {
    if (!is_local_dealloc_child()) {
        SFH_REQUIRE(run_local_dealloc_child_process() == 0);
        return;
    }

    const auto root = make_hook_config_root();
    const auto config = sfh::load_config(root);
    SFH_REQUIRE(config.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(config.config.has_value());
    const auto master = make_master({uint32_t(u'?'), 0x4E39u});
    hook_methods.fill(nullptr);
    hook_methods[4] = as_imp(&return_font_data);
    hook_methods[9] = as_imp(&original_run);
    hook_methods[10] = as_imp(&original_dealloc);
    hook_methods[21] = as_imp(&original_program);
    hook_methods[31] = as_imp(&return_init);
    dynamic_texture_class = true;
    object_release_calls = 0;
    original_run_calls = 0;
    original_dealloc_calls = 0;
    proxy_retain_count = 0;
    run_retain_count = 0;
    run_proxy = nullptr;
    super_texture_value = pointer_at<sfh::ObjcId>(305);
    texture_retain_count = 0;
    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    bad_run_init_encoding = true;
    sfh::HookGate invalid_gate;
    sfh::FontHookState invalid_hooks(api, *config.config, proxies,
                                     pointer_at<sfh::ObjcClass>(103));
    SFH_REQUIRE(!invalid_hooks.prepare(bridge, invalid_gate));
    bad_run_init_encoding = false;

    bad_texture_encoding = true;
    sfh::HookGate invalid_texture_gate;
    sfh::FontHookState invalid_texture_hooks(api, *config.config, proxies,
                                             pointer_at<sfh::ObjcClass>(103));
    SFH_REQUIRE(!invalid_texture_hooks.prepare(bridge, invalid_texture_gate));
    bad_texture_encoding = false;

    bad_point_size_encoding = true;
    sfh::HookGate invalid_point_size_gate;
    sfh::FontHookState invalid_point_size_hooks(api, *config.config, proxies,
                                                pointer_at<sfh::ObjcClass>(103));
    SFH_REQUIRE(!invalid_point_size_hooks.prepare(bridge, invalid_point_size_gate));
    bad_point_size_encoding = false;

    SFH_REQUIRE(run_stage_failure_child_process() == 0);
    SFH_REQUIRE(run_init_failure_child_process() == 0);
    SFH_REQUIRE(run_add_failure_child_process() == 0);

    method_set_calls = 0;
    method_set_order.clear();
    sfh::HookGate prepare_only_gate;
    sfh::FontHookState prepare_only_hooks(api, *config.config, proxies,
                                          pointer_at<sfh::ObjcClass>(103));
    SFH_REQUIRE(prepare_only_hooks.prepare(bridge, prepare_only_gate));
    SFH_REQUIRE(prepare_only_gate.wait_idle(1000));
    prepare_only_hooks.retire_after_rollback();
    SFH_REQUIRE(method_set_order.empty());

    method_set_calls = 0;
    method_set_order.clear();
    stale_pre_read_imps = true;
    invoke_dealloc_during_add = true;
    sfh::HookGate gate;
    sfh::FontHookState hooks(api, *config.config, proxies, pointer_at<sfh::ObjcClass>(103));

    SFH_REQUIRE(hooks.bind_dynamic_atlas("Baskerville", master, make_dynamic_atlas(*master)));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    const auto captured_run_imp = hook_methods[9];
    SFH_REQUIRE(captured_run_imp == as_imp(&sfh::font_run_hook));
    SFH_REQUIRE(font_data_add_calls == 1);
    SFH_REQUIRE(added_font_data_class == pointer_at<sfh::ObjcClass>(111));
    SFH_REQUIRE(added_font_data_selector == object_selector("dealloc"));
    SFH_REQUIRE(added_font_data_encoding == "v8@0:4");
    SFH_REQUIRE(hook_methods[font_data_dealloc] == as_imp(&sfh::font_data_dealloc_hook));
    SFH_REQUIRE(method_set_order == std::vector<uintptr_t>({21, 4, 9}));
    SFH_REQUIRE(original_dealloc_calls == 1);

    const auto font_data = pointer_at<sfh::ObjcId>(401);
    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto name = pointer_at<sfh::ObjcId>(301);
    const auto data = pointer_at<sfh::ObjcId>(302);
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);
    SFH_REQUIRE(!hooks.identities().find(font_data));
    const char16_t disabled_text[] = u"\u4E39";
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
        reinterpret_cast<const uint16_t*>(disabled_text), 1, 1.5f)
        == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 1);
    SFH_REQUIRE(stale_init_calls == 0);
    SFH_REQUIRE(stale_run_calls == 0);

    transaction.commit();
    gate.enable();
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);
    SFH_REQUIRE(hooks.identities().find(font_data) == "Baskerville");

    const auto alternate_font_data = pointer_at<sfh::ObjcId>(403);
    font_data_result = alternate_font_data;
    utf8_value = "stale";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == alternate_font_data);
    SFH_REQUIRE(hooks.identities().find(alternate_font_data) == "stale");
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         nullptr, data) == alternate_font_data);
    SFH_REQUIRE(!hooks.identities().find(alternate_font_data));
    utf8_value = "stale";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == alternate_font_data);
    SFH_REQUIRE(hooks.identities().find(alternate_font_data) == "stale");
    utf8_value = nullptr;
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == alternate_font_data);
    SFH_REQUIRE(!hooks.identities().find(alternate_font_data));
    utf8_value = "stale";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == alternate_font_data);
    SFH_REQUIRE(hooks.identities().find(alternate_font_data) == "stale");
    utf8_value = "";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == alternate_font_data);
    SFH_REQUIRE(!hooks.identities().find(alternate_font_data));
    font_data_result = nullptr;
    utf8_value = "Baskerville";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);

    sfh::font_data_dealloc_hook(font_data, object_selector("dealloc"));
    SFH_REQUIRE(!hooks.identities().find(font_data));
    SFH_REQUIRE(original_dealloc_calls == 2);
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);

    const char16_t ascii[] = u"hello";
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
        reinterpret_cast<const uint16_t*>(ascii), 5, 1.5f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 2);
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));

    const uint16_t surrogate[] = {0xD800u, 0};
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
        surrogate, 1, 1.5f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 3);
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));

    utf8_value = "Helvetica";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);
    const char16_t han[] = u"\u4E39";
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
        reinterpret_cast<const uint16_t*>(han), 1, 1.5f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 4);
    utf8_value = "Baskerville";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);

    const char16_t text[] = u"\u4E39";
    const auto result = sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                           reinterpret_cast<const uint16_t*>(text), 1, 1.5f);

    SFH_REQUIRE(result == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));
    SFH_REQUIRE(original_run_calls == 5);
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(run_retain_count == 0);
    SFH_REQUIRE(object_release_calls == 1);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(proxies.find(pointer_at<sfh::ObjcId>(303)));
    SFH_REQUIRE(stale_init_calls == 0);
    SFH_REQUIRE(stale_run_calls == 0);

    gate.disable();
    SFH_REQUIRE(hooks.identities().find(font_data).has_value());
    const auto dealloc_calls_before_disabled = original_dealloc_calls;
    sfh::font_data_dealloc_hook(font_data, object_selector("dealloc"));
    SFH_REQUIRE(original_dealloc_calls == dealloc_calls_before_disabled + 1);
    SFH_REQUIRE(hooks.identities().find(font_data).has_value());

    blocked_dealloc_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    blocked_dealloc_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SFH_REQUIRE(blocked_dealloc_entered != nullptr);
    SFH_REQUIRE(blocked_dealloc_release != nullptr);
    block_original_dealloc = true;
    const auto blocked_dealloc_thread = CreateThread(nullptr, 0, &call_blocked_dealloc,
                                                     nullptr, 0, nullptr);
    SFH_REQUIRE(blocked_dealloc_thread != nullptr);
    SFH_REQUIRE(WaitForSingleObject(blocked_dealloc_entered, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(!gate.wait_idle(0));
    SFH_REQUIRE(SetEvent(blocked_dealloc_release) != FALSE);
    SFH_REQUIRE(WaitForSingleObject(blocked_dealloc_thread, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(gate.wait_idle(1000));
    block_original_dealloc = false;
    SFH_REQUIRE(CloseHandle(blocked_dealloc_thread) != FALSE);
    SFH_REQUIRE(CloseHandle(blocked_dealloc_release) != FALSE);
    SFH_REQUIRE(CloseHandle(blocked_dealloc_entered) != FALSE);

    blocked_run_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    blocked_run_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SFH_REQUIRE(blocked_run_entered != nullptr);
    SFH_REQUIRE(blocked_run_release != nullptr);
    block_original_run = true;
    const auto blocked_thread = CreateThread(nullptr, 0, &call_blocked_run, nullptr, 0, nullptr);
    SFH_REQUIRE(blocked_thread != nullptr);
    SFH_REQUIRE(WaitForSingleObject(blocked_run_entered, 1000) == WAIT_OBJECT_0);
    transaction.rollback();
    SFH_REQUIRE(!gate.wait_idle(0));
    SFH_REQUIRE(WaitForSingleObject(blocked_thread, 10) == WAIT_TIMEOUT);
    SFH_REQUIRE(SetEvent(blocked_run_release) != FALSE);
    SFH_REQUIRE(WaitForSingleObject(blocked_thread, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(blocked_run_result == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(gate.wait_idle(1000));
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    hooks.retire_after_rollback();
    SFH_REQUIRE(proxy_retain_count == 0);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(proxies.find(pointer_at<sfh::ObjcId>(303)));
    proxies.erase(pointer_at<sfh::ObjcId>(303));
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(!proxies.find(pointer_at<sfh::ObjcId>(303)));
    block_original_run = false;
    SFH_REQUIRE(CloseHandle(blocked_thread) != FALSE);
    SFH_REQUIRE(CloseHandle(blocked_run_release) != FALSE);
    SFH_REQUIRE(CloseHandle(blocked_run_entered) != FALSE);
    SFH_REQUIRE(method_set_order.size() >= 6u);
    const auto rollback_begin = method_set_order.end() - 4;
    SFH_REQUIRE(std::vector<uintptr_t>(rollback_begin, method_set_order.end())
        == std::vector<uintptr_t>({9, 4, 21, font_data_dealloc}));
    const auto dealloc_calls_after_rollback = original_dealloc_calls;
    sfh::font_data_dealloc_hook(font_data, object_selector("dealloc"));
    SFH_REQUIRE(original_dealloc_calls == dealloc_calls_after_rollback + 1);
    SFH_REQUIRE(hooks.identities().find(font_data).has_value());
    using RunFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, const uint16_t*, uint32_t, float);
    const auto original_calls_before_captured = original_run_calls;
    const auto proxy_retain_before_captured = proxy_retain_count;
    const auto run_retain_before_captured = run_retain_count;
    const auto glyph_calls_before_captured = observed_glyph_calls;
    const auto texture_lookups_before_captured = super_texture_lookup_calls;
    const auto autorelease_before_captured = autorelease_calls;
    const auto releases_before_captured = object_release_calls;
    const auto captured_run = std::bit_cast<RunFn>(captured_run_imp);
    SFH_REQUIRE(captured_run(font, object_selector("runForChars:size:kerning:"),
                             reinterpret_cast<const uint16_t*>(disabled_text), 18, 1.5f)
        == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == original_calls_before_captured + 1);
    SFH_REQUIRE(proxy_retain_count == proxy_retain_before_captured);
    SFH_REQUIRE(run_retain_count == run_retain_before_captured);
    SFH_REQUIRE(observed_glyph_calls == glyph_calls_before_captured);
    SFH_REQUIRE(super_texture_lookup_calls == texture_lookups_before_captured);
    SFH_REQUIRE(autorelease_calls == autorelease_before_captured);
    SFH_REQUIRE(object_release_calls == releases_before_captured);
}

SFH_TEST(font_hook_success_child_routes_external_run_and_cleans_proxy_chain) {
    if (is_add_failure_child()) {
        reset_hook_fake();
        const auto root = make_hook_config_root();
        const auto config = sfh::load_config(root);
        SFH_REQUIRE(config.status == sfh::ConfigLoadStatus::loaded);
        SFH_REQUIRE(config.config.has_value());
        auto api = object_api();
        sfh::RuntimeBridge bridge(api);
        sfh::ProxyRegistry proxies(api);
        sfh::HookGate gate;
        sfh::FontHookState hooks(api, *config.config, proxies,
                                 pointer_at<sfh::ObjcClass>(103));
        SFH_REQUIRE(hooks.prepare(bridge, gate));
        fail_font_data_add = true;
        sfh::HookTransaction transaction(api);
        SFH_REQUIRE(!hooks.stage(transaction));
        SFH_REQUIRE(font_data_add_calls == 1);
        SFH_REQUIRE(added_font_data_class == pointer_at<sfh::ObjcClass>(111));
        SFH_REQUIRE(added_font_data_selector == object_selector("dealloc"));
        SFH_REQUIRE(added_font_data_encoding == "v8@0:4");
        SFH_REQUIRE(method_set_order.empty());
        SFH_REQUIRE(hook_methods[font_data_dealloc] == nullptr);
        transaction.rollback();
        SFH_REQUIRE(gate.wait_idle(1000));
        hooks.retire_after_rollback();

        // A failed class_addMethod did not publish the trampoline.  A later
        // bootstrap must be able to prepare and retry in the same process.
        fail_font_data_add = false;
        sfh::HookGate retry_gate;
        sfh::FontHookState retry_hooks(api, *config.config, proxies,
                                       pointer_at<sfh::ObjcClass>(103));
        SFH_REQUIRE(retry_hooks.prepare(bridge, retry_gate));
        sfh::HookTransaction retry_transaction(api);
        SFH_REQUIRE(retry_hooks.stage(retry_transaction));
        SFH_REQUIRE(hook_methods[font_data_dealloc] == as_imp(&sfh::font_data_dealloc_hook));
        retry_transaction.rollback();
        SFH_REQUIRE(retry_gate.wait_idle(1000));
        retry_hooks.retire_after_rollback();
        return;
    }
    if (is_stage_failure_child() || is_init_failure_child()) {
        reset_hook_fake();
        const auto root = make_hook_config_root();
        const auto config = sfh::load_config(root);
        SFH_REQUIRE(config.status == sfh::ConfigLoadStatus::loaded);
        SFH_REQUIRE(config.config.has_value());
        auto api = object_api();
        sfh::RuntimeBridge bridge(api);
        sfh::ProxyRegistry proxies(api);
        sfh::HookGate gate;
        sfh::FontHookState hooks(api, *config.config, proxies,
                                 pointer_at<sfh::ObjcClass>(103));
        SFH_REQUIRE(hooks.prepare(bridge, gate));
        method_set_calls = 0;
        fail_method_set_call = is_init_failure_child() ? 1 : 2;
        method_set_order.clear();
        sfh::HookTransaction transaction(api);
        SFH_REQUIRE(!hooks.stage(transaction));
        SFH_REQUIRE(font_data_add_calls == 1);
        SFH_REQUIRE(hook_methods[font_data_dealloc] == as_imp(&sfh::font_data_dealloc_hook));
        const auto expected_stage_order = is_init_failure_child()
            ? std::vector<uintptr_t>({4, 4})
            : std::vector<uintptr_t>({4, 9, 9});
        SFH_REQUIRE(method_set_order == expected_stage_order);
        transaction.rollback();
        SFH_REQUIRE(gate.wait_idle(1000));
        hooks.retire_after_rollback();
        const auto expected_rollback_order = is_init_failure_child()
            ? std::vector<uintptr_t>({4, 4, font_data_dealloc})
            : std::vector<uintptr_t>({4, 9, 9, 4, font_data_dealloc});
        SFH_REQUIRE(method_set_order == expected_rollback_order);
        SFH_REQUIRE(hook_methods[4] == as_imp(&return_font_data));
        SFH_REQUIRE(hook_methods[9] == as_imp(&original_run));
        SFH_REQUIRE(hook_methods[10] == as_imp(&original_dealloc));
        const auto dealloc_calls_before = original_dealloc_calls;
        SFH_REQUIRE(hook_methods[font_data_dealloc] == as_imp(&original_dealloc));
        sfh::font_data_dealloc_hook(pointer_at<sfh::ObjcId>(401), object_selector("dealloc"));
        SFH_REQUIRE(original_dealloc_calls == dealloc_calls_before + 1);
        return;
    }
    if (!is_success_child()) return;
    reset_hook_fake();
    const bool enlarged = GetEnvironmentVariableW(L"SFH_PLAYER_SCALE_CHILD", nullptr, 0) != 0;
    const bool distance = GetEnvironmentVariableW(L"SFH_DISTANCE_CHILD", nullptr, 0) != 0;
    dynamic_texture_class = true;
    missing_marker_class = enlarged;
    const auto root = make_hook_config_root(enlarged ? "1.25\nmap_label_scale=1.5" : "1.0");
    const auto config = sfh::load_config(root);
    SFH_REQUIRE(config.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(config.config.has_value());
    const auto master = make_master(
        {u'?', u'A', 0x4E39u, u'B', u'1', u'2', 0x20000u});
    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    const auto proxy_class = sfh::register_proxy_class(bridge, proxies);
    SFH_REQUIRE(proxy_class == pointer_at<sfh::ObjcClass>(103));
    sfh::HookGate gate;
    const auto route_log_path = root / L"route.log";
    sfh::Logger route_logger;
    SFH_REQUIRE(route_logger.open(route_log_path.c_str()));
    sfh::FontHookState hooks(api, *config.config, proxies, proxy_class, &route_logger);
    SFH_REQUIRE(hooks.bind_dynamic_atlas("Baskerville", master, make_dynamic_atlas(*master)));
    SFH_REQUIRE(hooks.bind_dynamic_atlas("Helvetica", master, make_dynamic_atlas(*master)));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    const auto font_data = pointer_at<sfh::ObjcId>(401);
    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto name = pointer_at<sfh::ObjcId>(301);
    const auto data = pointer_at<sfh::ObjcId>(302);
    const auto proxy = pointer_at<sfh::ObjcId>(303);
    const auto run = pointer_at<sfh::ObjcId>(304);
    if (distance) {
        using ProgramFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, const char*, const char*, int);
        const auto create_program = std::bit_cast<ProgramFn>(hook_methods[21]);
        create_program(font, object_selector("initWithVertex:fragment:mask:"),
            "uniform mat3 transform; _texCoord = texCoord;",
            "float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r; color.a * alpha", 0);
        SFH_REQUIRE(program_fragment.find("dFdx") != program_fragment.npos);
        SFH_REQUIRE(program_fragment.find("median") != program_fragment.npos);
        SFH_REQUIRE(program_fragment.find("alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r;") !=
                    program_fragment.npos);
        create_program(font, object_selector("initWithVertex:fragment:mask:"), "other", "other", 1);
        SFH_REQUIRE(program_fragment == "other");
    }
    emit_glyph_calls = true;
    SFH_REQUIRE(!hooks.identities().find(font_data));
    object_release_calls = 0;
    proxy_alloc_calls = 0;
    proxy_init_calls = 0;
    observed_glyph_calls = 0;
    texture_getter_calls = 0;
    super_texture_lookup_calls = 0;
    autorelease_calls = 0;
    observed_codepoints.clear();
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);
    SFH_REQUIRE(hooks.identities().find(font_data) == "Baskerville");
    const uint16_t western[] = {0x2018, 0x2019, 0x201C, 0x201D, 0x2014, 0x2026, 0x00A0};
    const auto run_selector = object_selector("runForChars:size:kerning:");
    const auto original_result = pointer_at<sfh::ObjcId>(500);
    if (!enlarged) {
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, western,
                                       static_cast<uint32_t>(std::size(western)), 1.5f) == original_result);
    }
    SFH_REQUIRE(route_logger.flush());
    {
        std::ifstream western_log(route_log_path, std::ios::binary);
        SFH_REQUIRE(western_log.peek() == std::char_traits<char>::eof());
    }

    const uint16_t unavailable[] = {0x0378u, 0x0379u};
    for (const auto& codepoint : unavailable) {
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, &codepoint, 1, 1.5f) == original_result);
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, &codepoint, 1, 1.5f) == original_result);
    }
    utf8_value = "Helvetica";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, unavailable, 1, 1.5f) == original_result);
    utf8_value = "Baskerville";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);
    SFH_REQUIRE(original_run_calls == (enlarged ? 5 : 6));
    route_logger.close();
    std::ifstream route_log_input(route_log_path, std::ios::binary);
    const std::string route_log{std::istreambuf_iterator<char>{route_log_input},
                                std::istreambuf_iterator<char>{}};
    const auto require_warning_once = [&](std::string_view message) {
        const auto position = route_log.find(message);
        SFH_REQUIRE(position != std::string::npos);
        SFH_REQUIRE(route_log.find(message, position + 1) == std::string::npos);
    };
    require_warning_once("font run original=Baskerville replacement=zh_Baskerville outcome=delegate "
                         "reason=route_missing_glyph length=1 first=U+0378");
    require_warning_once("font run original=Baskerville replacement=zh_Baskerville outcome=delegate "
                         "reason=route_missing_glyph length=1 first=U+0379");
    require_warning_once("font run original=Helvetica replacement=zh_Helvetica outcome=delegate "
                         "reason=route_missing_glyph length=1 first=U+0378");
    SFH_REQUIRE(route_log.find("reason=route_not_external") == std::string::npos);
    original_run_calls = 0;

    const uint16_t mixed[] = {uint16_t(u'A'), 0x4E39u, uint16_t(u'B'), 0};
    emit_glyph_calls = true;
    point_size_value = 23.5f;
    gate.disable();
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 1);
    SFH_REQUIRE(proxy_retain_count == 0);
    SFH_REQUIRE(run_retain_count == 0);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(super_texture_lookup_calls == 0);
    SFH_REQUIRE(observed_glyph_calls == 0);
    SFH_REQUIRE(autorelease_calls == 0);
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));
    gate.enable();

    utf8_value = "Helvetica";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);
    fail_page_proxy_init = true;
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 2);
    SFH_REQUIRE(hooks.mapping_enabled("Helvetica"));
    SFH_REQUIRE(proxy_alloc_calls == 1);
    SFH_REQUIRE(proxy_init_calls == 0);
    SFH_REQUIRE(proxy_retain_count == 0);
    SFH_REQUIRE(texture_retain_count == 0);
    fail_page_proxy_init = false;
    proxy_alloc_calls = 0;
    proxy_init_calls = 0;
    super_texture_lookup_calls = 0;
    texture_getter_calls = 0;
    super_lookup_calls = 0;
    original_dealloc_calls = 0;
    utf8_value = "Baskerville";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);

    sfh::font_data_dealloc_hook(font_data, object_selector("dealloc"));
    super_lookup_calls = 0;
    original_dealloc_calls = 0;
    SFH_REQUIRE(!hooks.identities().find(font_data));
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == run);
    SFH_REQUIRE(hooks.identities().find(font_data) == "Baskerville");
    SFH_REQUIRE(original_run_calls == 2);
    SFH_REQUIRE(observed_glyph_calls == 5);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({u'A', 0x200Bu, u'丹', 0x200Bu, u'B'}));
    SFH_REQUIRE(length_argument == 5);
    SFH_REQUIRE(size_argument == (enlarged ? 29.375f : 23.5f));
    SFH_REQUIRE(run_retain_count == 1);
    SFH_REQUIRE(proxy_retain_count == 2);
    SFH_REQUIRE(proxy_alloc_calls == 1);
    SFH_REQUIRE(proxy_init_calls == 0);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(autorelease_calls == 1);
    SFH_REQUIRE(super_texture_lookup_calls == 0);
    SFH_REQUIRE(texture_getter_calls == 0);
    SFH_REQUIRE(proxies.find(proxy) != nullptr);
    SFH_REQUIRE(proxies.find(proxy)->dynamic_texture != nullptr);
    SFH_REQUIRE(!hooks.identities().find(proxy).has_value());

    const sfh::ObjcObjects objects(api);
    SFH_REQUIRE(objects.release(run));
    SFH_REQUIRE(run_retain_count == 0);
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(proxies.find(proxy));
    SFH_REQUIRE(!hooks.identities().find(proxy).has_value());
    SFH_REQUIRE(super_lookup_calls == 0);
    SFH_REQUIRE(original_dealloc_calls == 0);

    observed_glyph_calls = 0;
    observed_codepoints.clear();
    reenter_run_hook = true;
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == run);
    SFH_REQUIRE(original_run_calls == 3);
    SFH_REQUIRE(observed_glyph_calls == 5);
    SFH_REQUIRE(super_texture_lookup_calls == 0);
    SFH_REQUIRE(texture_getter_calls == 0);
    SFH_REQUIRE(proxy_alloc_calls == 1);
    SFH_REQUIRE(proxy_init_calls == 0);
    SFH_REQUIRE(objects.release(run));
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(super_lookup_calls == 0);
    SFH_REQUIRE(original_dealloc_calls == 0);

    const uint16_t latin_name[] = {u'A', u'B'};
    const uint16_t digits[] = {u'1', u'2'};
    for (const auto* text : {latin_name, digits}) {
        observed_codepoints.clear();
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, text, 2, 0.0f) ==
                    (enlarged ? run : original_result));
        if (enlarged) {
            SFH_REQUIRE(size_argument == 29.375f);
            SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>(text, text + 2));
            SFH_REQUIRE(objects.release(run));
        }
    }
    const auto expected_delegate_calls = enlarged ? 3 : 5;
    SFH_REQUIRE(original_run_calls == expected_delegate_calls);
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));

    super_texture_value = nullptr;
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == run);
    SFH_REQUIRE(original_run_calls == expected_delegate_calls);
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));
    SFH_REQUIRE(super_texture_lookup_calls == 0);
    SFH_REQUIRE(texture_getter_calls == 0);
    SFH_REQUIRE(proxy_alloc_calls == 1);
    SFH_REQUIRE(proxy_init_calls == 0);
    SFH_REQUIRE(objects.release(run));
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(run_retain_count == 0);
    SFH_REQUIRE(texture_retain_count == 0);

    const uint16_t supplementary_han[] = {u'A', 0xD840, 0xDC00};
    observed_codepoints.clear();
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, supplementary_han, 3, 0.0f) == run);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({u'A', 0x200Bu, 0x20000u}));
    SFH_REQUIRE(original_run_calls == expected_delegate_calls);
    SFH_REQUIRE(objects.release(run));

    gate.disable();
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    bad_release_encoding = true;
    SFH_REQUIRE(!hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(!hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(proxies.find(proxy));
    bad_release_encoding = false;
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    hooks.retire_after_rollback();
    SFH_REQUIRE(proxy_retain_count == 0);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(!proxies.find(proxy));
    SFH_REQUIRE(!hooks.identities().find(proxy).has_value());
    const auto dealloc_calls_after_rollback = original_dealloc_calls;
    SFH_REQUIRE(hook_methods[font_data_dealloc] == as_imp(&original_dealloc));
    sfh::font_data_dealloc_hook(font_data, object_selector("dealloc"));
    SFH_REQUIRE(original_dealloc_calls == dealloc_calls_after_rollback + 1);
}


namespace {

template <typename Function>
Function gl_entry(HMODULE module, const char* name) {
    const auto entry = GetProcAddress(module, name);
    SFH_REQUIRE(entry != nullptr);
    return std::bit_cast<Function>(entry);
}

constexpr uint32_t texture_2d = 0x0DE1;
void(WINAPI* test_gl_gen_textures)(int, uint32_t*){};
void(WINAPI* test_gl_bind_texture)(uint32_t, uint32_t){};
void(WINAPI* test_gl_delete_textures)(int, const uint32_t*){};

uint32_t generate_game_texture() {
    uint32_t name{};
    test_gl_gen_textures(1, &name);
    test_gl_bind_texture(texture_2d, name);
    return name;
}

void delete_game_texture(uint32_t name) { test_gl_delete_textures(1, &name); }

void require_dynamic_rgba_pixels(const std::vector<uint8_t>& actual,
                                 const std::vector<uint8_t>& expected, float uv_scale) {
    SFH_REQUIRE(actual.size() == expected.size());
    // GL leaves unused atlas space uninitialized. Check each drawn glyph and
    // the transparent guard sampled by AP_Font_Run, in all four channels.
    for (const auto& glyph : observed_glyphs) {
        const auto width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv_scale));
        const auto height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv_scale));
        if (!width || !height) continue;
        const int x = glyph.texture_x % 2048;
        const int y = glyph.texture_y % 2048;
        SFH_REQUIRE(x >= 5 && y >= 5 && x + width + 5 <= 2048 && y + height + 5 <= 2048);
        for (int row = y - 5; row < y + height + 5; ++row) {
            for (int column = x - 5; column < x + width + 5; ++column) {
                const auto offset = (size_t(row) * 2048 + column) * 4;
                for (size_t channel = 0; channel < 4; ++channel) {
                    SFH_REQUIRE(actual[offset + channel] == expected[offset + channel]);
                }
            }
        }
    }
}

void check_angle_rgba_readback(HMODULE gles, const sfh::DynamicFontAtlas& atlas,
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

void check_dynamic_wgl_draw(sfh::FontHookState& hooks, sfh::HookGate& gate,
                            const sfh::RuntimeApi& api, sfh::DynamicFontAtlas& atlas) {
    const auto gl = LoadLibraryW(L"opengl32.dll");
    SFH_REQUIRE(gl);
    const auto create = gl_entry<HGLRC(WINAPI*)(HDC)>(gl, "wglCreateContext");
    const auto current = gl_entry<BOOL(WINAPI*)(HDC, HGLRC)>(gl, "wglMakeCurrent");
    const auto destroy = gl_entry<BOOL(WINAPI*)(HGLRC)>(gl, "wglDeleteContext");
    const auto window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                       nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SFH_REQUIRE(window);
    const auto dc = GetDC(window);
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
    test_gl_gen_textures = gl_entry<decltype(test_gl_gen_textures)>(gl, "glGenTextures");
    test_gl_bind_texture = gl_entry<decltype(test_gl_bind_texture)>(gl, "glBindTexture");
    test_gl_delete_textures = gl_entry<decltype(test_gl_delete_textures)>(gl, "glDeleteTextures");
    generate_test_texture = &generate_game_texture;
    delete_test_texture = &delete_game_texture;
    const auto read = gl_entry<void(WINAPI*)(uint32_t, int, uint32_t, uint32_t, void*)>(gl, "glGetTexImage");
    const auto error = gl_entry<uint32_t(WINAPI*)()>(gl, "glGetError");
    const auto expected = atlas.copy_page_coverage(0);
    SFH_REQUIRE(expected && expected->size() == size_t(2048) * 2048 * 4);
    const auto prior = generate_game_texture();
    SFH_REQUIRE(sfh::proxy_texture(run_proxy, object_selector("texture")) == pointer_at<sfh::ObjcId>(306));
    SFH_REQUIRE(atlas.pending_uploads(0) == 0 && sfh::DynamicFontAtlas::bound_texture_2d() == prior);
    std::vector<uint8_t> actual(expected->size());
    test_gl_bind_texture(texture_2d, dynamic_texture_name);
    read(texture_2d, 0, 0x1908, 0x1401, actual.data());
    SFH_REQUIRE(error() == 0);
    require_dynamic_rgba_pixels(actual, *expected, atlas.header().uv_scale);
    gate.disable();
    SFH_REQUIRE(gate.wait_idle(1000) && hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(sfh::ObjcObjects(api).release(pointer_at<sfh::ObjcId>(304)));
    SFH_REQUIRE(dynamic_texture_retain_count == 0 && dynamic_texture_name == 0);
    delete_game_texture(prior);
    SFH_REQUIRE(current(nullptr, nullptr) && destroy(context));
    SFH_REQUIRE(ReleaseDC(window, dc) && DestroyWindow(window));
}

void check_dynamic_draw(sfh::FontHookState& hooks, sfh::HookGate& gate,
                        const sfh::RuntimeApi& api, sfh::DynamicFontAtlas& atlas) {
    const auto game = sfh::test::game_directory();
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

    test_gl_gen_textures = gl_entry<decltype(test_gl_gen_textures)>(gles, "glGenTextures");
    test_gl_bind_texture = gl_entry<decltype(test_gl_bind_texture)>(gles, "glBindTexture");
    test_gl_delete_textures = gl_entry<decltype(test_gl_delete_textures)>(gles, "glDeleteTextures");
    const auto get_integer = gl_entry<void(WINAPI*)(uint32_t, int*)>(gles, "glGetIntegerv");
    const auto is_texture = gl_entry<unsigned char(WINAPI*)(uint32_t)>(gles, "glIsTexture");
    generate_test_texture = &generate_game_texture;
    delete_test_texture = &delete_game_texture;

    const auto prior = generate_game_texture();
    const auto selector = object_selector("texture");
    const auto texture = pointer_at<sfh::ObjcId>(306);
    SFH_REQUIRE(atlas.pending_uploads(0) > 0);
    // A stale pre-existing GL error is drained so initial upload still succeeds.
    test_gl_bind_texture(0, prior);
    SFH_REQUIRE(sfh::proxy_texture(run_proxy, selector) == texture);
    SFH_REQUIRE(dynamic_texture_creations == 1);
    const auto name = dynamic_texture_name;
    SFH_REQUIRE(is_texture(name) && atlas.pending_uploads(0) == 0);
    SFH_REQUIRE(dynamic_texture_width == 2048 && dynamic_texture_height == 2048);
    int binding{};
    get_integer(0x8069, &binding); // GL_TEXTURE_BINDING_2D
    SFH_REQUIRE(static_cast<uint32_t>(binding) == prior);
    check_angle_rgba_readback(gles, atlas, name);
    const auto other_context = create_context(display, config, nullptr, context_attrs);
    SFH_REQUIRE(other_context && make_current(display, surface, surface, other_context));
    SFH_REQUIRE(sfh::proxy_texture(run_proxy, selector) == nullptr);
    SFH_REQUIRE(make_current(display, surface, surface, context));
    SFH_REQUIRE(sfh::proxy_texture(run_proxy, selector) == texture);
    SFH_REQUIRE(dynamic_texture_creations == 1 && dynamic_texture_name == name);

    allocate_second_run = true;
    uint16_t repeated_text[]{u'A', 0x4E39, u'\r', u'\n', u'A'};
    const auto first_glyphs = observed_glyphs;
    const auto first_tokens = observed_tokens;
    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto run_selector = object_selector("runForChars:size:kerning:");
    const auto second_run = pointer_at<sfh::ObjcId>(307);
    point_size_value = 23.0f;
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, repeated_text, 5, 2.5f) == second_run);
    SFH_REQUIRE(size_argument == 23.0f && kerning_argument == 2.5f);
    SFH_REQUIRE(observed_tokens == first_tokens && observed_glyphs.size() == first_glyphs.size());
    for (size_t i = 0; i < first_glyphs.size(); ++i) {
        SFH_REQUIRE(observed_glyphs[i].codepoint == first_glyphs[i].codepoint);
        SFH_REQUIRE(observed_glyphs[i].texture_x == first_glyphs[i].texture_x);
        SFH_REQUIRE(observed_glyphs[i].texture_y == first_glyphs[i].texture_y);
    }
    SFH_REQUIRE(second_run_proxy == run_proxy && atlas.pending_uploads(0) == 0);

    const sfh::ObjcObjects objects(api);
    SFH_REQUIRE(objects.release(second_run));
    repeated_text[1] = 0x6587;
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, repeated_text, 5, 0) == second_run);
    SFH_REQUIRE(second_run_proxy == run_proxy && atlas.pending_uploads(0) > 0);
    SFH_REQUIRE(observed_glyphs[2].codepoint == 0x6587);
    gate.disable();
    SFH_REQUIRE(gate.wait_idle(1000));
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(proxy_retain_count == 2 && dynamic_texture_retain_count == 1);

    // A wrong-context call leaves the update dirty and the same wrapper available for retry,
    // and a stale pre-existing GL error on the owning context is drained before upload.
    SFH_REQUIRE(make_current(display, surface, surface, other_context));
    SFH_REQUIRE(sfh::proxy_texture(second_run_proxy, selector) == nullptr);
    SFH_REQUIRE(atlas.pending_uploads(0) > 0);
    SFH_REQUIRE(make_current(display, surface, surface, context));
    test_gl_bind_texture(0, name);
    SFH_REQUIRE(sfh::proxy_texture(second_run_proxy, selector) == texture);
    SFH_REQUIRE(dynamic_texture_creations == 1 && dynamic_texture_name == name);
    SFH_REQUIRE(atlas.pending_uploads(0) == 0);
    check_angle_rgba_readback(gles, atlas, name);

    SFH_REQUIRE(objects.release(pointer_at<sfh::ObjcId>(304)));
    SFH_REQUIRE(is_texture(name) && sfh::proxy_texture(second_run_proxy, selector) == texture);
    SFH_REQUIRE(objects.release(second_run));
    SFH_REQUIRE(dynamic_texture_retain_count == 0 && !is_texture(name));
    delete_game_texture(prior);
    SFH_REQUIRE(make_current(display, nullptr, nullptr, nullptr));
    SFH_REQUIRE(destroy_context(display, other_context) && destroy_context(display, context));
    SFH_REQUIRE(destroy_surface(display, surface) && terminate(display));
}

}

namespace {

void check_h5_line_callbacks(const sfh::RuntimeApi& api, H5Fake& fake, sfh::ObjcId font,
                             sfh::Selector run_selector, uint16_t units_per_em, bool measure) {
    using SplitFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, float, sfh::ObjcId*);
    using FinishFn = void (*)(sfh::ObjcId, sfh::Selector);
    const auto split = std::bit_cast<SplitFn>(hook_methods[h5_split]);
    const auto finish = std::bit_cast<FinishFn>(hook_methods[h5_finish]);
    const auto split_selector = pointer_at<sfh::Selector>(h5_split);
    const auto finish_selector = pointer_at<sfh::Selector>(h5_finish);
    const sfh::ObjcObjects objects(api);
    const auto source = h5_id(&fake.run);
    const auto release_split_runs = [&] {
        for (auto& run : fake.split_runs) {
            if (run.references) SFH_REQUIRE(objects.release(h5_id(&run)));
        }
        fake.splits = 0;
        fake.split_widths.clear();
    };

    const uint16_t punctuation[]{0xFF08, 0x4E39, u' ', 0x6587, 0xFF0C, 0x4E39};
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, punctuation, 6, 0.0f) == source);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({0xFF08, 0x4E39, u' ', 0x6587, 0xFF0C, 0x200B, 0x4E39}));
    SFH_REQUIRE(observed_tokens[2] == 1 && observed_tokens[5] == 1);
    const auto original_glyphs = observed_glyphs;
    int candidate_advance = original_glyphs[4].x_advance;
    for (size_t i = 0; i < 4; ++i) {
        candidate_advance += original_glyphs[i].x_advance + fake.kerning[i];
    }
    const float candidate_width = candidate_advance * point_size_value / units_per_em;
    const float width = candidate_width - 0.15f * point_size_value;
    fake.run.origin = {7.0f, 11.0f};
    fake.original_split_at = 2;
    fake.retried_split_at = 5;
    sfh::ObjcId tail{};
    const auto split_start = std::chrono::steady_clock::now();
    const auto head = split(source, split_selector, width, &tail);
    const auto split_elapsed = std::chrono::steady_clock::now() - split_start;
    SFH_REQUIRE(fake.split_widths.size() == 2 && fake.split_widths[0] == width);
    SFH_REQUIRE(fake.split_widths[1] >= candidate_width && fake.split_widths[1] > width);
    SFH_REQUIRE(head == h5_id(&fake.split_runs[2]) && tail == h5_id(&fake.split_runs[3]));
    SFH_REQUIRE(fake.rebuilt.references == 0);
    fake.line_runs = {head};
    auto& styled = *h5_get_run(head);
    styled.color = {{.25f, .5f, .75f, 1.f}};
    styled.url = pointer_at<sfh::ObjcId>(901);
    styled.image = pointer_at<sfh::ObjcId>(902);
    fake.label = {pointer_at<sfh::ObjcClass>(h5_label_class), h5_id(&fake.line_runs),
                  width, {candidate_width, 11.0f}, h5_id(&fake.alignment), 2};
    fake.alignment = 1;
    finish(h5_id(&fake.label), finish_selector);
    SFH_REQUIRE(fake.replacements == 1 && fake.line_runs.front() == h5_id(&fake.rebuilt));
    SFH_REQUIRE(fake.rebuilt.start == 0 && fake.rebuilt.end == 5);
    SFH_REQUIRE(fake.split_runs[3].start == 6 && fake.split_runs[3].end == 7);
    SFH_REQUIRE(fake.rebuilt.origin.x == 7.0f && fake.rebuilt.origin.y == 11.0f);
    SFH_REQUIRE(std::memcmp(&fake.rebuilt.color, &styled.color, sizeof(RenderColor)) == 0);
    SFH_REQUIRE(fake.rebuilt.url == styled.url && fake.rebuilt.image == styled.image);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({0xFF08, 0x4E39, u' ', 0x6587, 0xFF0C}));
    const auto opening_shift = observed_glyphs[0].offset_x - original_glyphs[0].offset_x;
    SFH_REQUIRE(opening_shift < 0);
    SFH_REQUIRE(observed_glyphs[0].box_right - original_glyphs[0].box_right == opening_shift);
    SFH_REQUIRE(observed_glyphs[0].x_advance - original_glyphs[0].x_advance == opening_shift);
    SFH_REQUIRE(observed_glyphs[4].x_advance < original_glyphs[4].x_advance);
    if (measure) {
        std::printf("H5 split/retry/rebake: 1 call in %.3f us\n",
                    std::chrono::duration<double, std::micro>(split_elapsed).count());
    }
    fake.line_runs.clear();
    SFH_REQUIRE(objects.release(h5_id(&fake.rebuilt)));
    SFH_REQUIRE(objects.release(h5_id(&fake.rebuilt)));
    fake.alignment = 0;
    fake.finishes = fake.replacements = 0;
    release_split_runs();

    const auto deallocations = fake.deallocations;
    SFH_REQUIRE(objects.release(source));
    SFH_REQUIRE(fake.deallocations == deallocations + 1);
    // Simulate reuse of the same Objective-C address and data pointer by an untracked run.
    fake.run.references = 1;
    SFH_REQUIRE(split(source, split_selector, width, &tail) == h5_id(&fake.split_runs[0]));
    SFH_REQUIRE(fake.split_widths.size() == 1 && fake.split_widths[0] == width);
    SFH_REQUIRE(objects.release(source));
    release_split_runs();

    const uint16_t chinese[]{0x4E39, 0x6587, 0x4E39};
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, chinese, 3, 0.0f) == source);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({0x4E39, 0x200B, 0x6587, 0x200B, 0x4E39}));
    const float line_width = (observed_glyphs[0].x_advance + observed_glyphs[1].x_advance +
        observed_glyphs[2].x_advance) * point_size_value / units_per_em;
    fake.run.origin = {2.0f, 3.0f};
    fake.original_split_at = 3;
    const auto line = split(source, split_selector, line_width + 2.0f, &tail);
    SFH_REQUIRE(line == h5_id(&fake.split_runs[0]));
    SFH_REQUIRE(fake.split_widths.size() == 1);
    SFH_REQUIRE(objects.release(source));

    fake.line_runs = {line};
    fake.label = {pointer_at<sfh::ObjcClass>(h5_label_class), h5_id(&fake.line_runs),
                  line_width + 2.0f, {line_width, 3.0f}, h5_id(&fake.alignment), 2};
    finish(h5_id(&fake.label), finish_selector);
    SFH_REQUIRE(fake.finishes == 1 && fake.replacements == 1);
    const auto adjusted = fake.line_runs.front();
    const auto* adjusted_run = h5_get_run(adjusted);
    SFH_REQUIRE(adjusted_run && adjusted != line && adjusted_run->end == 3);
    SFH_REQUIRE(adjusted_run->origin.x == 2.0f && adjusted_run->origin.y == 3.0f);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({0x4E39, 0x200B, 0x6587}));
    SFH_REQUIRE(observed_glyphs[1].x_advance > 0);
    SFH_REQUIRE(std::fabs(fake.finished_cursor_x - fake.label.width) <= point_size_value / units_per_em);
    fake.line_runs.clear();
    SFH_REQUIRE(objects.release(adjusted)); // array retain
    SFH_REQUIRE(objects.release(adjusted)); // run's autorelease
    release_split_runs();
}

}

SFH_TEST(font_hook_h5_runtime_child) {
    wchar_t mode[16]{};
    const auto mode_length = GetEnvironmentVariableW(L"SFH_H5_RUNTIME_CHILD", mode, 16);
    if (!mode_length || mode_length >= 16) return;

    reset_hook_fake();
    H5Fake fake;
    h5_fake = &fake;
    fake.bad_method = std::wcscmp(mode, L"bad_method") == 0;
    fake.bad_ivar = std::wcscmp(mode, L"bad_ivar") == 0;
    hook_methods[h5_split] = as_imp(&h5_original_split);
    hook_methods[h5_dealloc] = as_imp(&h5_original_dealloc);
    hook_methods[h5_finish] = as_imp(&h5_original_finish);
    dynamic_texture_class = true;
    const auto directory = L"sfh_h5_hook_config_" + std::to_wstring(GetCurrentProcessId());
    const auto root = make_hook_config_root("1.0", "bold", directory.c_str());
    const auto config = sfh::load_config(root);
    std::filesystem::remove(root / L"mods" / L"SorceryFontHook.ini");
    std::filesystem::remove(root / L"mods");
    std::filesystem::remove(root / L"fonts");
    std::filesystem::remove(root);
    SFH_REQUIRE(config.config.has_value());
    SFH_REQUIRE(config.config->typography_mode() == sfh::TypographyMode::strict_mode);
    const auto western = make_master({u'?', u' ', u'A', 0xFF08, 0xFF0C});
    auto api = h5_object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    const auto proxy_class = sfh::register_proxy_class(bridge, proxies);
    SFH_REQUIRE(proxy_class);
    sfh::HookGate gate;
    sfh::FontHookState hooks(api, *config.config, proxies, proxy_class, nullptr);
    auto atlas = make_dynamic_atlas(*western);
    auto* atlas_view = atlas.get();
    SFH_REQUIRE(hooks.bind_dynamic_atlas("Baskerville", western, std::move(atlas)));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    const bool valid_line_abi = !fake.bad_method && !fake.bad_ivar;
    SFH_REQUIRE((hook_methods[h5_split] != as_imp(&h5_original_split)) == valid_line_abi);
    SFH_REQUIRE((hook_methods[h5_dealloc] != as_imp(&h5_original_dealloc)) == valid_line_abi);
    SFH_REQUIRE((hook_methods[h5_finish] != as_imp(&h5_original_finish)) == valid_line_abi);
    gate.enable();

    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto font_data = pointer_at<sfh::ObjcId>(401);
    const auto run = h5_id(&fake.run);
    const auto run_selector = object_selector("runForChars:size:kerning:");
    const sfh::ObjcObjects objects(api);
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
        pointer_at<sfh::ObjcId>(301), pointer_at<sfh::ObjcId>(302)) == font_data);

    const uint16_t mixed[]{u'A', 0x4E39};
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, mixed, 2, 0.0f) == run);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({u'A', 0x200B, 0x4E39}));
    SFH_REQUIRE(observed_tokens[1] == static_cast<uint8_t>(sfh::BreakToken::word));
    const auto units_per_em = western->header().units_per_em;
    const auto han = atlas_view->resolve(mixed[1]);
    SFH_REQUIRE(han && han->metrics.em_units > 0.0f);
    const auto sixth_cjk_em = std::lround(han->metrics.em_units / 6.0f);
    SFH_REQUIRE(observed_glyphs[1].x_advance == sixth_cjk_em);
    SFH_REQUIRE(fake.kerning.size() == 2);
    const auto zero_kern = fake.kerning;
    const auto first_proxy = run_proxy;
    SFH_REQUIRE(objects.release(run));

    uint16_t repeated[]{u'A', 0x4E39};
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, repeated, 2, 0.0f) == run);
    SFH_REQUIRE(run_proxy == first_proxy && fake.kerning == zero_kern);
    SFH_REQUIRE(observed_glyphs[1].x_advance == sixth_cjk_em);
    SFH_REQUIRE(objects.release(run));
    constexpr float ns_kern = 1.25f;
    for (const float points : {18.0f, 23.0f}) {
        point_size_value = points;
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, repeated, 2, ns_kern) == run);
        SFH_REQUIRE(size_argument == points && kerning_argument == ns_kern);
        SFH_REQUIRE(run_proxy == first_proxy);
        SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({u'A', 0x200B, 0x4E39}));
        const auto compensation = std::lround(ns_kern * units_per_em / points);
        SFH_REQUIRE(fake.kerning.size() == 2);
        SFH_REQUIRE(fake.kerning[0] == zero_kern[0] - compensation);
        SFH_REQUIRE(fake.kerning[1] == zero_kern[1]);
        SFH_REQUIRE(objects.release(run));
    }
    repeated[1] = 0x6587;
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, repeated, 2, 0.0f) == run);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({u'A', 0x200B, 0x6587}));
    SFH_REQUIRE(fake.kerning == zero_kern);
    SFH_REQUIRE(objects.release(run));

    wchar_t perf[2]{};
    const bool measure = valid_line_abi && GetEnvironmentVariableW(L"SFH_H5_PERF", perf, 2) == 1 && perf[0] == L'1';
    if (measure) {
        constexpr uint16_t chinese[]{0x4E39, 0x6587, 0x4E39, 0x6587, 0x4E39, 0x6587};
        const auto invoke_run = [&] {
            return sfh::font_run_hook(font, run_selector, chinese, 6, ns_kern);
        };
        SFH_REQUIRE(invoke_run() == run && objects.release(run));
        fake.capture = false;
        constexpr unsigned iterations = 100'000;
        unsigned successes{};
        using Clock = std::chrono::steady_clock;
        Clock::duration hook_time{};
        const auto start = Clock::now();
        for (unsigned i = 0; i < iterations; ++i) {
            const auto call_start = Clock::now();
            const auto result = invoke_run();
            hook_time += Clock::now() - call_start;
            successes += result == run && objects.release(result);
        }
        const auto elapsed = std::chrono::duration<double, std::milli>(
            Clock::now() - start).count();
        SFH_REQUIRE(successes == iterations);
        std::printf("H5 %u cached Chinese runs: font_run_hook %.3f ms, including fake release %.3f ms\n",
                    iterations, std::chrono::duration<double, std::milli>(hook_time).count(), elapsed);
        fake.capture = true;
    }
    if (valid_line_abi) check_h5_line_callbacks(api, fake, font, run_selector, units_per_em, measure);

    SFH_REQUIRE(original_run_calls == 0);
    gate.disable();
    SFH_REQUIRE(gate.wait_idle(1000) && hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(hook_methods[h5_split] == as_imp(&h5_original_split));
    SFH_REQUIRE(hook_methods[h5_dealloc] == as_imp(&h5_original_dealloc));
    SFH_REQUIRE(hook_methods[h5_finish] == as_imp(&h5_original_finish));
    hooks.retire_after_rollback();
    h5_fake = nullptr;
}

SFH_TEST(font_hook_h5_runs_in_isolated_runtime) {
    SFH_REQUIRE(run_hook_child_process(L"SFH_H5_RUNTIME_CHILD", L"font_hook_h5_runtime_child", L"1", 0) == 0);
    SFH_REQUIRE(run_hook_child_process(L"SFH_H5_RUNTIME_CHILD", L"font_hook_h5_runtime_child", L"bad_method", 0) == 0);
    SFH_REQUIRE(run_hook_child_process(L"SFH_H5_RUNTIME_CHILD", L"font_hook_h5_runtime_child", L"bad_ivar", 0) == 0);
}

SFH_TEST(font_hook_render_refresh_switches_language_and_preserves_mixed_runs) {
    if (GetEnvironmentVariableW(L"SFH_FONT_LOCALE_CHILD", nullptr, 0) == 0) {
        SFH_REQUIRE(run_hook_child_process(L"SFH_FONT_LOCALE_CHILD",
            L"font_hook_render_refresh_switches_language_and_preserves_mixed_runs", L"1", 0) == 0);
        return;
    }
    reset_hook_fake();
    H5Fake fake;
    h5_fake = &fake;
    hook_methods[h5_split] = as_imp(&h5_original_split);
    hook_methods[h5_dealloc] = as_imp(&h5_original_dealloc);
    hook_methods[h8_render] = as_imp(+[](sfh::ObjcId, sfh::Selector, RenderTransform bounds, RenderColor) {
        h5_fake->rendered = bounds;
    });
    dynamic_texture_class = true;
    const auto config = sfh::load_config(make_hook_config_root("1.25"));
    SFH_REQUIRE(config.config);
    const auto western = make_master({u'?', u' ', u'A'});
    auto api = h5_object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    using Render = void (*)(sfh::ObjcId, sfh::Selector, RenderTransform, RenderColor);
    std::array<int, 4> calls{};
    std::size_t call_count{};
    struct Listener {
        int number;
        std::array<int, 4>& calls;
        std::size_t& count;
        sfh::LocaleState& locale;
        sfh::ObjcId run;
        sfh::Selector selector;
    };
    const auto run = h5_id(&fake.run);
    const auto render_selector = bridge.selector("renderWithBoundsToGL:color:");
    Listener first{1, calls, call_count, locale, run, render_selector};
    Listener second{2, calls, call_count, locale, run, render_selector};
    const auto record = +[](void* context, sfh::LocaleMode mode) noexcept {
        const auto& listener = *static_cast<const Listener*>(context);
        SFH_REQUIRE(listener.count < listener.calls.size());
        listener.calls[listener.count++] = mode == sfh::LocaleMode::en ? listener.number : -listener.number;
        if (listener.number == 1 && mode == sfh::LocaleMode::en) {
            listener.locale.set_mode(sfh::LocaleMode::zh);
            std::bit_cast<Render>(hook_methods[h8_render])(listener.run, listener.selector, {}, {});
        }
    };
    SFH_REQUIRE(locale.register_refresh_listener(&first, record));
    sfh::FontHookState hooks(api, *config.config, proxies, sfh::register_proxy_class(bridge, proxies), nullptr, &locale);
    SFH_REQUIRE(hooks.bind_dynamic_atlas("Baskerville", western, make_dynamic_atlas(*western)));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    SFH_REQUIRE(locale.register_refresh_listener(&second, record));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    gate.enable();

    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto font_data = pointer_at<sfh::ObjcId>(401);
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
        pointer_at<sfh::ObjcId>(301), pointer_at<sfh::ObjcId>(302)) == font_data);
    const auto run_selector = object_selector("runForChars:size:kerning:");
    const auto render = std::bit_cast<Render>(hook_methods[h8_render]);
    const uint16_t latin[]{u'A'};
    const uint16_t mixed[]{u'A', 0x4E39};
    const auto require_dynamic = [&](std::span<const uint16_t> input, const std::vector<uint32_t>& visible) {
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, input.data(), static_cast<uint32_t>(input.size()), 0.f) == run);
        SFH_REQUIRE(size_argument == point_size_value * 1.25f);
        SFH_REQUIRE(observed_visible_codepoints() == visible);
    };
    const sfh::ObjcObjects objects(api);
    const auto generation = locale.generation();
    locale.set_mode(sfh::LocaleMode::zh);
    SFH_REQUIRE(locale.generation() == generation);
    require_dynamic(latin, {u'A'});
    SFH_REQUIRE(objects.release(run));
    require_dynamic(mixed, {u'A', 0x4E39});
    render(run, render_selector, {}, {});
    SFH_REQUIRE(call_count == 0);
    SFH_REQUIRE(objects.release(run));

    locale.set_mode(sfh::LocaleMode::en);
    locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(locale.generation() == generation + 1);
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, latin, 1, 0.f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 1);
    require_dynamic(mixed, {u'A', 0x4E39});
    SFH_REQUIRE(call_count == 0);
    render(run, render_selector, {.002f, 0, 0, -.002f, 0, .0048f}, {});
    SFH_REQUIRE(call_count == 2 && calls[0] == 1 && calls[1] == 2);
    SFH_REQUIRE(fake.rendered.ty == .0048f);
    SFH_REQUIRE(objects.release(run));

    locale.set_mode(sfh::LocaleMode::zh);
    SFH_REQUIRE(locale.generation() == generation + 2);
    require_dynamic(mixed, {u'A', 0x4E39});
    render(run, render_selector, {}, {});
    SFH_REQUIRE((calls == std::array{1, 2, -1, -2}));
    render(run, render_selector, {}, {});
    SFH_REQUIRE(call_count == 4);
    SFH_REQUIRE(objects.release(run));
    require_dynamic(latin, {u'A'});
    SFH_REQUIRE(original_run_calls == 1);
    SFH_REQUIRE(objects.release(run));

    gate.disable();
    SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
    hooks.retire_after_rollback();
    locale.unregister_refresh_listener(&first);
    locale.unregister_refresh_listener(&second);
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    h5_fake = nullptr;
}

namespace {

// The pixel cases run at one display pixel per point with zero tracking.
void check_r2_line_callbacks(H5Fake& fake, const sfh::ObjcObjects& objects, sfh::ObjcId font,
                             const std::function<void(sfh::ObjcId, float)>& check_render) {
    const auto run_selector = object_selector("runForChars:size:kerning:");
    const auto split = std::bit_cast<decltype(&h5_original_split)>(hook_methods[h5_split]);
    const auto finish = std::bit_cast<decltype(&h5_original_finish)>(hook_methods[h5_finish]);
    const auto init = std::bit_cast<decltype(&original_init_with_run)>(hook_methods[r2_init_run]);
    SFH_REQUIRE(split != &h5_original_split && finish != &h5_original_finish);
    SFH_REQUIRE((init != nullptr) == fake.has_positions && init != &original_init_with_run);
    const auto split_selector = pointer_at<sfh::Selector>(h5_split);
    float pixels_per_unit{};
    const auto make_run = [&](const uint16_t* text, uint32_t count) {
        const auto run = sfh::font_run_hook(font, run_selector, text, count, 0.f);
        SFH_REQUIRE(h5_get_run(run) && fake.kerning.size() + 1 == observed_glyphs.size());
        const auto* header = sfh::proxy_header(run_proxy, object_selector("header"));
        SFH_REQUIRE(header && std::abs(header->uv_scale * header->units_per_em - size_argument) < .0001f);
        pixels_per_unit = header->uv_scale;
        return run;
    };
    const auto width = [&](size_t begin, size_t end) {
        int units = observed_glyphs.at(end - 1).x_advance;
        for (size_t i = begin; i + 1 < end; ++i) units += observed_glyphs[i].x_advance + fake.kerning[i];
        return units * pixels_per_unit;
    };
    const auto finish_line = [&](float natural, float target) {
        fake.label = {pointer_at<sfh::ObjcClass>(h5_label_class), h5_id(&fake.line_runs),
                      target, {natural, 0.f}, h5_id(&fake.alignment), 2};
        fake.replacements = 0;
        finish(h5_id(&fake.label), pointer_at<sfh::Selector>(h5_finish));
        SFH_REQUIRE(fake.replacements == 1);
        const auto rebuilt = fake.line_runs.front();
        SFH_REQUIRE(h5_get_run(rebuilt) && h5_get_run(rebuilt)->references == 2);
        fake.line_runs.clear();
        SFH_REQUIRE(objects.release(rebuilt)); // line array
        SFH_REQUIRE(objects.release(rebuilt)); // autorelease
        for (auto& run : fake.split_runs) {
            if (run.references) SFH_REQUIRE(objects.release(h5_id(&run)));
        }
        fake.splits = 0;
        fake.split_widths.clear();
    };

    for (const auto separator : {u'\n', u' '}) {
        // The invisible break leaves a fractional prefix before the next pixel glyph.
        const uint16_t text[]{separator, 0x200B, u'A', 0x5A01, 0x80FD, separator, 0x6587};
        const auto parent = make_run(text, init ? 7 : 5);
        const auto token = separator == u'\n' ? sfh::BreakToken::both : sfh::BreakToken::word;
        SFH_REQUIRE(observed_tokens.size() == (init ? 9u : 7u));
        SFH_REQUIRE(observed_tokens.front() == static_cast<uint8_t>(token));
        const float child_width = width(1, 7);
        const float prefix = width(0, 2) - width(1, 2);
        SFH_REQUIRE(std::abs(prefix - std::round(prefix)) > .1f);
        float positions[9]{0.f, 123.5f};
        if (separator == u' ') fake.run.positions = positions;
        sfh::ObjcId child{};
        if (init) {
            const auto selector = pointer_at<sfh::Selector>(r2_init_run);
            const auto empty = init(h5_id(&fake.split_runs[2]), selector, parent, 0, 0);
            check_render(empty, 0.f);
            child = init(h5_id(&fake.split_runs[3]), selector, parent, 1, 7);
            SFH_REQUIRE(observed_tokens[7] == static_cast<uint8_t>(token));
        } else {
            fake.original_split_at = 0;
            const auto empty = split(parent, split_selector, separator == u' ' ? 0.f : 1.f, &child);
            SFH_REQUIRE(empty == h5_id(&fake.split_runs[0]) && child == h5_id(&fake.split_runs[1]));
            check_render(empty, 0.f);
        }
        const auto* part = h5_get_run(child);
        SFH_REQUIRE(part && child != parent && part->start == 1 && part->end == 7);
        check_render(child, fake.has_positions && fake.run.positions ? positions[1] : prefix);

        // A one-glyph wrapped run ends the line. Only the preceding child can absorb the extra width.
        const uint16_t pair[]{0x5A01, 0x80FD};
        const auto end_run = make_run(pair, 2);
        const float last_width = width(0, 1);
        fake.original_split_at = fake.retried_split_at = 1;
        sfh::ObjcId tail{};
        const auto last = split(end_run, split_selector, last_width, &tail);
        SFH_REQUIRE(last && tail && objects.release(parent));
        fake.line_runs = {child, last};
        const float natural = child_width + last_width;
        finish_line(natural, natural + 3.4f);
        SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({0x200B, u'A', 0x200B, 0x5A01, 0x200B, 0x80FD}));
        SFH_REQUIRE(std::abs(fake.finished_cursor_x - fake.label.width) <= .5f);
        SFH_REQUIRE(objects.release(end_run));
    }

    for (const auto punctuation : {u'，', u'。'}) {
        // Keep the quoted tail together so punctuation compression cannot fit it on the first line.
        const uint16_t text[]{u'“', 0x5A01, 0x80FD, 0x5A01, 0x80FD, punctuation, u'“', 0x6587, u'”'};
        float optical_width{};
        for (const float adjustment : {0.f, -1.35f, 3.4f}) {
            const auto parent = make_run(text, std::size(text));
            SFH_REQUIRE(observed_codepoints.size() == 13 && observed_codepoints[9] == 0x200B);
            const auto opening = observed_glyphs.front();
            const auto closing = observed_glyphs[8];
            const float natural = width(0, 9);
            const float target = adjustment == 0.f ? natural : optical_width + adjustment;
            fake.alignment = adjustment > 0.f ? 0 : 1;
            fake.original_split_at = 9;
            sfh::ObjcId tail{};
            const auto head = split(parent, split_selector, target, &tail);
            SFH_REQUIRE(head && tail && fake.splits == 1);
            fake.line_runs = {head};
            finish_line(natural, target);
            SFH_REQUIRE(observed_glyphs.size() == 9 && observed_glyphs.front().offset_x < opening.offset_x);
            const float shift = (observed_glyphs.front().offset_x - opening.offset_x) * pixels_per_unit;
            SFH_REQUIRE(std::abs(shift - std::round(shift)) < .05f);
            SFH_REQUIRE(observed_glyphs.back().x_advance < closing.x_advance);
            const float actual = width(0, 9);
            if (adjustment == 0.f) optical_width = actual;
            else SFH_REQUIRE(std::abs(actual - target) <= .5f);
            SFH_REQUIRE(std::abs(fake.finished_cursor_x - actual) < .05f);
            for (const size_t i : {1u, 3u, 5u, 7u}) {
                SFH_REQUIRE(observed_codepoints[i] == text[(i + 1) / 2]);
                const float x = width(0, i + 1) - width(i, i + 1);
                SFH_REQUIRE(std::abs(x - std::round(x)) < .05f);
            }
            SFH_REQUIRE(objects.release(parent));
        }
    }
}

}

SFH_TEST(font_hook_h8_routes_and_emphasis) {
    char mode[16]{};
    if (!GetEnvironmentVariableA("SFH_H8_RUNTIME_CHILD", mode, sizeof(mode))) {
        for (const auto style : {L"italic", L"bold_italic", L"bold", L"retina", L"dpi_off"})
            SFH_REQUIRE(run_hook_child_process(L"SFH_H8_RUNTIME_CHILD", L"font_hook_h8_routes_and_emphasis", style, 0) == 0);
        return;
    }
    reset_hook_fake();
    H5Fake fake;
    fake.multi_page = true;
    h5_fake = &fake;
    // Exercise both AP_Font_Run ABIs in the existing isolated render processes.
    const bool strict = std::string_view(mode) != "bold_italic";
    fake.has_positions = std::string_view(mode) == "italic";
    auto& now = sfh::motion_test_time;
    now = 1000;
    const bool dpi_off = std::string_view(mode) == "dpi_off";
    const bool with_screen = dpi_off || std::string_view(mode) == "retina";
    if (with_screen) {
        hook_methods[set_screen] = as_imp(+[](sfh::ObjcId, sfh::Selector, TileBounds screen, TileBounds frame, float scale) {
            h5_fake->screen_scale = scale;
            h5_fake->screen_bounds = screen;
            h5_fake->application_frame = frame;
        });
        hook_methods[window_update] = as_imp(+[](sfh::ObjcId, sfh::Selector) { return 7; });
        hook_methods[touch_location] = as_imp(+[](sfh::ObjcId, sfh::Selector, H5Point point) { h5_fake->pointer = point; });
        hook_methods[mouse_hover] = as_imp(+[](sfh::ObjcId, sfh::Selector, H5Point point, sfh::ObjcId) {
            h5_fake->pointer = point;
        });
        hook_methods[map_wheel] = as_imp(+[](sfh::ObjcId, sfh::Selector, float x, float y, H5Point point) {
            h5_fake->pointer = point;
            h5_fake->wheel = {x, y};
            return 3;
        });
        hook_methods[layout_text] = as_imp(+[](sfh::ObjcId, sfh::Selector, float) { h5_fake->layout(); });
    }
    hook_methods[label_dealloc] = as_imp(+[](sfh::ObjcId, sfh::Selector) { ++h5_fake->label_deallocations; });
    using ImageDraw = void (*)(sfh::ObjcId, sfh::Selector, H5Point, RenderTransform, float);
    hook_methods[image_draw] = as_imp(+[](sfh::ObjcId, sfh::Selector, H5Point size, RenderTransform bounds, float) {
        h5_fake->tile_size = size;
        h5_fake->rendered = bounds;
    });
    hook_methods[view_draw] = as_imp(+[](sfh::ObjcId self, sfh::Selector, RenderTransform bounds, float alpha) {
        std::bit_cast<ImageDraw>(hook_methods[image_draw])(reinterpret_cast<TileView*>(self)->background,
            nullptr, {256, 256}, bounds, alpha);
    });
    if (fake.has_positions) hook_methods[r2_init_run] = as_imp(&original_init_with_run);
    hook_methods[h5_split] = as_imp(&h5_original_split);
    hook_methods[h5_dealloc] = as_imp(&h5_original_dealloc);
    hook_methods[h5_finish] = as_imp(&h5_original_finish);
    hook_methods[h8_render] = as_imp(+[](sfh::ObjcId, sfh::Selector, RenderTransform bounds, RenderColor color) {
        h5_fake->rendered = bounds;
        h5_fake->rendered_opacity = color.rgba[3];
        if (h5_fake->check_blend) h5_fake->check_blend();
        SFH_REQUIRE(color.rgba[3] == .75f || color.rgba[3] == 2.75f || color.rgba[3] == 4.75f);
    });
    hook_methods[p2_label_render] = as_imp(+[](sfh::ObjcId, sfh::Selector, RenderTransform bounds, float alpha) {
        SFH_REQUIRE(alpha == .75f);
        const bool was_drawing = std::exchange(h5_fake->drawing_label, true);
        h5_fake->draw_label(bounds);
        h5_fake->drawing_label = was_drawing;
    });
    hook_methods[p2_invalidate_layout] = as_imp(+[](sfh::ObjcId, sfh::Selector) {
        SFH_REQUIRE(!h5_fake->drawing_label);
        ++h5_fake->relayouts;
    });
    hook_methods[22] = as_imp(&original_marker_style);
    hook_methods[23] = as_imp(&original_marker_factory);
    hook_methods[24] = hook_methods[25] = hook_methods[27] = as_imp(+[](sfh::ObjcId self, sfh::Selector) {
        return self;
    });
    dynamic_texture_class = true;
    std::string settings = strict ? "1.25\ntypography_mode=strict" : "1.25";
    if (dpi_off) settings += "\nhigh_dpi=off";
    const auto config = sfh::load_config(make_hook_config_root(settings, with_screen ? "bold" : mode));
    SFH_REQUIRE(config.config);
    SFH_REQUIRE((config.config->typography_mode() == sfh::TypographyMode::strict_mode) == strict);
    auto api = h5_object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    sfh::HookGate gate;
    sfh::FontHookState hooks(api, *config.config, proxies, sfh::register_proxy_class(bridge, proxies));
    const auto western = make_master({u'?', u' ', u'A'});
    sfh::DynamicFontAtlasOptions options;
    options.primary.file = sfh::test::fixtures().parent_path().parent_path() / L"config/font-shared/ChillDuanHeiSongPro_Regular.otf";
    options.calibration = sfh::DynamicFontCalibration{50.f, 0.f};
    options.italic = !with_screen && std::string_view(mode) != "bold";
    options.bold = std::string_view(mode) != "italic";
    if (fake.has_positions) options.subpixel = sfh::FontSubpixel::rgb;
    const std::vector<uint8_t> coverage(1024 * 1024, 100);
    auto atlas = sfh::DynamicFontAtlas::create(options, {*western, coverage});
    SFH_REQUIRE(atlas && hooks.bind_dynamic_atlas("Baskerville", western, std::move(atlas)));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    gate.enable();
    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto option_font = pointer_at<sfh::ObjcId>(405);
    const auto data = pointer_at<sfh::ObjcId>(401);
    SFH_REQUIRE(sfh::font_data_init_hook(data, object_selector("initWithName:data:"),
        pointer_at<sfh::ObjcId>(301), pointer_at<sfh::ObjcId>(302)) == data);
    const sfh::ObjcObjects objects(api);
    const uint16_t body[]{0x5A01, 0x80FD, 0x3002};
    const auto make_run = [&](sfh::ObjcId face, uint32_t count) {
        const auto run = sfh::font_run_hook(face, object_selector("runForChars:size:kerning:"), body, count, 0.f);
        SFH_REQUIRE(h5_get_run(run));
        return run;
    };
    const auto advance = [&](sfh::ObjcId face, uint32_t count) {
        const auto run = make_run(face, count);
        const auto width = observed_glyphs.back().x_advance;
        SFH_REQUIRE(objects.release(run));
        return width;
    };
    const auto set_points = [&](float points) { point_size_value = points / config.config->font_scale(); };
    set_points(20.f);
    const int stop = advance(font, 3);
    const int normal = advance(font, 2);
    SFH_REQUIRE(observed_glyphs.back().texture_x / 2048 == 4);
    utf8_value = "Baskerville-Italic";
    using Getter = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector);
    SFH_REQUIRE(std::bit_cast<Getter>(hook_methods[24])(font, object_selector("italic")) == font);
    SFH_REQUIRE(advance(font, 2) == normal + (options.italic ? 167 : 0));
    SFH_REQUIRE(advance(font, 3) == stop);
    SFH_REQUIRE(advance(option_font, 2) == normal);

    const auto gl = LoadLibraryW(L"opengl32.dll");
    SFH_REQUIRE(gl);
    const auto wgl_proc = gl_entry<PROC(WINAPI*)(LPCSTR)>(gl, "wglGetProcAddress");
    const auto current = gl_entry<BOOL(WINAPI*)(HDC, HGLRC)>(gl, "wglMakeCurrent");
    const auto destroy = gl_entry<BOOL(WINAPI*)(HGLRC)>(gl, "wglDeleteContext");
    const auto viewport = gl_entry<void(WINAPI*)(int, int, int, int)>(gl, "glViewport");
    int width = 2000, height = 1078;
    const auto sdl_path = sfh::test::game_directory() / L"SDL2.dll";
    HMODULE sdl{};
    void* sdl_window{};
    void* sdl_context{};
    HWND window{};
    HDC dc{};
    HGLRC context{};
    if (std::filesystem::exists(sdl_path)) {
        sdl = LoadLibraryExW(sdl_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        SFH_REQUIRE(sdl);
        constexpr uint32_t sdl_init_video = 0x20;
        constexpr uint32_t sdl_window_opengl = 0x2, sdl_window_hidden = 0x8;
        constexpr int sdl_gl_major_version = 17, sdl_gl_minor_version = 18;
        const auto init = gl_entry<int (*)(uint32_t)>(sdl, "SDL_Init");
        const auto set_attribute = gl_entry<int (*)(int, int)>(sdl, "SDL_GL_SetAttribute");
        const auto create_window = gl_entry<void* (*)(const char*, int, int, int, int, uint32_t)>(sdl, "SDL_CreateWindow");
        const auto create_context = gl_entry<void* (*)(void*)>(sdl, "SDL_GL_CreateContext");
        SFH_REQUIRE(init(sdl_init_video) == 0);
        SFH_REQUIRE(set_attribute(sdl_gl_major_version, 3) == 0 && set_attribute(sdl_gl_minor_version, 2) == 0);
        sdl_window = create_window("SorceryFontHook", 0, 0, width, height, sdl_window_opengl | sdl_window_hidden);
        SFH_REQUIRE(sdl_window);
        sdl_context = create_context(sdl_window);
        SFH_REQUIRE(sdl_context && sfh::DynamicFontAtlas::display_scale() == 1.f);
    } else {
        const auto create = gl_entry<HGLRC(WINAPI*)(HDC)>(gl, "wglCreateContext");
        window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, width, height,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        SFH_REQUIRE(window);
        dc = GetDC(window);
        PIXELFORMATDESCRIPTOR format{};
        format.nSize = sizeof(format);
        format.nVersion = 1;
        format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
        format.iPixelType = PFD_TYPE_RGBA;
        format.cColorBits = 32;
        const auto pixel_format = ChoosePixelFormat(dc, &format);
        SFH_REQUIRE(pixel_format && SetPixelFormat(dc, pixel_format, &format));
        context = create(dc);
        SFH_REQUIRE(context && current(dc, context));
    }
    const auto check_main_viewport = [&] {
        viewport(0, 0, width, height);
        const auto vp = sfh::DynamicFontAtlas::viewport_info();
        SFH_REQUIRE(vp.main_framebuffer && vp.width == width && vp.height == height);
    };
    check_main_viewport();
    const auto gen_framebuffers = std::bit_cast<void(WINAPI*)(int, uint32_t*)>(wgl_proc("glGenFramebuffers"));
    const auto bind_framebuffer = std::bit_cast<void(WINAPI*)(uint32_t, uint32_t)>(wgl_proc("glBindFramebuffer"));
    const auto delete_framebuffers = std::bit_cast<void(WINAPI*)(int, const uint32_t*)>(wgl_proc("glDeleteFramebuffers"));
    SFH_REQUIRE(gen_framebuffers && bind_framebuffer && delete_framebuffers);
    constexpr uint32_t framebuffer = 0x8D40;
    uint32_t offscreen{};
    gen_framebuffers(1, &offscreen);
    SFH_REQUIRE(offscreen);
    const auto bind_offscreen = [&] {
        bind_framebuffer(framebuffer, offscreen);
        SFH_REQUIRE(!sfh::DynamicFontAtlas::viewport_info().main_framebuffer);
    };
    const auto bind_main = [&] {
        bind_framebuffer(framebuffer, 0);
        SFH_REQUIRE(sfh::DynamicFontAtlas::viewport_info().main_framebuffer);
    };
    using Render = void (*)(sfh::ObjcId, sfh::Selector, RenderTransform, RenderColor);
    const auto render = std::bit_cast<Render>(hook_methods[h8_render]);
    const auto render_selector = bridge.selector("renderWithBoundsToGL:color:");
    const auto render_run = [&](sfh::ObjcId run, RenderTransform bounds) {
        render(run, render_selector, bounds, {{0, 0, 0, .75f}});
    };
    const auto bounds_at = [&](float scale, float rotation = 0.f) {
        return RenderTransform{2.f * scale / width, rotation, 0, -2.f * scale / height, .0037f, .0048f};
    };
    using LabelRender = void (*)(sfh::ObjcId, sfh::Selector, RenderTransform, float);
    const auto label_render = std::bit_cast<LabelRender>(hook_methods[p2_label_render]);
    const auto label_selector = bridge.selector("renderWithBoundsToGL:alpha:");
    TileView tile{pointer_at<sfh::ObjcId>(901), {512, 256}};
    const RenderTransform transform{2, 1, 3, 4, 6, 7};
    const auto background = std::bit_cast<LabelRender>(hook_methods[view_draw]);
    background(h5_id(&tile), label_selector, transform, 1.f);
    SFH_REQUIRE(fake.tile_size.x == 256 && fake.tile_size.y == 256);
    SFH_REQUIRE(fake.rendered.tx == 6 && fake.rendered.ty == 7);
    tile.extent = {768, 512};
    for (const float span : {1024.f, 479.375f}) {
        const float dx = 2.f * span / width;
        const float dy = -2.f * span / height;
        const auto tile_at = [&](int col, int row) {
            const RenderTransform t{dx / 256, 0, 0, dy / 256, -1 + col * dx, 1 + row * dy};
            background(h5_id(&tile), label_selector, t, .5f);
            SFH_REQUIRE(fake.tile_size.x == 256 && fake.tile_size.y == 256);
            return fake.rendered;
        };
        for (int col : {0, 1}) {
            const auto current_tile = tile_at(col, 0);
            const auto right = tile_at(col + 1, 0);
            const auto below = tile_at(col, 1);
            const float end_x = current_tile.tx + 256 * current_tile.a;
            const float end_y = current_tile.ty + 256 * current_tile.d;
            SFH_REQUIRE(std::abs(end_x - right.tx) * width < .001f);
            SFH_REQUIRE(std::abs(end_y - below.ty) * height < .001f);
            SFH_REQUIRE(std::abs((end_x + 1) * width * .5f - std::round((col + 1) * span)) < .001f);
            SFH_REQUIRE(std::abs((1 - end_y) * height * .5f - std::round(span)) < .001f);
        }
    }
    std::bit_cast<ImageDraw>(hook_methods[image_draw])(tile.background, nullptr, {64, 64}, transform, 1.f);
    SFH_REQUIRE(fake.tile_size.x == 64 && fake.rendered.tx == 6);
    tile.extent = {256, 256};
    background(h5_id(&tile), label_selector, transform, 1.f);
    SFH_REQUIRE(fake.tile_size.x == 256 && fake.rendered.ty == 7);
    const auto draw = [&](float scale, float rotation = 0.f) {
        label_render(h5_id(&fake.label), label_selector, bounds_at(scale, rotation), .75f);
    };
    const auto check_pixel_em = [](float expected) {
        SFH_REQUIRE(observed_glyphs.back().texture_x / 2048 == 1);
        const auto* header = sfh::proxy_header(run_proxy, object_selector("header"));
        SFH_REQUIRE(header && std::abs(header->uv_scale * header->units_per_em - expected) < .0001f);
    };
    const auto check_distance_field = [] {
        SFH_REQUIRE(observed_glyphs.back().texture_x / 2048 == 4);
        const auto* header = sfh::proxy_header(run_proxy, object_selector("header"));
        SFH_REQUIRE(header && std::abs(header->uv_scale * header->units_per_em - 64.f) < .0001f);
    };
    const auto check_unshifted = [&](RenderTransform bounds) {
        SFH_REQUIRE(fake.rendered.tx == bounds.tx && fake.rendered.ty == bounds.ty);
    };
    const auto require_aligned = [&](sfh::ObjcId run, RenderTransform bounds, float start_x = 0.f) {
        const auto origin = h5_get_run(run)->origin;
        const float x = (fake.rendered.tx + bounds.a * (origin.x - start_x) + 1.f) * width * .5f;
        const float y = (fake.rendered.ty + bounds.d * origin.y + 1.f) * height * .5f;
        SFH_REQUIRE(fake.rendered.tx != bounds.tx && fake.rendered.ty != bounds.ty);
        SFH_REQUIRE(std::abs(x - std::round(x)) < .0002f && std::abs(y - std::round(y)) < .0002f);
    };
    const auto check_aligned = [&](sfh::ObjcId run, float scale) {
        h5_get_run(run)->origin = {13.2f, 24.7f};
        render_run(run, bounds_at(scale));
        require_aligned(run, bounds_at(scale));
    };

    const auto cleanup = [&] {
        gate.disable();
        SFH_REQUIRE(gate.wait_idle(1000) && hooks.release_cached_proxies_after_idle());
        for (const auto count : fake.page_references) SFH_REQUIRE(count == 0);
        SFH_REQUIRE(transaction.rollback());
        hooks.retire_after_rollback();
        delete_framebuffers(1, &offscreen);
        if (sdl) {
            gl_entry<void (*)(void*)>(sdl, "SDL_GL_DeleteContext")(sdl_context);
            gl_entry<void (*)(void*)>(sdl, "SDL_DestroyWindow")(sdl_window);
            gl_entry<void (*)()>(sdl, "SDL_Quit")();
            FreeLibrary(sdl);
        } else {
            SFH_REQUIRE(current(nullptr, nullptr) && destroy(context));
            SFH_REQUIRE(ReleaseDC(window, dc) && DestroyWindow(window));
        }
        FreeLibrary(gl);
        h5_fake = nullptr;
    };
    if (with_screen) {
        using SetScreen = void (*)(sfh::ObjcId, sfh::Selector, TileBounds, TileBounds, float);
        using Update = int (*)(sfh::ObjcId, sfh::Selector);
        using Touch = void (*)(sfh::ObjcId, sfh::Selector, H5Point);
        using Hover = void (*)(sfh::ObjcId, sfh::Selector, H5Point, sfh::ObjcId);
        using Wheel = int (*)(sfh::ObjcId, sfh::Selector, float, float, H5Point);
        using Layout = void (*)(sfh::ObjcId, sfh::Selector, float);
        const auto label = h5_id(&fake.label);
        const auto layout = std::bit_cast<Layout>(hook_methods[layout_text]);
        if (sdl && !dpi_off) {
            std::bit_cast<SetScreen>(hook_methods[set_screen])(label, nullptr,
                {{}, {2000, 1078}}, {{}, {2000, 1078}}, 1.f);
            SFH_REQUIRE(fake.screen_scale >= 1.f && int(fake.screen_bounds.size.y * fake.screen_scale) == 1078);
            std::printf("SDL window scale %.3f, logical %.2f x %.2f\n", fake.screen_scale,
                        fake.screen_bounds.size.x, fake.screen_bounds.size.y);
        }
        for (const auto dpi : {96u, 120u, 144u, 168u, 192u}) {
            sfh::test_window_dpi = dpi;
            for (const float native : {1.f, 2.f}) {
                const auto target = dpi_off ? native : (std::max)(native, dpi / 96.f);
                const auto ratio = native / target;
                std::bit_cast<SetScreen>(hook_methods[set_screen])(label, nullptr,
                    {{}, {2560, 1440}}, {{0, 24}, {2560, 1416}}, native);
                SFH_REQUIRE(fake.screen_scale == target);
                SFH_REQUIRE(int(fake.screen_bounds.size.x * target) == int(2560 * native));
                SFH_REQUIRE(int(fake.screen_bounds.size.y * target) == int(1440 * native));
                SFH_REQUIRE(fake.application_frame.origin.y == 24 * ratio);
                SFH_REQUIRE(int(fake.application_frame.size.y * target) == int(1416 * native));
                SFH_REQUIRE(std::bit_cast<Update>(hook_methods[window_update])(label, nullptr) == 7);
                std::bit_cast<Touch>(hook_methods[touch_location])(label, nullptr, {240, 360});
                SFH_REQUIRE(fake.pointer.x == 240 * ratio && fake.pointer.y == 360 * ratio);
                std::bit_cast<Hover>(hook_methods[mouse_hover])(label, nullptr, {360, 240}, label);
                SFH_REQUIRE(fake.pointer.x == 360 * ratio && fake.pointer.y == 240 * ratio);
                SFH_REQUIRE(std::bit_cast<Wheel>(hook_methods[map_wheel])(label, nullptr, -2, 3, {96, 480}) == 3);
                SFH_REQUIRE(fake.pointer.x == 96 * ratio && fake.pointer.y == 480 * ratio);
                SFH_REQUIRE(fake.wheel.x == -2 && fake.wheel.y == 3);
                if (native != 1.f) continue;
                for (const float panel : {1.f, .4265f, .603f}) {
                    fake.parent_scale = panel * 2.f;
                    fake.root_scale = .5f;
                    const float points = panel == 1.f ? 23.f : 35.f;
                    set_points(points);
                    sfh::ObjcId run{};
                    fake.layout = [&] { run = make_run(font, 3); };
                    layout(label, nullptr, 500.f);
                    check_pixel_em(points * target * panel);
                    const auto page = run_proxy;
                    const auto advance_before = observed_glyphs.front().x_advance;
                    const auto kern_before = fake.kerning;
                    fake.draw_label = [&](RenderTransform bounds) { render_run(run, bounds); };
                    for (const float zoom : {.25f, .65f, .95f}) {
                        now += 16;
                        draw(target * panel * zoom);
                        SFH_REQUIRE(fake.relayouts == 0);
                    }
                    auto bounds = bounds_at(target * panel);
                    for (int frame = 0; frame < 16; ++frame) {
                        now += 16;
                        bounds.ty += 5.5f / height;
                        label_render(label, label_selector, bounds, .75f);
                    }
                    for (int elapsed : {50, 70, 380}) {
                        now += elapsed;
                        label_render(label, label_selector, bounds, .75f);
                        SFH_REQUIRE(fake.relayouts == 0);
                    }
                    SFH_REQUIRE(objects.release(run));
                    layout(label, nullptr, 500.f);
                    SFH_REQUIRE(run_proxy == page && observed_glyphs.front().x_advance == advance_before);
                    SFH_REQUIRE(fake.kerning == kern_before && size_argument == points);
                    SFH_REQUIRE(objects.release(run));
                    const auto outside = make_run(font, 2);
                    check_pixel_em(points * target);
                    SFH_REQUIRE(objects.release(outside));
                }
            }
        }
        fake.root_scale = fake.parent_scale = 1.f;
        set_points(35.f);
        sfh::ObjcId popup{};
        fake.layout = [&] { popup = make_run(font, 3); };
        layout(label, nullptr, 500.f);
        check_pixel_em(70.f);
        fake.parent_scale = .4265f;
        fake.draw_label = [&](RenderTransform bounds) {
            SFH_REQUIRE(fake.relayouts == 1);
            SFH_REQUIRE(objects.release(popup));
            layout(label, nullptr, 500.f);
            check_pixel_em(70.f * .4265f);
            render_run(popup, bounds);
        };
        draw(.25f);
        fake.draw_label = [&](RenderTransform bounds) { render_run(popup, bounds); };
        draw(2.f * .4265f);
        now += 500;
        draw(2.f * .4265f);
        SFH_REQUIRE(fake.relayouts == 1 && objects.release(popup));
        cleanup();
        return;
    }
    bind_offscreen();
    const auto ordinary = make_run(font, 2);
    if (sdl) check_pixel_em(20.f);
    else check_distance_field();
    fake.draw_label = [&](RenderTransform bounds) {
        const auto run = make_run(font, 2);
        SFH_REQUIRE(h5_get_run(run)->proxy == h5_get_run(ordinary)->proxy);
        render_run(run, bounds);
        check_unshifted(bounds);
        SFH_REQUIRE(objects.release(run));
    };
    draw(2.5f);
    SFH_REQUIRE(fake.relayouts == 0);
    bind_main();

    set_points(16.f);
    const auto cold = make_run(font, 2);
    if (sdl) check_pixel_em(16.f);
    else check_distance_field();
    SFH_REQUIRE(objects.release(cold));
    fake.draw_label = [&](RenderTransform bounds) { render_run(ordinary, bounds); };
    draw(1.404f);
    SFH_REQUIRE(fake.relayouts == 0);
    now += 120;
    draw(1.404f);
    SFH_REQUIRE(fake.relayouts == 1 && objects.release(ordinary));
    set_points(20.f);
    const auto prelaid = make_run(font, 2);
    check_pixel_em(28.08f);
    check_aligned(prelaid, 1.404f);
    if (fake.has_positions && !GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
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
        fake.check_blend = [&] {
            const auto [factors, color] = get_blend();
            SFH_REQUIRE(factors == (std::array<int, 4>{0x8001, 0x0301, 0, 1}));
            SFH_REQUIRE(color == (std::array<float, 4>{0, 0, 0, 1}));
        };
        render_run(prelaid, bounds_at(1.404f));
        SFH_REQUIRE(fake.rendered_opacity == 2.75f && get_blend() == previous);
        fake.check_blend = [&] { SFH_REQUIRE(get_blend() == previous); };
        auto stretched = bounds_at(1.404f);
        stretched.a *= 1.1f;
        render_run(prelaid, stretched);
        SFH_REQUIRE(fake.rendered_opacity == 4.75f);
        h5_get_run(prelaid)->image = tile.background;
        render_run(prelaid, bounds_at(1.404f));
        SFH_REQUIRE(fake.rendered_opacity == .75f);
        h5_get_run(prelaid)->image = nullptr;
        bind_offscreen();
        render_run(prelaid, bounds_at(1.404f));
        SFH_REQUIRE(fake.rendered_opacity == 4.75f);
        bind_main();
        auto sliding = bounds_at(1.404f);
        sliding.tx += .01f;
        render_run(prelaid, sliding);
        SFH_REQUIRE(fake.rendered_opacity == 4.75f);
        render_run(prelaid, bounds_at(1.404f, .1f));
        SFH_REQUIRE(fake.rendered_opacity == 4.75f);
        fake.check_blend = {};
    } else if (!fake.has_positions) SFH_REQUIRE(fake.rendered_opacity == .75f);
    constexpr float updated_scale = 1.404f * 1.02f;
    for (int frame = 0; frame < 3; ++frame) {
        render_run(prelaid, bounds_at(updated_scale));
        check_unshifted(bounds_at(updated_scale));
    }
    now += 120;
    check_aligned(prelaid, updated_scale);
    const auto rescaled = make_run(font, 2);
    check_pixel_em(20.f * updated_scale);
    SFH_REQUIRE(objects.release(rescaled));

    width = 2560;
    height = 1440;
    if (sdl) gl_entry<void (*)(void*, int, int)>(sdl, "SDL_SetWindowSize")(sdl_window, width, height);
    else SFH_REQUIRE(SetWindowPos(window, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER));
    check_main_viewport();
    if (sdl) SFH_REQUIRE(sfh::DynamicFontAtlas::display_scale() == 1.f);
    fake.draw_label = [&](RenderTransform bounds) {
        render_run(prelaid, bounds);
        check_unshifted(bounds);
    };
    for (int frame = 0; frame < 4; ++frame) {
        draw(1.875f);
        SFH_REQUIRE(fake.relayouts == 1);
    }
    now += 120;
    draw(1.875f);
    draw(1.875f);
    SFH_REQUIRE(fake.relayouts == 2 && objects.release(prelaid));

    const uint16_t mixed[]{u'A', 0x5A01, u'A'};
    const auto run_selector = object_selector("runForChars:size:kerning:");
    const auto toolbar = sfh::font_run_hook(font, run_selector, mixed, 3, 0.f);
    SFH_REQUIRE(h5_get_run(toolbar) && size_argument == 20.f);
    SFH_REQUIRE((observed_visible_codepoints() == std::vector<uint32_t>{u'A', 0x5A01, u'A'}));
    SFH_REQUIRE(observed_glyphs.front().x_advance == western->glyph_for(u'A')->x_advance);
    check_pixel_em(37.5f);
    check_aligned(toolbar, 1.875f);
    std::array<uint16_t, 80> paragraph;
    paragraph.fill(0x5A01);
    const auto line = sfh::font_run_hook(font, run_selector, paragraph.data(), 80, 0.f);
    SFH_REQUIRE(h5_get_run(line) && fake.kerning.size() + 1 == observed_glyphs.size());
    const auto* line_header = sfh::proxy_header(run_proxy, object_selector("header"));
    SFH_REQUIRE(line_header);
    int pen = 0;
    unsigned visible = 0;
    for (size_t i = 0; i < observed_glyphs.size(); ++i) {
        if (observed_glyphs[i].codepoint == 0x5A01) {
            const float x = pen * line_header->uv_scale;
            SFH_REQUIRE(std::abs(x - std::round(x)) < .025f);
            ++visible;
        }
        if (i < fake.kerning.size()) pen += observed_glyphs[i].x_advance + fake.kerning[i];
    }
    SFH_REQUIRE(visible == paragraph.size() && objects.release(line));
    marker_factory_size = 0.f;
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, mixed, 1, 0.f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(marker_factory_size == 20.f);

    bind_offscreen();
    fake.draw_label = [&](RenderTransform bounds) {
        render_run(toolbar, bounds);
        check_unshifted(bounds);
    };
    draw(1.875f);
    draw(2.5f);
    SFH_REQUIRE(fake.relayouts == 2);
    bind_main();
    const auto after_offscreen = make_run(font, 2);
    check_pixel_em(37.5f);
    SFH_REQUIRE(objects.release(after_offscreen));
    SFH_REQUIRE(objects.release(toolbar));

    fake.draw_label = [&](RenderTransform bounds) {
        const auto run = make_run(font, 2);
        check_pixel_em(37.5f);
        render_run(run, bounds);
        SFH_REQUIRE(objects.release(run));
    };
    draw(.25f);
    draw(.4265f);
    const auto small_panel = make_run(font, 2);
    render_run(small_panel, bounds_at(.4265f));
    now += 120;
    render_run(small_panel, bounds_at(.4265f));
    SFH_REQUIRE(objects.release(small_panel));
    const auto normal_panel = make_run(font, 2);
    check_pixel_em(37.5f);
    SFH_REQUIRE(objects.release(normal_panel));

    height = 768;
    if (sdl) gl_entry<void (*)(void*, int, int)>(sdl, "SDL_SetWindowSize")(sdl_window, width, height);
    else SFH_REQUIRE(SetWindowPos(window, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER));
    check_main_viewport();
    const auto capture_main = make_run(font, 2);
    render_run(capture_main, bounds_at(1.f));
    now += 120;
    render_run(capture_main, bounds_at(1.f));
    SFH_REQUIRE(objects.release(capture_main));

    fake.draw_label = [&](RenderTransform bounds) {
        const auto check_nested_run = [&](float em, bool render) {
            const auto run = make_run(font, 2);
            check_pixel_em(em);
            if (render) render_run(run, bounds);
            SFH_REQUIRE(objects.release(run));
        };
        if (!sfh::DynamicFontAtlas::viewport_info().main_framebuffer) {
            check_nested_run(25.f, false);
        } else if (std::abs(bounds.d) < 2.f / height) {
            check_nested_run(18.f, true);
        } else {
            check_nested_run(25.f, true);
            bind_offscreen();
            draw(2.5f);
            bind_main();
            draw(.9f);
            check_nested_run(25.f, true);
        }
    };
    draw(1.25f);
    SFH_REQUIRE(fake.relayouts == 2);
    const auto rotated_prelaid = make_run(font, 2);
    check_pixel_em(20.f);
    fake.draw_label = [&](RenderTransform bounds) {
        render_run(rotated_prelaid, bounds);
        check_unshifted(bounds);
    };
    for (int frame = 0; frame < 4; ++frame) {
        draw(1.25f, .1f);
        SFH_REQUIRE(fake.relayouts == 2);
    }
    now += 120;
    draw(1.25f, .1f);
    SFH_REQUIRE(fake.relayouts == 3);
    draw(1.25f, .1f);
    SFH_REQUIRE(fake.relayouts == 3 && objects.release(rotated_prelaid));
    fake.draw_label = [&](RenderTransform bounds) {
        const auto run = make_run(font, 2);
        check_distance_field();
        render_run(run, bounds);
        check_unshifted(bounds);
        SFH_REQUIRE(objects.release(run));
    };
    draw(1.25f, .1f);
    SFH_REQUIRE(fake.relayouts == 3);

    std::array<sfh::ObjcId, 2> nearby{};
    for (int i = 0; i < 8; ++i) {
        const auto index = i % 2;
        const float points = index ? 17.25f : 17.f;
        set_points(points);
        const auto run = make_run(font, 2);
        check_pixel_em(points);
        if (i < 2) nearby[index] = run_proxy;
        else SFH_REQUIRE(nearby[index] == run_proxy);
        SFH_REQUIRE(objects.release(run));
    }
    set_points(20.f);
    const auto plain_run = make_run(option_font, 2);
    check_pixel_em(20.f);
    const auto plain_pixel_advance = observed_glyphs.back().x_advance;
    SFH_REQUIRE(objects.release(plain_run));

    std::bit_cast<void (*)(sfh::ObjcId, sfh::Selector)>(hook_methods[22])(option_font, object_selector("restyleIfNeeded"));
    const auto marker = make_run(option_font, 2);
    check_distance_field();
    const auto map_bounds = bounds_at(.5f);
    render_run(marker, map_bounds);
    check_unshifted(map_bounds);
    SFH_REQUIRE(objects.release(marker));
    const auto emphasis_run = make_run(font, 2);
    check_pixel_em(20.f);
    SFH_REQUIRE(observed_glyphs.back().x_advance == plain_pixel_advance + (options.italic ? 167 : 0));
    SFH_REQUIRE(objects.release(emphasis_run));

    set_points(17.f);
    fake.draw_label = [&](RenderTransform bounds) {
        const auto run = make_run(font, 2);
        SFH_REQUIRE(run_proxy == nearby.front());
        render_run(run, bounds);
        SFH_REQUIRE(objects.release(run));
    };
    draw(1.004f);
    draw(1.006f);
    SFH_REQUIRE(fake.relayouts == 3);

    set_points(7.f);
    sfh::ObjcId original_bucket{};
    fake.draw_label = [&](RenderTransform) {
        const auto run = make_run(font, 2);
        original_bucket = run_proxy;
        check_pixel_em(7.f);
        SFH_REQUIRE(objects.release(run));
    };
    draw(1.f);
    fake.draw_label = [&](RenderTransform bounds) {
        const auto run = make_run(font, 2);
        if (std::abs(bounds.d) * height * .5f < 1.012f) {
            SFH_REQUIRE(run_proxy == original_bucket);
            check_pixel_em(7.f);
        } else {
            SFH_REQUIRE(run_proxy != original_bucket);
            check_pixel_em(7.f * 1.014f);
        }
        SFH_REQUIRE(objects.release(run));
    };
    draw(1.01f);
    draw(1.014f);

    set_points(20.f);
    sfh::ObjcId retained{};
    sfh::ObjcId first_pixel{};
    fake.draw_label = [&](RenderTransform) {
        retained = make_run(font, 2);
        first_pixel = run_proxy;
        check_pixel_em(20.f);
    };
    draw(1.f);
    fake.draw_label = [&](RenderTransform bounds) {
        const auto run = make_run(font, 2);
        if (size_argument > 128.f) check_distance_field();
        else check_pixel_em(size_argument);
        render_run(run, bounds);
        SFH_REQUIRE(objects.release(run));
    };
    for (const auto points : {21.f, 24.f, 29.f, 32.f, 36.f, 40.f, 48.f, 56.f, 64.f, 72.f, 96.f}) {
        set_points(points);
        draw(1.f);
    }
    SFH_REQUIRE(*page_references(first_pixel) == 2);
    for (const auto points : {128.f, 129.f}) {
        set_points(points);
        draw(1.f);
    }
    SFH_REQUIRE(fake.relayouts == 3);
    SFH_REQUIRE(proxies.find(first_pixel) && *page_references(first_pixel) == 1);
    SFH_REQUIRE(objects.release(retained));
    SFH_REQUIRE(!proxies.find(first_pixel));

    const auto large = make_run(font, 2);
    check_distance_field();
    set_points(20.f);
    const auto check_sampled_em = [&](float sample, float expected) {
        render_run(large, bounds_at(sample));
        now += 120;
        render_run(large, bounds_at(sample));
        const auto run = make_run(font, 2);
        check_pixel_em(expected);
        SFH_REQUIRE(objects.release(run));
    };
    check_sampled_em(.49f, 20.f);
    check_sampled_em(.5f, 10.f);
    check_sampled_em(5.99f, 119.8f);
    check_sampled_em(6.1f, 119.8f);
    SFH_REQUIRE(objects.release(large));

    const auto reset_scale = make_run(font, 2);
    render_run(reset_scale, bounds_at(1.f));
    now += 120;
    render_run(reset_scale, bounds_at(1.f));
    SFH_REQUIRE(objects.release(reset_scale));
    for (const bool in_label : {true, false}) {
        const auto run = make_run(font, 2);
        check_pixel_em(20.f);
        h5_get_run(run)->origin = {13.2f, 24.7f};
        H5Label moving{pointer_at<sfh::ObjcClass>(h5_label_class)};
        H5Label stationary{moving.isa};
        fake.draw_label = [&, run](RenderTransform bounds) { render_run(run, bounds); };
        const auto frame = [&](RenderTransform bounds) {
            if (in_label) label_render(h5_id(&moving), label_selector, bounds, .75f);
            else render_run(run, bounds);
        };
        const int before = fake.relayouts;
        const auto initial = bounds_at(1.f);
        frame(initial);
        require_aligned(run, initial);
        const auto other = in_label ? run : make_run(font, 2);
        h5_get_run(other)->origin = h5_get_run(run)->origin;
        auto translated = initial;
        for (int i = 0; i < 5; ++i) {
            translated.tx += .15f * 2.f / width;
            frame(translated);
            SFH_REQUIRE(fake.rendered.tx == translated.tx && fake.rendered.ty != translated.ty);
            if (in_label) label_render(h5_id(&stationary), label_selector, initial, .75f);
            else render_run(other, initial);
            require_aligned(other, initial);
        }
        if (!in_label) SFH_REQUIRE(objects.release(other));
        now += 49;
        frame(translated);
        SFH_REQUIRE(fake.rendered.tx == translated.tx);
        ++now;
        frame(translated);
        SFH_REQUIRE(fake.rendered.tx == translated.tx);
        now += 35;
        frame(translated);
        const float halfway = fake.rendered.tx;
        now += 35;
        frame(translated);
        require_aligned(run, translated);
        SFH_REQUIRE(std::abs(2 * halfway - fake.rendered.tx - translated.tx) < .000001f);
        translated.ty += .15f * 2.f / height;
        frame(translated);
        SFH_REQUIRE(fake.rendered.tx != translated.tx && fake.rendered.ty == translated.ty);
        auto zoom = translated;
        for (const float scale : {1.02f, 1.05f, 1.08f}) {
            zoom.a = initial.a * scale;
            zoom.d = initial.d * scale;
            frame(zoom);
            check_unshifted(zoom);
            SFH_REQUIRE(fake.relayouts == before);
            const auto probe = make_run(font, 2);
            check_pixel_em(20.f);
            SFH_REQUIRE(objects.release(probe));
        }
        for (int i = 1; i <= 30; ++i) {
            now += 6;
            zoom.d = initial.d * (1.08f + (30 - i) * .0004f);
            frame(zoom);
            SFH_REQUIRE(fake.relayouts == before);
        }
        now += 119;
        frame(zoom);
        SFH_REQUIRE(fake.relayouts == before);
        ++now;
        frame(zoom);
        frame(zoom);
        SFH_REQUIRE(fake.relayouts == before + (in_label ? 1 : 0));
        const auto settled = make_run(font, 2);
        check_pixel_em(21.6f);
        if (in_label) {
            fake.draw_label = [&](RenderTransform bounds) { render_run(settled, bounds); };
            frame(zoom);
            require_aligned(settled, zoom);
            fake.draw_label = [&](RenderTransform bounds) { render_run(run, bounds); };
            frame(zoom);
            frame(zoom);
            SFH_REQUIRE(fake.relayouts == before + 2);
            std::bit_cast<void (*)(sfh::ObjcId, sfh::Selector)>(hook_methods[label_dealloc])(
                h5_id(&moving), object_selector("dealloc"));
            SFH_REQUIRE(fake.label_deallocations == 1);
            frame(zoom);
            SFH_REQUIRE(fake.relayouts == before + 2);
            now += 120;
            frame(zoom);
            SFH_REQUIRE(fake.relayouts == before + 3);
        }
        SFH_REQUIRE(objects.release(settled));
        SFH_REQUIRE(objects.release(run));
        const auto restore = make_run(font, 2);
        render_run(restore, initial);
        now += 120;
        render_run(restore, initial);
        SFH_REQUIRE(objects.release(restore));
    }
    if (strict) {
        set_points(22.5f);
        check_r2_line_callbacks(fake, objects, font, [&](sfh::ObjcId child, float start_x) {
            const auto bounds = bounds_at(1.f);
            auto* part = h5_get_run(child);
            SFH_REQUIRE(part);
            part->origin = {13.2f, 24.7f};
            render_run(child, bounds);
            if (part->start == part->end) check_unshifted(bounds);
            else require_aligned(child, bounds, start_x);
        });
    }

    cleanup();
}

SFH_TEST(font_hook_nine_profiles_startup_child) {
    wchar_t mode[8]{};
    if (!GetEnvironmentVariableW(L"SFH_FONT_STARTUP", mode, 8)) return;
    const bool lazy = std::wcscmp(mode, L"lazy") == 0;
    reset_hook_fake();
    dynamic_texture_class = true;
    const auto root = make_hook_config_root();
    const auto game = sfh::test::game_directory();
    const auto config_dir = sfh::test::fixtures().parent_path().parent_path() / L"config";
    std::filesystem::copy_file(config_dir / L"SorceryFontHook.release.ini", root / L"mods/SorceryFontHook.ini",
                               std::filesystem::copy_options::overwrite_existing);
    const auto config = sfh::load_config(root);
    SFH_REQUIRE(config.config && config.config->mappings().size() == sfh::vector_font_profiles.size());
    sfh::DynamicFontAtlasOptions options;
    options.primary.file = config_dir / L"font-shared/京華老宋体GB.ttf";
    options.calibration = sfh::DynamicFontCalibration{86.f, -7.466f};
    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    sfh::HookGate gate;
    const auto start = std::chrono::steady_clock::now();
    const auto proxy_class = sfh::register_proxy_class(bridge, proxies);
    sfh::FontHookState hooks(api, *config.config, proxies, proxy_class, nullptr);
    if (lazy) {
        for (auto name : sfh::vector_font_profiles)
            SFH_REQUIRE(hooks.bind_lazy_dynamic_atlas(name, options, game));
    } else {
        const auto originals = sfh::load_original_western_fonts(game);
        SFH_REQUIRE(originals);
        for (auto name : sfh::vector_font_profiles) {
            const auto& original = (*originals)[sfh::vector_font_profile_index(name)];
            auto atlas = sfh::DynamicFontAtlas::create(options, {*original.master, original.coverage});
            SFH_REQUIRE(hooks.bind_dynamic_atlas(name, original.master, std::move(atlas)));
        }
    }
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    gate.enable();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    PROCESS_MEMORY_COUNTERS_EX memory{};
    SFH_REQUIRE(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)));
    std::printf("nine profiles %ls: %.3f ms, private %zu B\n", mode,
                std::chrono::duration<double, std::milli>(elapsed).count(), memory.PrivateUsage);
    for (auto name : sfh::vector_font_profiles) SFH_REQUIRE(hooks.mapping_enabled(name));
    gate.disable();
    SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
    hooks.retire_after_rollback();
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
}

SFH_TEST(font_hook_nine_profiles_startup) {
    for (const auto mode : {L"eager", L"lazy"})
        SFH_REQUIRE(run_hook_child_process(L"SFH_FONT_STARTUP", L"font_hook_nine_profiles_startup_child", mode, 0) == 0);
}

SFH_TEST(font_hook_dynamic_runtime_child) {
    std::array<wchar_t, 16> mode{};
    if (!GetEnvironmentVariableW(L"SFH_DYNAMIC_HOOK_CHILD", mode.data(), static_cast<DWORD>(mode.size()))) return;
    const bool unavailable = std::wcscmp(mode.data(), L"missing") == 0;
    const bool retry_init = std::wcscmp(mode.data(), L"retry_init") == 0;
    const bool retry_construction = std::wcscmp(mode.data(), L"retry_run") == 0;
    const bool missing_western = std::wcscmp(mode.data(), L"lazy_missing") == 0;
    const bool native_gl = std::wcscmp(mode.data(), L"wgl") == 0;
    const bool real_gl = native_gl || std::wcscmp(mode.data(), L"gl") == 0;
    reset_hook_fake();
    dynamic_texture_class = true;
    const auto root = make_hook_config_root();
    const auto config = sfh::load_config(root);
    SFH_REQUIRE(config.config.has_value());
    const auto western = make_master({u'?', u' ', u'A'});
    std::vector<uint8_t> coverage(size_t(1024) * 1024, 100);
    sfh::DynamicFontAtlasOptions options;
    options.primary.file = sfh::test::fixtures().parent_path().parent_path() / L"config"
        / L"font-shared" / L"ChillDuanHeiSongPro_Regular.otf";
    SFH_REQUIRE(std::filesystem::exists(options.primary.file));
    options.calibration = sfh::DynamicFontCalibration{24.0f, 0.0f};
    options.bold = true;
    auto atlas = missing_western ? nullptr : sfh::DynamicFontAtlas::create(options, {*western, coverage});
    SFH_REQUIRE(missing_western || atlas);
    const auto* original_a = western->glyph_for(u'A');
    auto* atlas_view = atlas.get();

    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    const auto proxy_class = sfh::register_proxy_class(bridge, proxies);
    SFH_REQUIRE(proxy_class);
    sfh::HookGate gate;
    sfh::FontHookState hooks(api, *config.config, proxies, proxy_class, nullptr);
    if (missing_western) SFH_REQUIRE(hooks.bind_lazy_dynamic_atlas("Baskerville", options, root / L"absent"));
    else SFH_REQUIRE(hooks.bind_dynamic_atlas("Baskerville", western, std::move(atlas)));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    gate.enable();

    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto font_data = pointer_at<sfh::ObjcId>(401);
    const auto run = pointer_at<sfh::ObjcId>(304);
    const auto run_selector = object_selector("runForChars:size:kerning:");
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
        pointer_at<sfh::ObjcId>(301), pointer_at<sfh::ObjcId>(302)) == font_data);
    const uint16_t western_only[]{u'A'};
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, western_only, 1, 0) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(proxy_alloc_calls == 0);
    if (missing_western) {
        SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));
        const uint16_t mixed[]{u'A', 0x4E39};
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, mixed, 2, 0) == pointer_at<sfh::ObjcId>(500));
        SFH_REQUIRE(!hooks.mapping_enabled("Baskerville") && proxy_alloc_calls == 0);
        gate.disable();
        SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
        hooks.retire_after_rollback();
        SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
        return;
    }

    emit_glyph_calls = true;
    if (unavailable) {
        const uint16_t mixed[]{u'A', 0x4E39, 0x0378};
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, mixed, 3, 0) == pointer_at<sfh::ObjcId>(500));
        SFH_REQUIRE(proxy_alloc_calls == 0 && observed_glyphs.empty());
        SFH_REQUIRE(original_run_calls == 2 && hooks.mapping_enabled("Baskerville"));
        constexpr uint16_t missing_glyph[]{u'A', 0x0379};
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, missing_glyph, 2, 0) ==
                    pointer_at<sfh::ObjcId>(500));
        constexpr uint16_t supported[]{u'A', 0x4E39};
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, supported, 2, 0) == run);
        SFH_REQUIRE(observed_visible_codepoints() == std::vector<uint32_t>({u'A', 0x4E39}));
        SFH_REQUIRE(sfh::ObjcObjects(api).release(run));
    } else {
        const uint16_t mixed[]{u'A', 0x4E39, u'\r', u'\n', u'A'};
        SFH_REQUIRE(!sfh::DynamicFontAtlas::has_current_context());
        if (retry_init || retry_construction) {
            fail_page_proxy_init = retry_init;
            emit_glyph_calls = !retry_construction;
            SFH_REQUIRE(sfh::font_run_hook(font, run_selector, mixed, 5, 0) ==
                        pointer_at<sfh::ObjcId>(500));
            SFH_REQUIRE(hooks.mapping_enabled("Baskerville") && run_retain_count == 0);
            fail_page_proxy_init = false;
            emit_glyph_calls = true;
        }
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, mixed, 5, 0) == run);
        const float expected_uv = sfh::DynamicFontAtlas::raster_em / 24.0f * western->header().uv_scale;
        SFH_REQUIRE(observed_atlas_size == 2048 && observed_uv_scale == expected_uv);
        SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({u'A', 0x200B, 0x4E39, u'\r', u'\n', u'A'}));
        SFH_REQUIRE(observed_tokens == std::vector<uint8_t>({0, 1, 0, 0, 3, 0}));
        for (auto index : {1, 3, 4}) {
            SFH_REQUIRE(observed_glyphs[index].texture_x == sfh::DynamicFontAtlas::blank_texture_x);
            SFH_REQUIRE(observed_glyphs[index].texture_y == 0);
        }
        SFH_REQUIRE(observed_glyphs.front().x_advance == original_a->x_advance);
        SFH_REQUIRE(observed_glyphs.front().texture_x < 2048 && observed_glyphs[2].texture_x / 2048 == 4);
        SFH_REQUIRE(observed_glyphs[2].texture_y < 2048);
        SFH_REQUIRE(proxy_init_calls == 0 && dynamic_texture_creations == 0);
        SFH_REQUIRE(sfh::proxy_texture(run_proxy, object_selector("texture")) == nullptr);
        if (native_gl) check_dynamic_wgl_draw(hooks, gate, api, *atlas_view);
        else if (real_gl) check_dynamic_draw(hooks, gate, api, *atlas_view);
    }
    if (!real_gl) {
        const sfh::ObjcObjects objects(api);
        if (!unavailable) SFH_REQUIRE(objects.release(run));
        gate.disable();
        SFH_REQUIRE(gate.wait_idle(1000));
        SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    }
    SFH_REQUIRE(transaction.rollback());
    hooks.retire_after_rollback();
}

SFH_TEST(font_hook_dynamic_routes_without_context_and_falls_back_as_run) {
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"cpu") == 0);
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"missing") == 0);
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"retry_init") == 0);
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"retry_run") == 0);
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"lazy_missing") == 0);
}

SFH_TEST(font_hook_dynamic_wgl_reads_back_rgba_page) {
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"wgl") == 0);
}

SFH_TEST(font_hook_dynamic_draw_uploads_game_texture_and_keeps_it_with_run) {
    const auto game = sfh::test::game_directory();
    if (!std::filesystem::exists(game / L"libEGL.dll") ||
        !std::filesystem::exists(game / L"libGLESv2.dll")) return;
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"gl") == 0);
}

SFH_TEST(font_hook_success_external_route_runs_in_isolated_runtime) {
    if (is_success_child()) return;
    SFH_REQUIRE(run_success_child_process() == 0);
}

SFH_TEST(font_hook_player_scale_reaches_native_run) {
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PLAYER_SCALE_CHILD", L"1") != 0);
    const auto exit_code = run_success_child_process();
    SetEnvironmentVariableW(L"SFH_PLAYER_SCALE_CHILD", nullptr);
    SFH_REQUIRE(exit_code == 0);
}

SFH_TEST(font_hook_distance_shader_reaches_native_program) {
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_DISTANCE_CHILD", L"1") != 0);
    const auto exit_code = run_success_child_process();
    SetEnvironmentVariableW(L"SFH_DISTANCE_CHILD", nullptr);
    SFH_REQUIRE(exit_code == 0);
}
