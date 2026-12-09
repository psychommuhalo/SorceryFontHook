#include "sfh/dynamic_font_atlas.h"
#include "sfh/font_hooks.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/objc_objects.h"
#include "native_test_paths.h"
#include "test_framework.h"

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <bit>
#include <memory>
#include <string>
#include <thread>
#include <vector>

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
std::array<sfh::Imp, 32> hook_methods{};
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
std::array<sfh::Imp, 21> font_data_methods{};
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
    if (std::strcmp(name, "MapMarkerView") == 0) return pointer_at<sfh::ObjcClass>(115);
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
    return pointer_at<sfh::ObjcMethod>(reinterpret_cast<uintptr_t>(selector));
}

std::filesystem::path make_hook_config_root(std::string_view diagnostic = {},
                                            bool multiple_fonts = false,
                                            std::string_view font_scale = "1.0",
                                            std::string_view body_italic_style = "bold") {
    const auto root = std::filesystem::temp_directory_path() / L"sfh_task7_hook_config";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / L"mods", error);
    std::filesystem::create_directories(root / L"fonts", error);
    std::ofstream output(root / L"mods" / L"SorceryFontHook.ini", std::ios::binary);
    output << "[general]\nfont_scale=" << font_scale << "\nbody_italic_style=" << body_italic_style
           << "\nfont_root=fonts\nmax_resource_bytes=1048576\n"
              "[fonts]\nBaskerville=zh_Baskerville\nHelvetica=zh_Helvetica\n";
    if (multiple_fonts) {
        output << "Baskerville-BoldItalic=zh_BaskervilleBoldItalic\n"
                  "Helvetica-Bold=zh_HelveticaBold\n";
    }
    if (!diagnostic.empty()) {
        output << "[diagnostics]\n" << diagnostic;
    }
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
    case 10: return "v8@0:4";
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
        if (allocate_second_run) return pointer_at<sfh::ObjcId>(307);
        run_retain_count = 1;
        return pointer_at<sfh::ObjcId>(304);
    }
    if (receiver == reinterpret_cast<sfh::ObjcId>(pointer_at<sfh::ObjcClass>(117))) {
        dynamic_texture_retain_count = 1;
        return pointer_at<sfh::ObjcId>(306);
    }
    ++proxy_alloc_calls;
    proxy_retain_count = 1;
    return pointer_at<sfh::ObjcId>(303);
}

sfh::ObjcId return_font_data(sfh::ObjcId self, sfh::Selector, sfh::ObjcId name,
                             sfh::ObjcId) {
    if (self == pointer_at<sfh::ObjcId>(303)) ++proxy_init_calls;
    object_argument = name;
    return font_data_result ? font_data_result : self;
}

sfh::ObjcId return_init(sfh::ObjcId self, sfh::Selector) { return self; }

sfh::ObjcId return_font_run(sfh::ObjcId self, sfh::Selector, sfh::ObjcId data,
                            float size, float kerning, const char* tokens, uint32_t length) {
    object_argument = data;
    if (self == pointer_at<sfh::ObjcId>(307)) second_run_proxy = data;
    else run_proxy = data;
    ++proxy_retain_count;
    size_argument = size;
    kerning_argument = kerning;
    length_argument = length;
    if (emit_glyph_calls) {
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
        SFH_REQUIRE(sfh::proxy_texture(data, object_selector("texture")) ==
                    pointer_at<sfh::ObjcId>(305));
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
    if (self == pointer_at<sfh::ObjcId>(304)) {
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

struct DiagnosticThreadCall {
    HANDLE start{};
    sfh::ObjcId result{};
};

DWORD WINAPI call_diagnostic_run(void* context) {
    auto& call = *static_cast<DiagnosticThreadCall*>(context);
    WaitForSingleObject(call.start, INFINITE);
    const uint16_t text[] = {uint16_t(u'A'), 0};
    call.result = sfh::font_run_hook(pointer_at<sfh::ObjcId>(402),
        object_selector("runForChars:size:kerning:"), text, 1, 1.5f);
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
            font_data_methods[10]) {
            return font_data_methods[10];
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

sfh::Imp object_lookup_super(sfh::ObjcSuper*, sfh::Selector selector) {
    if (selector == object_selector("dealloc")) {
        ++super_lookup_calls;
        return font_data_methods[10] ? font_data_methods[10] : hook_methods[10];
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
    if (fail_font_data_add || font_data_methods[index]) return 0;
    if (invoke_dealloc_during_add) {
        using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
        std::bit_cast<DeallocFn>(implementation)(pointer_at<sfh::ObjcId>(401), selector);
    }
    font_data_methods[index] = implementation;
    return 1;
}

void register_proxy_pair(sfh::ObjcClass) { proxy_class_registered = true; }
void dispose_proxy_pair(sfh::ObjcClass) {}

sfh::RuntimeApi object_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &object_class;
    api.sel_registerName = &object_selector;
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

std::shared_ptr<const sfh::MasterFont> make_master(const std::vector<uint32_t>& codepoints,
                                                 bool distance = false) {
    sfh::DiskHeader header{};
    std::memcpy(header.magic, distance ? "sfhsdf01" : "fontex02", 8);
    header.glyph_count = static_cast<uint16_t>(codepoints.size());
    header.units_per_em = 1000;
    header.atlas_size = distance ? 4096 : 1024;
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
        std::memcpy(bytes.data() + sizeof(header) + index * sizeof(glyph), &glyph,
                    sizeof(glyph));
    }

    auto parsed = sfh::parse_font(bytes, {header.atlas_size, header.atlas_size});
    SFH_REQUIRE(parsed.ok());
    return std::shared_ptr<const sfh::MasterFont>{std::move(parsed.font)};
}

void reset_hook_fake() {
    hook_methods.fill(nullptr);
    proxy_methods.fill(nullptr);
    font_data_methods.fill(nullptr);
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

const wchar_t* diagnostic_child_mode() {
    static std::array<wchar_t, 32> value{};
    return GetEnvironmentVariableW(L"SFH_TASK11B_DIAGNOSTIC_CHILD", value.data(),
                                   static_cast<DWORD>(value.size())) != 0
        ? value.data() : nullptr;
}

DWORD run_diagnostic_child_process(const wchar_t* mode) {
    std::array<wchar_t, MAX_PATH> executable{};
    const auto length = GetModuleFileNameW(nullptr, executable.data(),
                                           static_cast<DWORD>(executable.size()));
    SFH_REQUIRE(length != 0 && length < executable.size());
    std::wstring command = L"\"" + std::wstring(executable.data(), length) +
        L"\" --filter font_hook_diagnostic_child";
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_TASK11B_DIAGNOSTIC_CHILD", mode) != 0);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"SFH_TASK11B_DIAGNOSTIC_CHILD", nullptr);
    SFH_REQUIRE(created != 0);
    SFH_REQUIRE(WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0);
    DWORD exit_code = 1;
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code) != 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return exit_code;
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
                             const wchar_t* environment_value = L"1") {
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
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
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

struct RouteCall {
    sfh::RouteDecision decision;
    int original_calls{};
};

RouteCall call_for(const std::string& name, std::u16string text) {
    static const auto master = make_master({uint32_t(u'A'), uint32_t(u'B'), 0x4E39u});
    const auto configured = name == "Baskerville";
    auto decision = sfh::decide_route(configured ? master.get() : nullptr, true, text);
    const auto original_calls = decision.route == sfh::Route::original ? 1 : 0;
    return {std::move(decision), original_calls};
}

void require_delegates_once(const RouteCall& result) {
    SFH_REQUIRE(result.decision.route == sfh::Route::original);
    SFH_REQUIRE(result.original_calls == 1);
}

}

SFH_TEST(font_hook_unconfigured_ascii_invalid_and_surrogate_runs_delegate_once) {
    require_delegates_once(call_for("Helvetica", u"hello"));
    require_delegates_once(call_for("Baskerville", u"hello"));
    require_delegates_once(call_for("Baskerville", std::u16string(1, char16_t(0xD800))));

    const auto invalid = sfh::decide_route(nullptr, true, u"\u4E39");
    SFH_REQUIRE(invalid.route == sfh::Route::original);
}

SFH_TEST(font_hook_configured_mixed_run_routes_as_one_positional_plan) {
    auto result = call_for("Baskerville", u"A\u4E39B");
    SFH_REQUIRE(result.decision.route == sfh::Route::external);
    const auto& plan = result.decision.plan;
    const std::u16string expected = u"A\u200B丹\u200BB";
    SFH_REQUIRE(plan.positions.size() == expected.size());
    for (size_t index = 0; index < expected.size(); ++index) {
        SFH_REQUIRE(plan.positions[index].codepoint == expected[index]);
        if (expected[index] == u'\u200B') SFH_REQUIRE(plan.positions[index].glyph.x_advance == 0);
    }
    SFH_REQUIRE(plan.tokens == std::vector<uint8_t>({0, 1, 0, 1, 0}));
    SFH_REQUIRE(result.original_calls == 0);
}

SFH_TEST(font_hook_western_typography_keeps_original_font) {
    // Include these glyphs in the replacement: otherwise missing-glyph fallback
    // would hide the unwanted font substitution.
    const auto master = make_master({uint32_t(u'A'), 0x00E9u, 0x0153u, 0x1E9Eu,
        0x00A0u, 0x2014u, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2026u,
        0x20ACu, 0xFB01u, 0x4E39u, 0x3002u, 0xFF01u});
    for (const auto* sample : {u"A\u00E9", u"\u0153\u1E9E", u"A\u00A0A",
             u"\u201CA\u201D\u2014\u2026", u"\u2018A\u2019", u"\u20ACA", u"\uFB01"}) {
        const std::u16string text{sample};
        const auto decision = sfh::decide_route(master.get(), true, text);
        SFH_REQUIRE(decision.route == sfh::Route::original);
        SFH_REQUIRE(decision.error == sfh::PlanError::none);
    }
    for (const auto* sample : {u"\u201CA\u4E39\u201D", u"\u3002", u"\uFF01"}) {
        const std::u16string text{sample};
        SFH_REQUIRE(sfh::decide_route(master.get(), true, text).route == sfh::Route::external);
    }
}

SFH_TEST(font_hook_configured_multiline_chinese_run_stays_external) {
    const auto master = make_master({uint32_t(u' '), 0x4F60u, 0x597Du});
    const std::u16string text{u"\u4F60\n\u597D"};

    const auto decision = sfh::decide_route(master.get(), true, text);

    SFH_REQUIRE(decision.route == sfh::Route::external);
    SFH_REQUIRE(decision.error == sfh::PlanError::none);
    SFH_REQUIRE(decision.plan.positions.size() == text.size());
    SFH_REQUIRE(decision.plan.tokens[1] == uint8_t(sfh::BreakToken::both));
    SFH_REQUIRE(decision.plan.positions[1].glyph.x_advance ==
                master->glyph_for(uint32_t(u' '))->x_advance);
}

SFH_TEST(locale_route_switch_delegates_english_without_touching_master) {
    const auto master = make_master({uint32_t(u' '), uint32_t(u'A'), 0x4E39u});
    sfh::LocaleState locale({static_cast<std::uint8_t>('Q'), sfh::LocaleMode::zh});
    SFH_REQUIRE(locale.mode() == sfh::LocaleMode::zh);
    SFH_REQUIRE(master->index_for(0x4E39u).has_value());
    const std::u16string text{u"A\u4E39"};
    const auto baseline = sfh::decide_route(master.get(), true, text);
    SFH_REQUIRE(baseline.route == sfh::Route::external);
    const auto chinese = sfh::decide_route(master.get(), true, text, &locale);
    SFH_REQUIRE(chinese.route == sfh::Route::external);
    locale.set_mode(sfh::LocaleMode::en);
    const auto english = sfh::decide_route(master.get(), true, text, &locale);
    SFH_REQUIRE(english.route == sfh::Route::original);
    SFH_REQUIRE(master->index_for(0x4E39u).has_value());
}

SFH_TEST(font_hook_mixed_run_requires_every_code_unit_in_external_master) {
    const auto master = make_master({0x4E39u});
    auto result = sfh::decide_route(master.get(), true, u"A\u4E39");
    SFH_REQUIRE(result.route == sfh::Route::original);
    SFH_REQUIRE(result.error == sfh::PlanError::missing_glyph);
}

SFH_TEST(font_hook_carrier_copies_header_and_appends_one_missing_glyph) {
    const auto master = make_master({uint32_t(u'?'), 0x4E39u});
    sfh::Glyph missing = *master->glyph_for(uint32_t(u'?'));
    missing.codepoint = 0xFFFDu;

    const auto carrier = sfh::make_carrier_font(*master, missing);

    SFH_REQUIRE(carrier.size() == sizeof(sfh::DiskHeader) + sizeof(sfh::DiskGlyph));
    sfh::DiskHeader header{};
    sfh::DiskGlyph glyph{};
    std::memcpy(&header, carrier.data(), sizeof(header));
    std::memcpy(&glyph, carrier.data() + sizeof(header), sizeof(glyph));
    SFH_REQUIRE(header.glyph_count == 1);
    SFH_REQUIRE(header.ligature_count == 0);
    SFH_REQUIRE(header.kerning_count == 0);
    SFH_REQUIRE(glyph.codepoint == 0xFFFDu);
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
    const auto root = make_hook_config_root({}, false, "1.0\nmap_label_scale=1.5");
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
    const auto config = sfh::load_config(make_hook_config_root({}, false, "1.0", style));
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
    SFH_REQUIRE((hook_methods[24] == original_italic) == (style == "italic"));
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
    SFH_REQUIRE(font_data_methods[10] == as_imp(&sfh::font_data_dealloc_hook));
    SFH_REQUIRE(method_set_order == std::vector<uintptr_t>({4, 9}));
    SFH_REQUIRE(class_lookup_names == std::vector<std::string>({
        "AP_Font_Data", "UIFont", "AP_Font_Run", "NSString", "NSString", "NSData",
        "AP_Font_Run", "INKMarkupFontSet"}));

    gate.disable();
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
}

SFH_TEST(font_hook_proxy_lookup_mismatch_disables_mapping_and_delegates_once) {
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

    SFH_REQUIRE(hooks.bind_resource("zh_Baskerville", master));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    const auto captured_run_imp = hook_methods[9];
    SFH_REQUIRE(captured_run_imp == as_imp(&sfh::font_run_hook));
    SFH_REQUIRE(font_data_add_calls == 1);
    SFH_REQUIRE(added_font_data_class == pointer_at<sfh::ObjcClass>(111));
    SFH_REQUIRE(added_font_data_selector == object_selector("dealloc"));
    SFH_REQUIRE(added_font_data_encoding == "v8@0:4");
    SFH_REQUIRE(font_data_methods[10] == as_imp(&sfh::font_data_dealloc_hook));
    SFH_REQUIRE(method_set_order == std::vector<uintptr_t>({4, 9}));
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
    SFH_REQUIRE(!hooks.mapping_enabled("Baskerville"));
    SFH_REQUIRE(original_run_calls == 5);
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(run_retain_count == 0);
    SFH_REQUIRE(object_release_calls == 1);
    SFH_REQUIRE(texture_retain_count == 1);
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
    SFH_REQUIRE(texture_retain_count == 1);
    SFH_REQUIRE(proxies.find(pointer_at<sfh::ObjcId>(303)));
    proxies.erase(pointer_at<sfh::ObjcId>(303));
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(!proxies.find(pointer_at<sfh::ObjcId>(303)));
    block_original_run = false;
    SFH_REQUIRE(CloseHandle(blocked_thread) != FALSE);
    SFH_REQUIRE(CloseHandle(blocked_run_release) != FALSE);
    SFH_REQUIRE(CloseHandle(blocked_run_entered) != FALSE);
    SFH_REQUIRE(method_set_order.size() >= 4u);
    const auto rollback_begin = method_set_order.end() - 2;
    SFH_REQUIRE(std::vector<uintptr_t>(rollback_begin, method_set_order.end())
        == std::vector<uintptr_t>({9, 4}));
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
        SFH_REQUIRE(font_data_methods[10] == nullptr);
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
        SFH_REQUIRE(font_data_methods[10] == as_imp(&sfh::font_data_dealloc_hook));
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
        SFH_REQUIRE(font_data_methods[10] == as_imp(&sfh::font_data_dealloc_hook));
        const auto expected_stage_order = is_init_failure_child()
            ? std::vector<uintptr_t>({4, 4})
            : std::vector<uintptr_t>({4, 9, 9});
        SFH_REQUIRE(method_set_order == expected_stage_order);
        transaction.rollback();
        SFH_REQUIRE(gate.wait_idle(1000));
        hooks.retire_after_rollback();
        const auto expected_rollback_order = is_init_failure_child()
            ? std::vector<uintptr_t>({4, 4})
            : std::vector<uintptr_t>({4, 9, 9, 4});
        SFH_REQUIRE(method_set_order == expected_rollback_order);
        SFH_REQUIRE(hook_methods[4] == as_imp(&return_font_data));
        SFH_REQUIRE(hook_methods[9] == as_imp(&original_run));
        SFH_REQUIRE(hook_methods[10] == as_imp(&original_dealloc));
        const auto dealloc_calls_before = original_dealloc_calls;
        std::bit_cast<void (*)(sfh::ObjcId, sfh::Selector)>(font_data_methods[10])(
            pointer_at<sfh::ObjcId>(401), object_selector("dealloc"));
        SFH_REQUIRE(original_dealloc_calls == dealloc_calls_before + 1);
        return;
    }
    if (!is_success_child()) return;
    reset_hook_fake();
    const bool enlarged = GetEnvironmentVariableW(L"SFH_PLAYER_SCALE_CHILD", nullptr, 0) != 0;
    const bool distance = GetEnvironmentVariableW(L"SFH_DISTANCE_CHILD", nullptr, 0) != 0;
    const auto root = make_hook_config_root({}, false, enlarged ? "1.25" : "1.0");
    const auto config = sfh::load_config(root);
    SFH_REQUIRE(config.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(config.config.has_value());
    const auto master = make_master(
        {uint32_t(u'?'), uint32_t(u'A'), 0x4E39u, uint32_t(u'B')}, distance);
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
    SFH_REQUIRE(!hooks.diagnostic_observation().has_value());
    SFH_REQUIRE(hooks.bind_resource("zh_Baskerville", master));
    SFH_REQUIRE(hooks.bind_resource("zh_Helvetica", master));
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
    const uint16_t preexisting_text[] = {0x4E39u, 0};
    if (distance) {
        using ProgramFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, const char*, const char*, int);
        const auto create_program = std::bit_cast<ProgramFn>(hook_methods[21]);
        create_program(font, object_selector("initWithVertex:fragment:mask:"),
            "uniform mat3 transform; _texCoord = texCoord;",
            "float alpha = TEXTURE_2D_BIAS(tex, _texCoord, -0.25).r; color.a * alpha", 0);
        SFH_REQUIRE(program_fragment.find("fwidth") != program_fragment.npos);
        create_program(font, object_selector("initWithVertex:fragment:mask:"), "other", "other", 1);
        SFH_REQUIRE(program_fragment == "other");
    }
    emit_glyph_calls = true;
    SFH_REQUIRE(!hooks.identities().find(font_data));
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   preexisting_text, 1, 1.5f) == run);
    SFH_REQUIRE(original_run_calls == 0);
    SFH_REQUIRE(hooks.identities().find(font_data) == "Baskerville");
    const sfh::ObjcObjects preexisting_objects(api);
    SFH_REQUIRE(preexisting_objects.release(run));
    gate.disable();
    SFH_REQUIRE(gate.wait_idle(1000));
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    gate.enable();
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
    SFH_REQUIRE(sfh::font_run_hook(font, run_selector, western,
                                   static_cast<uint32_t>(std::size(western)), 1.5f) == original_result);
    SFH_REQUIRE(route_logger.flush());
    {
        std::ifstream western_log(route_log_path, std::ios::binary);
        SFH_REQUIRE(western_log.peek() == std::char_traits<char>::eof());
    }

    const uint16_t unavailable[] = {0x4E00u, 0x4E01u};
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
    SFH_REQUIRE(original_run_calls == 6);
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
                         "reason=route_missing_glyph length=1 first=U+4E00");
    require_warning_once("font run original=Baskerville replacement=zh_Baskerville outcome=delegate "
                         "reason=route_missing_glyph length=1 first=U+4E01");
    require_warning_once("font run original=Helvetica replacement=zh_Helvetica outcome=delegate "
                         "reason=route_missing_glyph length=1 first=U+4E00");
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
    missing_super_texture_imp = true;
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 2);
    SFH_REQUIRE(!hooks.mapping_enabled("Helvetica"));
    SFH_REQUIRE(proxy_alloc_calls == 1);
    SFH_REQUIRE(proxy_init_calls == 1);
    SFH_REQUIRE(proxy_retain_count == 0);
    SFH_REQUIRE(texture_retain_count == 0);
    missing_super_texture_imp = false;
    proxy_alloc_calls = 0;
    proxy_init_calls = 0;
    super_texture_lookup_calls = 0;
    texture_getter_calls = 0;
    super_lookup_calls = 0;
    original_dealloc_calls = 0;
    utf8_value = "Baskerville";
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);

    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == run);
    SFH_REQUIRE(original_run_calls == 2);
    SFH_REQUIRE(observed_glyph_calls == 5);
    SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({u'A', 0x200Bu, u'丹', 0x200Bu, u'B'}));
    SFH_REQUIRE(length_argument == 5);
    SFH_REQUIRE(size_argument == (enlarged ? 29.375f : 23.5f));
    SFH_REQUIRE(run_retain_count == 1);
    SFH_REQUIRE(proxy_retain_count == 2);
    SFH_REQUIRE(proxy_alloc_calls == 1);
    SFH_REQUIRE(proxy_init_calls == 1);
    SFH_REQUIRE(texture_retain_count == 1);
    SFH_REQUIRE(autorelease_calls == 1);
    SFH_REQUIRE(super_texture_lookup_calls == 1);
    SFH_REQUIRE(texture_getter_calls == 1);
    SFH_REQUIRE(proxies.find(proxy) != nullptr);
    SFH_REQUIRE(proxies.find(proxy)->texture == pointer_at<sfh::ObjcId>(305));
    SFH_REQUIRE(hooks.identities().find(proxy).has_value());

    const sfh::ObjcObjects objects(api);
    SFH_REQUIRE(objects.release(run));
    SFH_REQUIRE(run_retain_count == 0);
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(texture_retain_count == 1);
    SFH_REQUIRE(proxies.find(proxy));
    SFH_REQUIRE(hooks.identities().find(proxy).has_value());
    SFH_REQUIRE(super_lookup_calls == 0);
    SFH_REQUIRE(original_dealloc_calls == 0);
    SFH_REQUIRE(!hooks.diagnostic_observation().has_value());

    observed_glyph_calls = 0;
    observed_codepoints.clear();
    reenter_run_hook = true;
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == run);
    SFH_REQUIRE(original_run_calls == 3);
    SFH_REQUIRE(observed_glyph_calls == 5);
    SFH_REQUIRE(super_texture_lookup_calls == 1);
    SFH_REQUIRE(texture_getter_calls == 1);
    SFH_REQUIRE(proxy_alloc_calls == 1);
    SFH_REQUIRE(proxy_init_calls == 1);
    SFH_REQUIRE(objects.release(run));
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(texture_retain_count == 1);
    SFH_REQUIRE(super_lookup_calls == 0);
    SFH_REQUIRE(original_dealloc_calls == 0);

    const uint16_t ascii[] = {uint16_t(u'A'), 0};
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   ascii, 1, 0.0f) == pointer_at<sfh::ObjcId>(500));
    SFH_REQUIRE(original_run_calls == 4);
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));

    super_texture_value = nullptr;
    SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                   mixed, 3, 1.5f) == run);
    SFH_REQUIRE(original_run_calls == 4);
    SFH_REQUIRE(hooks.mapping_enabled("Baskerville"));
    SFH_REQUIRE(super_texture_lookup_calls == 1);
    SFH_REQUIRE(texture_getter_calls == 1);
    SFH_REQUIRE(proxy_alloc_calls == 1);
    SFH_REQUIRE(proxy_init_calls == 1);
    SFH_REQUIRE(objects.release(run));
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(run_retain_count == 0);
    SFH_REQUIRE(texture_retain_count == 1);

    gate.disable();
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    bad_release_encoding = true;
    SFH_REQUIRE(!hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(!hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(proxy_retain_count == 1);
    SFH_REQUIRE(texture_retain_count == 1);
    SFH_REQUIRE(proxies.find(proxy));
    bad_release_encoding = false;
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    hooks.retire_after_rollback();
    SFH_REQUIRE(proxy_retain_count == 0);
    SFH_REQUIRE(texture_retain_count == 0);
    SFH_REQUIRE(!proxies.find(proxy));
    SFH_REQUIRE(hooks.identities().find(proxy).has_value());
    const auto dealloc_calls_after_rollback = original_dealloc_calls;
    std::bit_cast<void (*)(sfh::ObjcId, sfh::Selector)>(font_data_methods[10])(
        font_data, object_selector("dealloc"));
    SFH_REQUIRE(original_dealloc_calls == dealloc_calls_after_rollback + 1);
}

SFH_TEST(font_hook_diagnostic_child) {
    const auto* mode = diagnostic_child_mode();
    if (!mode) return;
    reset_hook_fake();
    const bool range = std::wcscmp(mode, L"range") == 0;
    const bool phrase = std::wcscmp(mode, L"phrase") == 0;
    const bool phrases = std::wcscmp(mode, L"phrases") == 0;
    const auto root = make_hook_config_root(phrases
        ? "replace_matching_runs=Baskerville:6211,80FD\n"
          "replace_matching_runs=Baskerville-BoldItalic:541E,4E0B\n"
          "replace_matching_runs=Helvetica-Bold:73BB,7483\n"
        : phrase
        ? "replace_matching_runs=Baskerville:6211,80FD,541E,4E0B,73BB,7483,800C,4E0D,4F24,8EAB,4F53\n"
        : range ? "replace_next_range=Baskerville:4E00:300:2\n"
                : "replace_next_run=Baskerville:4E39\n",
        phrases);
    const auto config = sfh::load_config(root);
    SFH_REQUIRE(config.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(config.config.has_value());
    std::vector<std::uint32_t> codepoints{uint32_t(u'?'), uint32_t(u'A')};
    if (phrase || phrases) {
        const std::array phrase_codepoints{
            0x6211u, 0x80FDu, 0x541Eu, 0x4E0Bu, 0x73BBu, 0x7483u,
            0x800Cu, 0x4E0Du, 0x4F24u, 0x8EABu, 0x4F53u,
        };
        codepoints.insert(codepoints.end(), phrase_codepoints.begin(), phrase_codepoints.end());
    } else if (range) {
        for (std::uint32_t offset = 0; offset < 300; ++offset) {
            codepoints.push_back(0x4E00u + offset);
        }
    } else {
        codepoints.push_back(0x4E39u);
    }
    const auto master = make_master(codepoints);
    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    const auto proxy_class = sfh::register_proxy_class(bridge, proxies);
    SFH_REQUIRE(proxy_class == pointer_at<sfh::ObjcClass>(103));
    sfh::HookGate gate;
    const auto log_path = root / L"diagnostic.log";
    sfh::Logger logger;
    logger.set_min_level(sfh::LogSeverity::info);
    if (range || phrase || phrases) SFH_REQUIRE(logger.open(log_path.c_str()));
    sfh::FontHookState hooks(api, *config.config, proxies, proxy_class,
                             range || phrase || phrases ? &logger : nullptr);
    SFH_REQUIRE(hooks.bind_resource("zh_Baskerville", master));
    SFH_REQUIRE(hooks.bind_resource("zh_Helvetica", master));
    if (phrases) {
        SFH_REQUIRE(hooks.bind_resource("zh_BaskervilleBoldItalic", master));
        SFH_REQUIRE(hooks.bind_resource("zh_HelveticaBold", master));
    }
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    const auto font_data = pointer_at<sfh::ObjcId>(401);
    const auto font = pointer_at<sfh::ObjcId>(402);
    const auto name = pointer_at<sfh::ObjcId>(301);
    const auto data = pointer_at<sfh::ObjcId>(302);
    const auto run = pointer_at<sfh::ObjcId>(304);
    SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                         name, data) == font_data);

    const uint16_t ascii[] = {uint16_t(u'A'), 0};
    if (phrases) {
        emit_glyph_calls = true;
        struct Case {
            const char* font;
            std::vector<std::uint32_t> expected;
        };
        const std::array cases{
            Case{"Baskerville", {0x6211u, 0x80FDu}},
            Case{"Baskerville-BoldItalic", {0x541Eu, 0x4E0Bu}},
            Case{"Helvetica-Bold", {0x73BBu, 0x7483u}},
        };
        const uint16_t run_text[]{uint16_t(u'A'), uint16_t(u'B'), uint16_t(u'C'), 0};
        const sfh::ObjcObjects objects(api);
        for (const auto& test : cases) {
            utf8_value = test.font;
            SFH_REQUIRE(sfh::font_data_init_hook(
                font_data, object_selector("initWithName:data:"), name, data) == font_data);
            observed_codepoints.clear();
            SFH_REQUIRE(sfh::font_run_hook(
                font, object_selector("runForChars:size:kerning:"), run_text, 3, 1.5f) == run);
            SFH_REQUIRE(observed_visible_codepoints() == test.expected);
            SFH_REQUIRE(objects.release(run));
        }
        SFH_REQUIRE(original_run_calls == 0);
    } else if (phrase) {
        const uint16_t empty[] = {0};
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       empty, 0, 1.5f) == pointer_at<sfh::ObjcId>(500));
        utf8_value = "Helvetica";
        SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                             name, data) == font_data);
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       ascii, 1, 1.5f) == pointer_at<sfh::ObjcId>(500));
        utf8_value = "Baskerville";
        SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                             name, data) == font_data);
        emit_glyph_calls = true;
        const uint16_t short_run[] = {uint16_t(u'A'), uint16_t(u'B'), uint16_t(u'C'), 0};
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       short_run, 3, 1.5f) == run);
        SFH_REQUIRE(length_argument == 21);
        SFH_REQUIRE(observed_visible_codepoints() == std::vector<uint32_t>({
            0x6211u, 0x80FDu, 0x541Eu, 0x4E0Bu, 0x73BBu, 0x7483u,
            0x800Cu, 0x4E0Du, 0x4F24u, 0x8EABu, 0x4F53u,
        }));
        const sfh::ObjcObjects objects(api);
        SFH_REQUIRE(objects.release(run));

        const uint16_t long_run[] = {
            uint16_t(u'A'), uint16_t(u'B'), uint16_t(u'C'), uint16_t(u'D'),
            uint16_t(u'E'), uint16_t(u'F'), uint16_t(u'G'), uint16_t(u'H'),
            uint16_t(u'I'), uint16_t(u'J'), uint16_t(u'K'), uint16_t(u'L'),
            uint16_t(u'M'), 0,
        };
        proxy_texture_calls_to_emit = 2;
        observed_codepoints.clear();
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       long_run, 13, 1.5f) == run);
        SFH_REQUIRE(length_argument == 21);
        SFH_REQUIRE(observed_visible_codepoints() == std::vector<uint32_t>({
            0x6211u, 0x80FDu, 0x541Eu, 0x4E0Bu, 0x73BBu, 0x7483u,
            0x800Cu, 0x4E0Du, 0x4F24u, 0x8EABu, 0x4F53u,
        }));
        SFH_REQUIRE(original_run_calls == 2);
        SFH_REQUIRE(objects.release(run));
        logger.close();
        std::ifstream input(log_path, std::ios::binary);
        const std::string log{std::istreambuf_iterator<char>{input},
                              std::istreambuf_iterator<char>{}};
        const std::string zero_calls =
            "severity=INFO] diagnostic texture font=Baskerville start=U+6211 texture_calls=0";
        const std::string multiple_calls =
            "severity=INFO] diagnostic texture font=Baskerville start=U+6211 texture_calls=2";
        const auto zero_position = log.find(zero_calls);
        const auto multiple_position = log.find(multiple_calls);
        SFH_REQUIRE(zero_position != std::string::npos);
        SFH_REQUIRE(log.find(zero_calls, zero_position + 1) == std::string::npos);
        SFH_REQUIRE(multiple_position != std::string::npos);
        SFH_REQUIRE(log.find(multiple_calls, multiple_position + 1) == std::string::npos);
    } else if (std::wcscmp(mode, L"sequential") == 0) {
        const uint16_t empty[] = {0};
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       empty, 0, 1.5f) == pointer_at<sfh::ObjcId>(500));
        SFH_REQUIRE(!hooks.diagnostic_observation().has_value());
        utf8_value = "Helvetica";
        SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                             name, data) == font_data);
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       ascii, 1, 1.5f) == pointer_at<sfh::ObjcId>(500));
        SFH_REQUIRE(!hooks.diagnostic_observation().has_value());
        utf8_value = "Baskerville";
        SFH_REQUIRE(sfh::font_data_init_hook(font_data, object_selector("initWithName:data:"),
                                             name, data) == font_data);
        emit_glyph_calls = true;
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       ascii, 1, 1.5f) == run);
        SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({0x4E39u}));
        SFH_REQUIRE(length_argument == 1);
        const auto observation = hooks.diagnostic_observation();
        SFH_REQUIRE(observation.has_value());
        SFH_REQUIRE(observation->codepoint == 0x4E39u);
        SFH_REQUIRE(observation->master_index == 2u);
        const sfh::ObjcObjects objects(api);
        SFH_REQUIRE(objects.release(run));
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       ascii, 1, 1.5f) == pointer_at<sfh::ObjcId>(500));
        SFH_REQUIRE(original_run_calls == 3);
    } else if (std::wcscmp(mode, L"concurrent") == 0) {
        emit_glyph_calls = true;
        const auto start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        SFH_REQUIRE(start != nullptr);
        std::array<DiagnosticThreadCall, 2> calls{{{start, nullptr}, {start, nullptr}}};
        std::array<HANDLE, 2> threads{
            CreateThread(nullptr, 0, &call_diagnostic_run, &calls[0], 0, nullptr),
            CreateThread(nullptr, 0, &call_diagnostic_run, &calls[1], 0, nullptr),
        };
        SFH_REQUIRE(threads[0] != nullptr && threads[1] != nullptr);
        SFH_REQUIRE(SetEvent(start) != FALSE);
        SFH_REQUIRE(WaitForMultipleObjects(static_cast<DWORD>(threads.size()), threads.data(),
                                           TRUE, 1000) == WAIT_OBJECT_0);
        const auto external_count = static_cast<int>(calls[0].result == run) +
            static_cast<int>(calls[1].result == run);
        SFH_REQUIRE(external_count == 1);
        SFH_REQUIRE(original_run_calls == 1);
        SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({0x4E39u}));
        const auto observation = hooks.diagnostic_observation();
        SFH_REQUIRE(observation.has_value());
        SFH_REQUIRE(observation->codepoint == 0x4E39u);
        SFH_REQUIRE(observation->master_index == 2u);
        const sfh::ObjcObjects objects(api);
        SFH_REQUIRE(objects.release(run));
        CloseHandle(threads[0]);
        CloseHandle(threads[1]);
        CloseHandle(start);
    } else if (range) {
        emit_glyph_calls = true;
        SFH_REQUIRE(sfh::font_run_hook(font, object_selector("runForChars:size:kerning:"),
                                       ascii, 1, 1.5f) == run);
        SFH_REQUIRE(length_argument == 1199);
        SFH_REQUIRE(observed_codepoints.size() == 1199);
        SFH_REQUIRE(observed_codepoints[0] == 0x4E00u);
        SFH_REQUIRE(observed_codepoints[598] == 0x4F2Bu);
        SFH_REQUIRE(observed_codepoints[600] == 0x4E00u);
        SFH_REQUIRE(observed_codepoints[1198] == 0x4F2Bu);
        const auto observation = hooks.diagnostic_observation();
        SFH_REQUIRE(observation.has_value());
        SFH_REQUIRE(observation->codepoint == 0x4E00u);
        SFH_REQUIRE(observation->master_index == 2u);
        SFH_REQUIRE(observation->run_length == 1199u);
        SFH_REQUIRE(observation->distinct_codepoint_count == 300u);
        logger.close();
        std::ifstream input(log_path, std::ios::binary);
        const std::string log{std::istreambuf_iterator<char>{input},
                              std::istreambuf_iterator<char>{}};
        SFH_REQUIRE(log.find("diagnostic font=Baskerville replacement=zh_Baskerville "
                             "start=U+4E00 codepoint=U+4E00 point_size=18.000 kerning=1.500 "
                             "source_run_length=1 source_first=U+0041 master_index=2 "
                             "run_length=1199 distinct_codepoints=300 "
                             "glyph_calls=1199 construction_complete=true outcome=success") !=
                    std::string::npos);
        const sfh::ObjcObjects objects(api);
        SFH_REQUIRE(objects.release(run));
    } else {
        SFH_REQUIRE(false);
    }

    gate.disable();
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
}

SFH_TEST(font_hook_diagnostic_consumes_first_matching_nonempty_run_once) {
    if (diagnostic_child_mode()) return;
    SFH_REQUIRE(run_diagnostic_child_process(L"sequential") == 0);
}

SFH_TEST(font_hook_diagnostic_concurrent_matching_calls_consume_once) {
    if (diagnostic_child_mode()) return;
    SFH_REQUIRE(run_diagnostic_child_process(L"concurrent") == 0);
}

SFH_TEST(font_hook_diagnostic_routes_600_position_range) {
    if (diagnostic_child_mode()) return;
    SFH_REQUIRE(run_diagnostic_child_process(L"range") == 0);
}

SFH_TEST(font_hook_diagnostic_persistently_replaces_matching_runs_with_phrase) {
    if (diagnostic_child_mode()) return;
    SFH_REQUIRE(run_diagnostic_child_process(L"phrase") == 0);
}

SFH_TEST(font_hook_diagnostic_persistently_replaces_multiple_fonts) {
    if (diagnostic_child_mode()) return;
    SFH_REQUIRE(run_diagnostic_child_process(L"phrases") == 0);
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

SFH_TEST(font_hook_dynamic_runtime_child) {
    std::array<wchar_t, 16> mode{};
    if (!GetEnvironmentVariableW(L"SFH_DYNAMIC_HOOK_CHILD", mode.data(), static_cast<DWORD>(mode.size()))) return;
    const bool static_fallback = std::wcscmp(mode.data(), L"static") == 0;
    const bool real_gl = std::wcscmp(mode.data(), L"gl") == 0;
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
    options.calibration = sfh::DynamicFontCalibration{48.0f, 0.0f};
    auto atlas = sfh::DynamicFontAtlas::create(options, {*western, coverage});
    SFH_REQUIRE(atlas);
    const auto* original_a = western->glyph_for(u'A');
    auto* atlas_view = atlas.get();

    auto api = object_api();
    sfh::RuntimeBridge bridge(api);
    sfh::ProxyRegistry proxies(api);
    const auto proxy_class = sfh::register_proxy_class(bridge, proxies);
    SFH_REQUIRE(proxy_class);
    sfh::HookGate gate;
    sfh::FontHookState hooks(api, *config.config, proxies, proxy_class, nullptr);
    SFH_REQUIRE(hooks.bind_dynamic_atlas("Baskerville", western, std::move(atlas)));
    SFH_REQUIRE(hooks.bind_resource("zh_Baskerville", make_master({u'?', u' ', u'A', 0x4E39, 0x0378})));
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

    emit_glyph_calls = true;
    if (static_fallback) {
        const uint16_t mixed[]{u'A', 0x4E39, 0x0378};
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, mixed, 3, 0) == run);
        SFH_REQUIRE(observed_atlas_size == 1024 && proxy_init_calls == 1);
        SFH_REQUIRE(observed_visible_codepoints() == std::vector<uint32_t>({u'A', 0x4E39, 0x0378}));
        SFH_REQUIRE(sfh::proxy_texture(run_proxy, object_selector("texture")) == super_texture_value);
        constexpr uint16_t missing_in_both[]{u'A', 0x0379};
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, missing_in_both, 2, 0) ==
                    pointer_at<sfh::ObjcId>(500));
    } else {
        const uint16_t mixed[]{u'A', 0x4E39, u'\r', u'\n', u'A'};
        SFH_REQUIRE(!sfh::DynamicFontAtlas::has_current_context());
        SFH_REQUIRE(sfh::font_run_hook(font, run_selector, mixed, 5, 0) == run);
        SFH_REQUIRE(observed_atlas_size == 2048 && observed_uv_scale == western->header().uv_scale);
        SFH_REQUIRE(observed_codepoints == std::vector<uint32_t>({u'A', 0x200B, 0x4E39, u'\r', u'\n', u'A'}));
        SFH_REQUIRE(observed_tokens == std::vector<uint8_t>({0, 1, 0, 0, 3, 0}));
        SFH_REQUIRE(observed_glyphs.front().x_advance == original_a->x_advance);
        SFH_REQUIRE(observed_glyphs.front().texture_x < 2048 && observed_glyphs[2].texture_x / 2048 == 4);
        SFH_REQUIRE(proxy_init_calls == 0 && dynamic_texture_creations == 0);
        SFH_REQUIRE(sfh::proxy_texture(run_proxy, object_selector("texture")) == nullptr);
        if (real_gl) check_dynamic_draw(hooks, gate, api, *atlas_view);
    }
    if (!real_gl) {
        const sfh::ObjcObjects objects(api);
        SFH_REQUIRE(objects.release(run));
        gate.disable();
        SFH_REQUIRE(gate.wait_idle(1000));
        SFH_REQUIRE(hooks.release_cached_proxies_after_idle());
    }
    SFH_REQUIRE(transaction.rollback());
    hooks.retire_after_rollback();
}

SFH_TEST(font_hook_dynamic_routes_without_context_and_falls_back_as_run) {
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"cpu") == 0);
    SFH_REQUIRE(run_hook_child_process(L"SFH_DYNAMIC_HOOK_CHILD", L"font_hook_dynamic_runtime_child", L"static") == 0);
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
