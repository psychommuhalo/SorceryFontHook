#include "../runtime/src/pak_route_hook.h"
#include "../runtime/src/spirit_hook.h"
#include "test_framework.h"

#include <Windows.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {

template <typename Pointer>
Pointer pointer_at(uintptr_t value) { return reinterpret_cast<Pointer>(value); }

template <typename Function>
sfh::Imp as_imp(Function function) {
    static_assert(sizeof(Function) == sizeof(sfh::Imp));
    return std::bit_cast<sfh::Imp>(function);
}

using SpiritFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::SpiritFrame,
                                  sfh::ObjcId, sfh::ObjcId,
                                  std::int32_t, std::int32_t, std::int32_t);

constexpr uintptr_t spirit_class_value = 10;
constexpr uintptr_t string_class_value = 11;
constexpr uintptr_t string_meta_value = 12;
constexpr uintptr_t spirit_selector_value = 20;
constexpr uintptr_t utf8_selector_value = 21;
constexpr uintptr_t string_selector_value = 22;
constexpr uintptr_t name_value = 30;
constexpr uintptr_t description_value = 31;
constexpr uintptr_t translated_value = 32;
constexpr uintptr_t result_value = 33;
constexpr uintptr_t method_base_value = 100;

enum MethodIndex : std::size_t {
    parent_dealloc = 4, local_dealloc, label_set_text, layout_view, retain_object, release_object, method_count
};
enum SelectorValue : uintptr_t { dealloc_sel = 23, set_text_sel, layout_sel, retain_sel, release_sel };
constexpr uintptr_t parent_class_value = 13;
constexpr uintptr_t label_class_value = 14;
constexpr uintptr_t label_value = 34;
constexpr uintptr_t name_label_ivar = 50;

std::array<sfh::Imp, method_count> method_imps{};
std::array<const char*, method_count> method_encodings{};
int original_calls{};
int utf8_calls{};
int string_calls{};
int setter_calls{};
bool fail_utf8{};
bool throw_utf8{};
bool fail_string{};
bool throw_string{};
const char* name_utf8{"Panther"};
const char* requested_utf8{};
sfh::SpiritFrame seen_frame{};
sfh::ObjcId seen_name{};
sfh::ObjcId seen_description{};
std::array<std::int32_t, 3> seen_flags{};
bool live_fixture{};
int name_label_reads{};
int name_updates{};
int layout_updates{};
int super_calls{};
int dealloc_calls{};
int retained_names{};
int retained_views{};
sfh::ObjcId label_text{};

sfh::ObjcClass spirit_class() { return pointer_at<sfh::ObjcClass>(spirit_class_value); }
sfh::ObjcClass string_class() { return pointer_at<sfh::ObjcClass>(string_class_value); }
sfh::ObjcClass string_meta() { return pointer_at<sfh::ObjcClass>(string_meta_value); }
sfh::Selector spirit_selector() { return pointer_at<sfh::Selector>(spirit_selector_value); }
sfh::Selector utf8_selector() { return pointer_at<sfh::Selector>(utf8_selector_value); }
sfh::Selector string_selector() { return pointer_at<sfh::Selector>(string_selector_value); }
sfh::ObjcId name_object() { return pointer_at<sfh::ObjcId>(name_value); }
sfh::ObjcId description_object() { return pointer_at<sfh::ObjcId>(description_value); }
sfh::ObjcId translated_object() { return pointer_at<sfh::ObjcId>(translated_value); }
sfh::ObjcId result_object() { return pointer_at<sfh::ObjcId>(result_value); }
sfh::ObjcId label_object() { return pointer_at<sfh::ObjcId>(label_value); }
sfh::ObjcMethod method_at(std::size_t index) {
    return pointer_at<sfh::ObjcMethod>(method_base_value + index);
}
std::size_t method_index(sfh::ObjcMethod method) {
    return reinterpret_cast<uintptr_t>(method) - method_base_value;
}

sfh::ObjcId original_spirit(sfh::ObjcId, sfh::Selector, sfh::SpiritFrame frame,
                            sfh::ObjcId name, sfh::ObjcId description,
                            std::int32_t is_spirit, std::int32_t no_spirit,
                            std::int32_t is_female) {
    ++original_calls;
    seen_frame = frame;
    seen_name = name;
    seen_description = description;
    seen_flags = {is_spirit, no_spirit, is_female};
    label_text = name;
    return result_object();
}

void original_dealloc(sfh::ObjcId, sfh::Selector) { ++dealloc_calls; }
void original_label_setter(sfh::ObjcId, sfh::Selector, sfh::ObjcId name) { ++name_updates; label_text = name; }
void original_layout(sfh::ObjcId, sfh::Selector) { ++layout_updates; }
sfh::ObjcId original_retain(sfh::ObjcId self, sfh::Selector) {
    ++(self == result_object() ? retained_views : retained_names);
    return self;
}
void original_release(sfh::ObjcId self, sfh::Selector) {
    --(self == result_object() ? retained_views : retained_names);
}

const char* utf8_string(sfh::ObjcId, sfh::Selector) {
    ++utf8_calls;
    if (throw_utf8) throw std::runtime_error("utf8");
    return fail_utf8 ? nullptr : name_utf8;
}

sfh::ObjcId string_with_utf8(sfh::ObjcId, sfh::Selector, const char* value) {
    ++string_calls;
    requested_utf8 = value;
    if (throw_string) throw std::runtime_error("string");
    return fail_string ? nullptr : translated_object();
}

sfh::ObjcClass fake_get_class(const char* name) {
    if (std::string_view{name} == "SpiritView") return spirit_class();
    if (std::string_view{name} == "NSString") return string_class();
    return nullptr;
}

sfh::Selector fake_selector(const char* name) {
    if (std::string_view{name} ==
        "initWithFrame:spiritName:description:isSpirit:noSpirit:isFemale:") {
        return spirit_selector();
    }
    if (std::string_view{name} == "UTF8String") return utf8_selector();
    if (std::string_view{name} == "stringWithUTF8String:") return string_selector();
    if (std::string_view{name} == "dealloc") return pointer_at<sfh::Selector>(dealloc_sel);
    if (std::string_view{name} == "setText:") return pointer_at<sfh::Selector>(set_text_sel);
    if (std::string_view{name} == "layoutIfNeeded") return pointer_at<sfh::Selector>(layout_sel);
    if (std::string_view{name} == "retain") return pointer_at<sfh::Selector>(retain_sel);
    if (std::string_view{name} == "release") return pointer_at<sfh::Selector>(release_sel);
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (object == reinterpret_cast<sfh::ObjcId>(string_class())) return string_meta();
    if (object == name_object() || object == translated_object()) return string_class();
    if (object == result_object()) return spirit_class();
    if (object == label_object()) return pointer_at<sfh::ObjcClass>(label_class_value);
    return nullptr;
}

sfh::ObjcMethod fake_get_instance_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (cls == spirit_class() && selector == spirit_selector()) return method_at(1);
    if (cls == string_class() && selector == utf8_selector()) return method_at(2);
    if (cls == string_meta() && selector == string_selector()) return method_at(3);
    if (!live_fixture) return nullptr;
    const auto selection = reinterpret_cast<uintptr_t>(selector);
    const auto owner = reinterpret_cast<uintptr_t>(cls);
    if (selection == dealloc_sel) {
        if (cls == spirit_class() && method_imps[local_dealloc]) return method_at(local_dealloc);
        if (cls == spirit_class() || owner == parent_class_value) return method_at(parent_dealloc);
    }
    if (selection == set_text_sel && owner == label_class_value) return method_at(label_set_text);
    if (selection == layout_sel && (owner == label_class_value || cls == spirit_class())) return method_at(layout_view);
    if (selection == retain_sel) return method_at(retain_object);
    if (selection == release_sel) return method_at(release_object);
    return nullptr;
}

sfh::ObjcClass fake_superclass(sfh::ObjcClass cls) {
    return cls == spirit_class() ? pointer_at<sfh::ObjcClass>(parent_class_value) : nullptr;
}

sfh::ObjcBool fake_add_method(sfh::ObjcClass cls, sfh::Selector selector, sfh::Imp original, const char* encoding) {
    if (cls != spirit_class() || selector != pointer_at<sfh::Selector>(dealloc_sel)) return 0;
    method_imps[local_dealloc] = original;
    method_encodings[local_dealloc] = encoding;
    return 1;
}

sfh::ObjcIvar fake_ivar(sfh::ObjcClass cls, const char* name) {
    return live_fixture && cls == spirit_class() && std::string_view{name} == "_nameLabel"
        ? pointer_at<sfh::ObjcIvar>(name_label_ivar) : nullptr;
}

std::ptrdiff_t fake_ivar_offset(sfh::ObjcIvar) { return sizeof(sfh::ObjcId); }
std::size_t fake_instance_size(sfh::ObjcClass) { return 2 * sizeof(sfh::ObjcId); }
const char* fake_ivar_type(sfh::ObjcIvar) { return "@\"AP_Label\""; }
sfh::ObjcId fake_get_ivar(sfh::ObjcId view, sfh::ObjcIvar ivar) {
    if (view != result_object() || ivar != pointer_at<sfh::ObjcIvar>(name_label_ivar)) return nullptr;
    ++name_label_reads;
    return label_object();
}

const char* fake_get_encoding(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    return index < method_encodings.size() ? method_encodings[index] : nullptr;
}

sfh::Imp fake_get_implementation(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    return index < method_imps.size() ? method_imps[index] : nullptr;
}

sfh::Imp fake_set_implementation(sfh::ObjcMethod method, sfh::Imp replacement) {
    ++setter_calls;
    const auto index = method_index(method);
    if (index >= method_imps.size()) return nullptr;
    const auto displaced = method_imps[index];
    method_imps[index] = replacement;
    return displaced;
}

sfh::Imp fake_lookup(sfh::ObjcId receiver, sfh::Selector selector) {
    return fake_get_implementation(fake_get_instance_method(fake_object_get_class(receiver), selector));
}

sfh::Imp fake_lookup_super(sfh::ObjcSuper* receiver, sfh::Selector selector) {
    ++super_calls;
    return fake_get_implementation(fake_get_instance_method(receiver->super_class, selector));
}

sfh::RuntimeApi fake_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_get_class;
    api.sel_registerName = &fake_selector;
    api.class_getInstanceMethod = &fake_get_instance_method;
    api.class_getSuperclass = &fake_superclass;
    api.class_addMethod = &fake_add_method;
    api.class_getInstanceVariable = &fake_ivar;
    api.ivar_getOffset = &fake_ivar_offset;
    api.ivar_getTypeEncoding = &fake_ivar_type;
    api.class_getInstanceSize = &fake_instance_size;
    api.object_getIvar = &fake_get_ivar;
    api.method_getImplementation = &fake_get_implementation;
    api.method_getTypeEncoding = &fake_get_encoding;
    api.method_setImplementation = &fake_set_implementation;
    api.object_getClass = &fake_object_get_class;
    api.objc_msg_lookup = &fake_lookup;
    api.objc_msg_lookup_super = &fake_lookup_super;
    return api;
}

void reset_fake() {
    method_imps = {nullptr, as_imp(&original_spirit), as_imp(&utf8_string),
                   as_imp(&string_with_utf8), as_imp(&original_dealloc), nullptr, as_imp(&original_label_setter),
                   as_imp(&original_layout), as_imp(&original_retain), as_imp(&original_release)};
    method_encodings = {nullptr,
        "@44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32i36i40",
        "r*8@0:4", "@12@0:4r*8", "v8@0:4", nullptr, "v12@0:4@8", "v8@0:4", "@8@0:4", "Vv8@0:4"};
    original_calls = utf8_calls = string_calls = setter_calls = 0;
    fail_utf8 = throw_utf8 = fail_string = throw_string = false;
    name_utf8 = "Panther";
    requested_utf8 = nullptr;
    seen_frame = {};
    seen_name = seen_description = nullptr;
    seen_flags = {};
    live_fixture = false;
    name_label_reads = name_updates = layout_updates = super_calls = dealloc_calls = 0;
    retained_names = retained_views = 0;
    label_text = nullptr;
}

class TestConfig {
public:
    TestConfig() {
        std::array<wchar_t, MAX_PATH> temp_path{};
        std::array<wchar_t, MAX_PATH> temp_name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(temp_path.size()), temp_path.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(temp_path.data(), L"sfh", 0, temp_name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(temp_name.data(), error));
        SFH_REQUIRE(std::filesystem::create_directories(
            std::filesystem::path(temp_name.data()) / L"mods" / L"fonts", error));
        root_ = temp_name.data();
        std::ofstream output(root_ / L"mods" / L"SorceryFontHook.ini", std::ios::binary);
        output << "[general]\nfont_root=mods/fonts\nmax_resource_bytes=1024\n"
                  "[fonts]\nBaskerville=zh_Baskerville\n"
                  "[spirit_names]\nPanther=\xE9\xBB\x91\xE8\xB1\xB9\n";
        output.close();
        auto loaded = sfh::load_config(root_);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
        config_ = std::move(*loaded.config);
    }
    ~TestConfig() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }
    const sfh::Config& get() const noexcept { return config_; }
    const std::filesystem::path& root() const noexcept { return root_; }
private:
    std::filesystem::path root_;
    sfh::Config config_;
};

sfh::ObjcId invoke(sfh::SpiritFrame frame = {{1.25f, 2.5f}, {3.75f, 4.5f}},
                   sfh::ObjcId name = name_object()) {
    return std::bit_cast<SpiritFn>(method_imps[1])(
        pointer_at<sfh::ObjcId>(40), spirit_selector(), frame, name,
        description_object(), 7, 8, 9);
}

struct ControllerFixture {
    enum Value : uintptr_t {
        controller_class = 200, dictionary_class, dictionary_meta, filename, root, spirits,
        spirits_key, other_key, heading_label, description_label, heading,
        zh_description, en_description, zh_instructions, en_instructions, zh_pray, en_pray,
        file_sel = 230, view_sel, refresh_sel, load_sel, entry_sel,
        spirit_ivar = 240, text_ivar, god_ivar, heading_ivar, description_ivar,
        method_base = 250
    };
    enum Method : std::size_t { init, dealloc, view, refresh, load, entry, count };
    struct Controller {
        sfh::ObjcId isa{};
        sfh::ObjcId spirit{};
        sfh::ObjcId description{};
        std::int32_t god{};
        std::int32_t reserved{};
    };

    ControllerFixture() { active = this; live_fixture = true; }
    ~ControllerFixture() { active = nullptr; }
    static ControllerFixture* active;
    sfh::LocaleState locale{{}};
    Controller controller{};
    sfh::ObjcId shown_heading{}, shown_description{}, shown_instructions{}, shown_pray{};
    int filename_refs{}, zh_refs{}, en_refs{}, controller_refs{}, loads{}, refreshes{};
    bool fallback{};
    std::array<sfh::Imp, count> imps{as_imp(&initialize), nullptr, as_imp(&get_view),
                                    as_imp(&refresh_content), as_imp(&load_dictionary), as_imp(&get_entry)};
    std::array<const char*, count> encodings{"@12@0:4@8", "v8@0:4", "@8@0:4", "v8@0:4",
                                            "@16@0:4@8@12", "@12@0:4@8"};

    static sfh::ObjcId object(Value value) { return pointer_at<sfh::ObjcId>(value); }
    static sfh::ObjcId controller_id() { return reinterpret_cast<sfh::ObjcId>(&active->controller); }
    static sfh::ObjcMethod method(Method m) { return pointer_at<sfh::ObjcMethod>(method_base + static_cast<std::uintptr_t>(m)); }
    bool chinese() const { return locale.mode() == sfh::LocaleMode::zh; }

    static sfh::ObjcId initialize(sfh::ObjcId, sfh::Selector, sfh::ObjcId file) {
        const auto resources = load_dictionary(nullptr, nullptr, file, nullptr);
        if (!resources) return nullptr;
        active->controller.spirit = name_object();
        const auto description = get_entry(get_entry(resources, nullptr, object(spirits_key)), nullptr, name_object());
        active->controller.description = retain(description, nullptr);
        active->shown_description = description;
        refresh_content(nullptr, nullptr);
        return controller_id();
    }
    static sfh::ObjcId get_view(sfh::ObjcId, sfh::Selector) { return result_object(); }
    static void refresh_content(sfh::ObjcId, sfh::Selector) {
        ++active->refreshes;
        active->shown_instructions = object(active->chinese() ? zh_instructions : en_instructions);
        active->shown_pray = object(active->chinese() ? zh_pray : en_pray);
    }
    static sfh::ObjcId load_dictionary(sfh::ObjcId, sfh::Selector, sfh::ObjcId file, sfh::ObjcId type) {
        if (file != object(filename) || type) return nullptr;
        ++active->loads;
        return object(root);
    }
    static sfh::ObjcId get_entry(sfh::ObjcId self, sfh::Selector, sfh::ObjcId key) {
        if (self == object(root) && key == object(spirits_key)) return object(spirits);
        if (self != object(spirits) || key != (active->fallback ? object(other_key) : name_object())) return nullptr;
        return object(active->chinese() ? zh_description : en_description);
    }
    static int* refs(sfh::ObjcId self) {
        if (self == object(filename)) return &active->filename_refs;
        if (self == object(zh_description)) return &active->zh_refs;
        if (self == object(en_description)) return &active->en_refs;
        if (self == controller_id()) return &active->controller_refs;
        return nullptr;
    }
    static sfh::ObjcId retain(sfh::ObjcId self, sfh::Selector sel) {
        if (auto* count = refs(self)) { ++*count; return self; }
        return original_retain(self, sel);
    }
    static void release(sfh::ObjcId self, sfh::Selector sel) {
        if (auto* count = refs(self)) { --*count; return; }
        original_release(self, sel);
    }
    static void parent_cleanup(sfh::ObjcId self, sfh::Selector sel) {
        if (self == controller_id() && active->controller.description)
            release(std::exchange(active->controller.description, nullptr), nullptr);
        original_dealloc(self, sel);
    }
    static void set_text(sfh::ObjcId self, sfh::Selector sel, sfh::ObjcId text) {
        if (self == object(heading_label)) active->shown_heading = text;
        else if (self == object(description_label)) active->shown_description = text;
        else original_label_setter(self, sel, text);
    }
    static const char* read_string(sfh::ObjcId self, sfh::Selector sel) {
        if (self == object(zh_description)) return "zh description";
        if (self == object(en_description)) return "en description";
        return utf8_string(self, sel);
    }
    static sfh::ObjcId create_string(sfh::ObjcId self, sfh::Selector sel, const char* text) {
        const std::string_view input{text};
        if (input == "spirits") return object(spirits_key);
        if (input == "other") return object(other_key);
        if (input == "Your Spirit is the") return object(heading);
        return string_with_utf8(self, sel, text);
    }

    sfh::RuntimeApi api() {
        method_imps[2] = as_imp(&read_string);
        method_imps[3] = as_imp(&create_string);
        method_imps[retain_object] = as_imp(&retain);
        method_imps[release_object] = as_imp(&release);
        method_imps[parent_dealloc] = as_imp(&parent_cleanup);
        method_imps[label_set_text] = as_imp(&set_text);
        auto api = fake_api();
        api.objc_getClass = +[](const char* name) {
            if (std::string_view{name} == "SpiritViewController") return pointer_at<sfh::ObjcClass>(controller_class);
            if (std::string_view{name} == "NSDictionary") return pointer_at<sfh::ObjcClass>(dictionary_class);
            return fake_get_class(name);
        };
        api.sel_registerName = +[](const char* name) {
            constexpr const char* selectors[]{"initWithFile:", "spiritView", "refreshTextContent",
                                              "dictionaryWithResource:ofType:", "objectForKeyedSubscript:"};
            for (std::size_t i = 0; i < std::size(selectors); ++i)
                if (std::string_view{name} == selectors[i]) return pointer_at<sfh::Selector>(file_sel + i);
            return fake_selector(name);
        };
        api.object_getClass = +[](sfh::ObjcId self) {
            if (self == controller_id()) return pointer_at<sfh::ObjcClass>(controller_class);
            if (self == object(dictionary_class)) return pointer_at<sfh::ObjcClass>(dictionary_meta);
            if (self == object(root) || self == object(spirits)) return pointer_at<sfh::ObjcClass>(dictionary_class);
            if (self == object(heading_label) || self == object(description_label))
                return pointer_at<sfh::ObjcClass>(label_class_value);
            if (refs(self)) return string_class();
            return fake_object_get_class(self);
        };
        api.class_getInstanceMethod = +[](sfh::ObjcClass cls, sfh::Selector sel) {
            const auto selector = reinterpret_cast<uintptr_t>(sel);
            const auto owner = reinterpret_cast<uintptr_t>(cls);
            if (owner == controller_class) {
                if (selector == file_sel) return method(init);
                if (selector == dealloc_sel) return active->imps[dealloc] ? method(dealloc) : method_at(parent_dealloc);
                if (selector == view_sel) return method(view);
                if (selector == refresh_sel) return method(refresh);
            }
            if (owner == dictionary_meta && selector == load_sel) return method(load);
            if (owner == dictionary_class && selector == entry_sel) return method(entry);
            return fake_get_instance_method(cls, sel);
        };
        api.objc_msg_lookup = +[](sfh::ObjcId self, sfh::Selector sel) {
            return active->runtime.method_getImplementation(
                active->runtime.class_getInstanceMethod(active->runtime.object_getClass(self), sel));
        };
        api.class_getSuperclass = +[](sfh::ObjcClass cls) {
            if (cls == pointer_at<sfh::ObjcClass>(controller_class)) return pointer_at<sfh::ObjcClass>(parent_class_value);
            return fake_superclass(cls);
        };
        api.class_addMethod = +[](sfh::ObjcClass cls, sfh::Selector sel, sfh::Imp imp, const char* encoding) -> sfh::ObjcBool {
            if (cls == pointer_at<sfh::ObjcClass>(controller_class) && sel == pointer_at<sfh::Selector>(dealloc_sel)) {
                active->imps[dealloc] = imp;
                return 1;
            }
            return fake_add_method(cls, sel, imp, encoding);
        };
        api.method_getImplementation = +[](sfh::ObjcMethod m) {
            const auto value = reinterpret_cast<uintptr_t>(m);
            return value >= method_base ? active->imps[value - method_base] : fake_get_implementation(m);
        };
        api.method_getTypeEncoding = +[](sfh::ObjcMethod m) {
            const auto value = reinterpret_cast<uintptr_t>(m);
            return value >= method_base ? active->encodings[value - method_base] : fake_get_encoding(m);
        };
        api.method_setImplementation = +[](sfh::ObjcMethod m, sfh::Imp imp) {
            const auto value = reinterpret_cast<uintptr_t>(m);
            return value >= method_base ? std::exchange(active->imps[value - method_base], imp)
                                        : fake_set_implementation(m, imp);
        };
        api.class_getInstanceVariable = +[](sfh::ObjcClass cls, const char* name) {
            const std::string_view field{name};
            if (cls == pointer_at<sfh::ObjcClass>(controller_class)) {
                if (field == "_currentSpirit") return pointer_at<sfh::ObjcIvar>(spirit_ivar);
                if (field == "_currentSpiritDescription") return pointer_at<sfh::ObjcIvar>(text_ivar);
                if (field == "_currentGod") return pointer_at<sfh::ObjcIvar>(god_ivar);
            }
            if (cls == spirit_class()) {
                if (field == "_yourSpiritIsLabel") return pointer_at<sfh::ObjcIvar>(heading_ivar);
                if (field == "_descriptionLabel") return pointer_at<sfh::ObjcIvar>(description_ivar);
            }
            return fake_ivar(cls, name);
        };
        api.ivar_getOffset = +[](sfh::ObjcIvar ivar) -> std::ptrdiff_t {
            switch (reinterpret_cast<uintptr_t>(ivar)) {
            case spirit_ivar: return offsetof(Controller, spirit);
            case text_ivar: return offsetof(Controller, description);
            case god_ivar: return offsetof(Controller, god);
            default: return fake_ivar_offset(ivar);
            }
        };
        api.ivar_getTypeEncoding = +[](sfh::ObjcIvar ivar) {
            return ivar == pointer_at<sfh::ObjcIvar>(god_ivar) ? "i" : fake_ivar_type(ivar);
        };
        api.class_getInstanceSize = +[](sfh::ObjcClass cls) {
            return cls == pointer_at<sfh::ObjcClass>(controller_class) ? sizeof(Controller) : fake_instance_size(cls);
        };
        api.object_getIvar = +[](sfh::ObjcId self, sfh::ObjcIvar ivar) {
            if (self == controller_id() && ivar == pointer_at<sfh::ObjcIvar>(spirit_ivar)) return active->controller.spirit;
            if (self == result_object()) {
                if (ivar == pointer_at<sfh::ObjcIvar>(heading_ivar)) return object(heading_label);
                if (ivar == pointer_at<sfh::ObjcIvar>(description_ivar)) return object(description_label);
            }
            return fake_get_ivar(self, ivar);
        };
        runtime = api;
        return api;
    }

    sfh::RuntimeApi runtime{};
};

ControllerFixture* ControllerFixture::active{};

}

SFH_TEST(spirit_hook_prefers_packed_exact_names_to_ini) {
    reset_fake();
    TestConfig config;
    const auto dir = config.root() / L"localization";
    std::filesystem::create_directory(dir);
    constexpr char table[] = "exact\tPanther\t豹\nexact\tFox\t狐狸\n";
    constexpr unsigned size = sizeof(table) - 1;
    constexpr std::uint32_t header[]{1, 64, 40, 14, 64, size, size, 0};
    std::ofstream file(dir / L"locale.sfhpak", std::ios::binary);
    file.write("SFHPAK01", 8).write(reinterpret_cast<const char*>(header), sizeof(header));
    file.write("ui-strings.tsv", 14).write("\0\0\0\0\0\0\0\0\0\0", 10).write(table, size);
    file.close();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    const auto pak = sfh::open_locale_pak(dir / L"locale.sfhpak");
    SFH_REQUIRE(pak);
    sfh::LocaleState locale({});
    sfh::SpiritHookState hooks(api, config.get(), &locale, nullptr, pak);
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.prepare(bridge, gate) && hooks.stage(transaction));
    transaction.commit();
    gate.enable();
    invoke();
    SFH_REQUIRE(seen_name == translated_object() && std::string_view(requested_utf8) == "豹");
    locale.set_mode(sfh::LocaleMode::en);
    invoke();
    SFH_REQUIRE(seen_name == name_object());
    locale.set_mode(sfh::LocaleMode::zh);
    name_utf8 = "Fox";
    invoke();
    SFH_REQUIRE(seen_name == name_object());
    gate.disable();
    SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
    hooks.retire_after_rollback();
}

SFH_TEST(spirit_hook_requires_exact_32_bit_initializer_and_string_encodings) {
    reset_fake();
    TestConfig config;
    for (const auto invalid_index : {1u, 2u, 3u}) {
        method_encodings[invalid_index] = "invalid";
        auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::SpiritHookState hooks(api, config.get(), nullptr, nullptr, {});
        SFH_REQUIRE(!hooks.prepare(bridge, gate));
        SFH_REQUIRE(setter_calls == 0);
        reset_fake();
    }
}

SFH_TEST(spirit_hook_refreshes_live_name_label_from_english_and_forgets_dealloc) {
    reset_fake();
    live_fixture = true;
    TestConfig config;
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({.initial_mode = sfh::LocaleMode::en});
    sfh::SpiritHookState hooks(api, config.get(), &locale, nullptr, {});
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.prepare(bridge, gate) && hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    SFH_REQUIRE(invoke() == result_object() && label_text == name_object());
    SFH_REQUIRE(name_updates == 0 && retained_views == 0 && retained_names == 3);
    locale.set_mode(sfh::LocaleMode::zh);
    SFH_REQUIRE(label_text == name_object());
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(label_text == translated_object() && name_updates == 1 && name_label_reads == 1);
    SFH_REQUIRE(layout_updates == 2 && retained_views == 0 && original_calls == 1);
    locale.set_mode(sfh::LocaleMode::en);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(label_text == name_object() && name_updates == 2 && layout_updates == 4);

    using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
    const auto dealloc = std::bit_cast<DeallocFn>(method_imps[local_dealloc]);
    const auto command = pointer_at<sfh::Selector>(dealloc_sel);
    SFH_REQUIRE(method_imps[parent_dealloc] == as_imp(&original_dealloc));
    dealloc(result_object(), command);
    SFH_REQUIRE(super_calls == 1 && dealloc_calls == 1 && retained_names == 1);
    locale.set_mode(sfh::LocaleMode::zh);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(name_updates == 2 && name_label_reads == 2);

    SFH_REQUIRE(invoke() == result_object() && label_text == translated_object());
    gate.disable();
    SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
    hooks.retire_after_rollback();
    SFH_REQUIRE(retained_names == 0 && retained_views == 0);
    locale.set_mode(sfh::LocaleMode::en);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(name_updates == 2);
    dealloc(result_object(), command);
    SFH_REQUIRE(super_calls == 2 && dealloc_calls == 2);
}

SFH_TEST(spirit_hook_refreshes_controller_text_zh_en_zh_and_releases_filename) {
    reset_fake();
    TestConfig config;
    ControllerFixture fixture;
    auto api = fixture.api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::SpiritHookState hooks(api, config.get(), &fixture.locale, nullptr, {});
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.prepare(bridge, gate) && hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    using FileFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
    const auto initialize = std::bit_cast<FileFn>(fixture.imps[fixture.init]);
    const auto dealloc = std::bit_cast<DeallocFn>(fixture.imps[fixture.dealloc]);
    const auto file_sel = pointer_at<sfh::Selector>(fixture.file_sel);
    const auto dealloc_command = pointer_at<sfh::Selector>(dealloc_sel);
    const auto file = fixture.object(fixture.filename);
    const auto controller = fixture.controller_id();
    SFH_REQUIRE(initialize(nullptr, file_sel, nullptr) == nullptr && fixture.filename_refs == 0);
    SFH_REQUIRE(initialize(nullptr, file_sel, file) == controller && fixture.filename_refs == 1);
    SFH_REQUIRE(invoke() == result_object() && label_text == translated_object());

    const auto check_text = [&](bool chinese, int calls) {
        const auto description = fixture.object(chinese ? fixture.zh_description : fixture.en_description);
        SFH_REQUIRE(fixture.loads == calls && fixture.refreshes == calls);
        SFH_REQUIRE(fixture.controller.description == description && fixture.shown_description == description);
        SFH_REQUIRE(fixture.shown_instructions == fixture.object(chinese ? fixture.zh_instructions : fixture.en_instructions));
        SFH_REQUIRE(fixture.shown_pray == fixture.object(chinese ? fixture.zh_pray : fixture.en_pray));
        SFH_REQUIRE(fixture.zh_refs == (chinese ? 1 : 0) && fixture.en_refs == (chinese ? 0 : 1));
        SFH_REQUIRE(fixture.filename_refs == 1 && fixture.controller_refs == 0);
    };
    check_text(true, 1);
    fixture.locale.set_mode(sfh::LocaleMode::en);
    fixture.locale.poll_refresh_on_main_thread();
    check_text(false, 2);
    SFH_REQUIRE(label_text == name_object() && fixture.shown_heading == fixture.object(fixture.heading));

    fixture.fallback = true;
    fixture.locale.set_mode(sfh::LocaleMode::zh);
    fixture.locale.poll_refresh_on_main_thread();
    check_text(true, 3);
    SFH_REQUIRE(label_text == translated_object());

    SFH_REQUIRE(method_imps[parent_dealloc] == as_imp(&ControllerFixture::parent_cleanup));
    dealloc(controller, dealloc_command);
    SFH_REQUIRE(dealloc_calls == 1 && super_calls == 1 && fixture.filename_refs == 0 && fixture.zh_refs == 0);
    fixture.locale.set_mode(sfh::LocaleMode::en);
    fixture.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(fixture.loads == 3 && fixture.refreshes == 3);

    fixture.fallback = false;
    SFH_REQUIRE(initialize(controller, file_sel, file) == controller && fixture.filename_refs == 1);
    gate.disable();
    SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
    hooks.retire_after_rollback();
    SFH_REQUIRE(fixture.filename_refs == 0 && fixture.en_refs == 1);
    SFH_REQUIRE(fixture.imps[fixture.init] == as_imp(&ControllerFixture::initialize));
    SFH_REQUIRE(fixture.imps[fixture.dealloc] == as_imp(&ControllerFixture::parent_cleanup));
    fixture.locale.set_mode(sfh::LocaleMode::zh);
    fixture.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(fixture.loads == 4 && fixture.refreshes == 4);
    dealloc(controller, dealloc_command);
    SFH_REQUIRE(dealloc_calls == 2 && super_calls == 2 && fixture.en_refs == 0);
    SFH_REQUIRE(initialize(controller, file_sel, file) == controller && fixture.filename_refs == 0);
    dealloc(controller, dealloc_command);
    SFH_REQUIRE(dealloc_calls == 3 && fixture.zh_refs == 0);
}

SFH_TEST(spirit_hook_maps_only_name_and_delegates_all_fallbacks_through_lifecycle) {
    reset_fake();
    TestConfig config;
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::SpiritHookState hooks(api, config.get(), nullptr, nullptr, {});
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();

    const auto captured = std::bit_cast<SpiritFn>(method_imps[1]);
    SFH_REQUIRE(invoke() == pointer_at<sfh::ObjcId>(result_value));
    SFH_REQUIRE(seen_name == name_object());
    SFH_REQUIRE(utf8_calls == 0);

    gate.enable();
    const sfh::SpiritFrame expected{{1.25f, 2.5f}, {3.75f, 4.5f}};
    SFH_REQUIRE(invoke(expected) == pointer_at<sfh::ObjcId>(result_value));
    SFH_REQUIRE(seen_frame.origin.x == expected.origin.x &&
                seen_frame.origin.y == expected.origin.y &&
                seen_frame.size.width == expected.size.width &&
                seen_frame.size.height == expected.size.height);
    SFH_REQUIRE(seen_name == translated_object());
    SFH_REQUIRE(seen_description == description_object());
    const std::array<std::int32_t, 3> expected_flags{7, 8, 9};
    SFH_REQUIRE(seen_flags == expected_flags);
    SFH_REQUIRE(std::string_view{requested_utf8} ==
                "\xE9\xBB\x91\xE8\xB1\xB9");

    name_utf8 = "Fox";
    SFH_REQUIRE(invoke() == pointer_at<sfh::ObjcId>(result_value));
    SFH_REQUIRE(seen_name == name_object());
    SFH_REQUIRE(string_calls == 1);

    name_utf8 = "Panther";
    for (auto* failure : {&fail_utf8, &throw_utf8, &fail_string, &throw_string}) {
        *failure = true;
        SFH_REQUIRE(invoke() == pointer_at<sfh::ObjcId>(result_value));
        SFH_REQUIRE(seen_name == name_object());
        *failure = false;
    }
    SFH_REQUIRE(invoke({}, nullptr) == pointer_at<sfh::ObjcId>(result_value));
    SFH_REQUIRE(seen_name == nullptr);

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
    SFH_REQUIRE(method_imps[1] == as_imp(&original_spirit));
    SFH_REQUIRE(captured(pointer_at<sfh::ObjcId>(40), spirit_selector(), expected,
                         name_object(), description_object(), 7, 8, 9) ==
                pointer_at<sfh::ObjcId>(result_value));
    SFH_REQUIRE(seen_name == name_object());
}
