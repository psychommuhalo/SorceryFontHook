#include "../runtime/src/spirit_hook.h"
#include "test_framework.h"

#include <Windows.h>

#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>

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

std::array<sfh::Imp, 4> method_imps{};
std::array<const char*, 4> method_encodings{};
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

sfh::ObjcClass spirit_class() { return pointer_at<sfh::ObjcClass>(spirit_class_value); }
sfh::ObjcClass string_class() { return pointer_at<sfh::ObjcClass>(string_class_value); }
sfh::ObjcClass string_meta() { return pointer_at<sfh::ObjcClass>(string_meta_value); }
sfh::Selector spirit_selector() { return pointer_at<sfh::Selector>(spirit_selector_value); }
sfh::Selector utf8_selector() { return pointer_at<sfh::Selector>(utf8_selector_value); }
sfh::Selector string_selector() { return pointer_at<sfh::Selector>(string_selector_value); }
sfh::ObjcId name_object() { return pointer_at<sfh::ObjcId>(name_value); }
sfh::ObjcId description_object() { return pointer_at<sfh::ObjcId>(description_value); }
sfh::ObjcId translated_object() { return pointer_at<sfh::ObjcId>(translated_value); }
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
    return pointer_at<sfh::ObjcId>(result_value);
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
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (object == reinterpret_cast<sfh::ObjcId>(string_class())) return string_meta();
    if (object == name_object() || object == translated_object()) return string_class();
    return nullptr;
}

sfh::ObjcMethod fake_get_instance_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (cls == spirit_class() && selector == spirit_selector()) return method_at(1);
    if (cls == string_class() && selector == utf8_selector()) return method_at(2);
    if (cls == string_meta() && selector == string_selector()) return method_at(3);
    return nullptr;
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
    if (receiver == name_object() && selector == utf8_selector()) return method_imps[2];
    if (receiver == reinterpret_cast<sfh::ObjcId>(string_class()) &&
        selector == string_selector()) return method_imps[3];
    return nullptr;
}

sfh::RuntimeApi fake_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_get_class;
    api.sel_registerName = &fake_selector;
    api.class_getInstanceMethod = &fake_get_instance_method;
    api.method_getImplementation = &fake_get_implementation;
    api.method_getTypeEncoding = &fake_get_encoding;
    api.method_setImplementation = &fake_set_implementation;
    api.object_getClass = &fake_object_get_class;
    api.objc_msg_lookup = &fake_lookup;
    return api;
}

void reset_fake() {
    method_imps = {nullptr, as_imp(&original_spirit), as_imp(&utf8_string),
                   as_imp(&string_with_utf8)};
    method_encodings = {nullptr,
        "@44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32i36i40",
        "r*8@0:4", "@12@0:4r*8"};
    original_calls = utf8_calls = string_calls = setter_calls = 0;
    fail_utf8 = throw_utf8 = fail_string = throw_string = false;
    name_utf8 = "Panther";
    requested_utf8 = nullptr;
    seen_frame = {};
    seen_name = seen_description = nullptr;
    seen_flags = {};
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

}

SFH_TEST(spirit_hook_requires_exact_32_bit_initializer_and_string_encodings) {
    reset_fake();
    TestConfig config;
    for (const auto invalid_index : {1u, 2u, 3u}) {
        method_encodings[invalid_index] = "invalid";
        auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::SpiritHookState hooks(api, config.get());
        SFH_REQUIRE(!hooks.prepare(bridge, gate));
        SFH_REQUIRE(setter_calls == 0);
        reset_fake();
    }
}

SFH_TEST(spirit_hook_maps_only_name_and_delegates_all_fallbacks_through_lifecycle) {
    reset_fake();
    TestConfig config;
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::SpiritHookState hooks(api, config.get());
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
