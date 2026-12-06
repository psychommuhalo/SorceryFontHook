#include "../src/resource_hook.h"
#include "../src/pak_route_hook.h"
#include "test_framework.h"

#include <Windows.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

class TempDirectory {
public:
    TempDirectory() {
        std::array<wchar_t, MAX_PATH> temp_path{};
        std::array<wchar_t, MAX_PATH> temp_name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(temp_path.size()), temp_path.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(temp_path.data(), L"sfh", 0, temp_name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(temp_name.data(), error));
        SFH_REQUIRE(!error);
        SFH_REQUIRE(std::filesystem::create_directory(temp_name.data(), error));
        SFH_REQUIRE(!error);
        path_ = temp_name.data();
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    SFH_REQUIRE(output.good());
}

template <typename Pointer>
Pointer pointer_at(uintptr_t value) {
    return reinterpret_cast<Pointer>(value);
}

template <typename Function>
sfh::Imp as_imp(Function function) {
    static_assert(sizeof(Function) == sizeof(sfh::Imp));
    return std::bit_cast<sfh::Imp>(function);
}

using ResourceFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId);

constexpr uintptr_t bundle_class_value = 10;
constexpr uintptr_t bundle_meta_value = 11;
constexpr uintptr_t string_class_value = 12;
constexpr uintptr_t string_meta_value = 13;
constexpr uintptr_t data_class_value = 14;
constexpr uintptr_t data_meta_value = 15;
constexpr uintptr_t resource_selector_value = 20;
constexpr uintptr_t utf8_selector_value = 21;
constexpr uintptr_t data_selector_value = 22;
constexpr uintptr_t resource_name_value = 30;
constexpr uintptr_t resource_type_value = 31;
constexpr uintptr_t data_result_value = 32;
constexpr uintptr_t original_result_value = 33;
constexpr uintptr_t instance_result_value = 34;
constexpr uintptr_t method_base_value = 100;

std::array<sfh::Imp, 4> method_imps{};
std::array<const char*, 4> method_encodings{};
int original_calls{};
int instance_calls{};
int stale_calls{};
int utf8_calls{};
int data_calls{};
int setter_calls{};
bool stale_pre_read{};
bool activate_during_setter{};
bool activation_returned_inside_setter{};
bool fail_set{};
bool fail_name_utf8{};
bool fail_type_utf8{};
bool throw_name_utf8{};
bool fail_data{};
bool throw_data{};
bool block_original{};
const char* observed_locale_container{};
const char* resource_name_utf8{"zh_Baskerville"};
const char* resource_type_utf8{"ktx"};
std::vector<std::byte> copied_data;
HANDLE activation_started{};
HANDLE activation_done{};
HANDLE activation_thread{};
HANDLE original_entered{};
HANDLE original_release{};
sfh::ObjcId activation_result{};

enum class LoaderOutcome {
    success,
    missing,
    empty,
    oversized_rejected,
};

struct LoaderContext {
    int calls{};
    LoaderOutcome outcome{LoaderOutcome::success};
    bool reenter{};
    sfh::ObjcId inner_result{};
    std::shared_ptr<std::vector<std::byte>> bytes{
        std::make_shared<std::vector<std::byte>>(
            std::initializer_list<std::byte>{std::byte{0x10}, std::byte{0x20}, std::byte{0x30}})};
};

struct SpellbookLoaderContext {
    int calls{};
    std::shared_ptr<std::vector<std::byte>> bytes{
        std::make_shared<std::vector<std::byte>>(
            std::initializer_list<std::byte>{std::byte{0x89}, std::byte{0x50}, std::byte{0x4e}})};
};

struct LocaleLoaderContext {
    int calls{};
    std::shared_ptr<std::vector<std::byte>> bytes{
        std::make_shared<std::vector<std::byte>>(
            std::initializer_list<std::byte>{std::byte{0x53}, std::byte{0x74}, std::byte{0x6f}})};
};

sfh::ObjcClass bundle_class() {
    return pointer_at<sfh::ObjcClass>(bundle_class_value);
}

sfh::ObjcClass bundle_meta() {
    return pointer_at<sfh::ObjcClass>(bundle_meta_value);
}

sfh::ObjcClass string_class() {
    return pointer_at<sfh::ObjcClass>(string_class_value);
}

sfh::ObjcClass string_meta() {
    return pointer_at<sfh::ObjcClass>(string_meta_value);
}

sfh::ObjcClass data_class() {
    return pointer_at<sfh::ObjcClass>(data_class_value);
}

sfh::ObjcClass data_meta() {
    return pointer_at<sfh::ObjcClass>(data_meta_value);
}

sfh::Selector resource_selector() {
    return pointer_at<sfh::Selector>(resource_selector_value);
}

sfh::Selector utf8_selector() {
    return pointer_at<sfh::Selector>(utf8_selector_value);
}

sfh::Selector data_selector() {
    return pointer_at<sfh::Selector>(data_selector_value);
}

sfh::ObjcId resource_name_object() {
    return pointer_at<sfh::ObjcId>(resource_name_value);
}

sfh::ObjcId resource_type_object() {
    return pointer_at<sfh::ObjcId>(resource_type_value);
}

sfh::ObjcMethod method_at(std::size_t index) {
    return pointer_at<sfh::ObjcMethod>(method_base_value + index);
}

std::size_t method_index(sfh::ObjcMethod method) {
    return reinterpret_cast<uintptr_t>(method) - method_base_value;
}

sfh::ObjcId original_resource(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId) {
    ++original_calls;
    if (observed_locale_container) {
        sfh::PakLookupScope::record_current("Sorcery1.inkcontent", observed_locale_container);
    }
    if (block_original) {
        SetEvent(original_entered);
        WaitForSingleObject(original_release, INFINITE);
    }
    return pointer_at<sfh::ObjcId>(original_result_value);
}

sfh::ObjcId instance_resource(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId) {
    ++instance_calls;
    return pointer_at<sfh::ObjcId>(instance_result_value);
}

sfh::ObjcId stale_resource(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId) {
    ++stale_calls;
    return nullptr;
}

const char* utf8_string(sfh::ObjcId self, sfh::Selector) {
    ++utf8_calls;
    if (self == resource_name_object()) {
        if (throw_name_utf8) throw std::runtime_error("UTF8String failed");
        return fail_name_utf8 ? nullptr : resource_name_utf8;
    }
    if (self == resource_type_object()) {
        return fail_type_utf8 ? nullptr : resource_type_utf8;
    }
    return nullptr;
}

sfh::ObjcId data_with_bytes(sfh::ObjcId, sfh::Selector, const void* bytes, uint32_t size) {
    ++data_calls;
    if (throw_data) throw std::runtime_error("NSData failed");
    if (fail_data) return nullptr;
    const auto* begin = static_cast<const std::byte*>(bytes);
    copied_data.assign(begin, begin + size);
    return pointer_at<sfh::ObjcId>(data_result_value);
}

sfh::ObjcClass fake_get_class(const char* name) {
    if (std::string_view{name} == "AP_Application") return nullptr;
    if (std::string_view{name} == "AP_Bundle") return bundle_class();
    if (std::string_view{name} == "NSString") return string_class();
    if (std::string_view{name} == "NSData") return data_class();
    return nullptr;
}

sfh::Selector fake_selector(const char* name) {
    if (std::string_view{name} == "dataForResource:ofType:") return resource_selector();
    if (std::string_view{name} == "UTF8String") return utf8_selector();
    if (std::string_view{name} == "dataWithBytes:length:") return data_selector();
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (object == reinterpret_cast<sfh::ObjcId>(bundle_class())) return bundle_meta();
    if (object == reinterpret_cast<sfh::ObjcId>(string_class())) return string_meta();
    if (object == reinterpret_cast<sfh::ObjcId>(data_class())) return data_meta();
    if (object == resource_name_object() || object == resource_type_object()) return string_class();
    return nullptr;
}

sfh::ObjcMethod fake_get_instance_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (selector == resource_selector()) {
        if (cls == bundle_meta()) return method_at(1);
    }
    if (cls == string_class() && selector == utf8_selector()) return method_at(2);
    if (cls == data_meta() && selector == data_selector()) return method_at(3);
    return nullptr;
}

const char* fake_get_encoding(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    return index < method_encodings.size() ? method_encodings[index] : nullptr;
}

sfh::Imp fake_get_implementation(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    if (index == 1 && stale_pre_read) return as_imp(&stale_resource);
    return index < method_imps.size() ? method_imps[index] : nullptr;
}

DWORD WINAPI activation_entry(void* replacement_value) {
    SetEvent(activation_started);
    const auto replacement = std::bit_cast<ResourceFn>(static_cast<sfh::Imp>(replacement_value));
    activation_result = replacement(reinterpret_cast<sfh::ObjcId>(bundle_class()),
                                    resource_selector(), resource_name_object(),
                                    resource_type_object());
    SetEvent(activation_done);
    return 0;
}

sfh::Imp fake_set_implementation(sfh::ObjcMethod method, sfh::Imp replacement) {
    ++setter_calls;
    const auto index = method_index(method);
    if (index >= method_imps.size()) return nullptr;
    if (fail_set && index == 1) return nullptr;
    const auto displaced = method_imps[index];
    method_imps[index] = replacement;
    if (index == 1 && activate_during_setter) {
        activation_thread = CreateThread(nullptr, 0, &activation_entry,
                                         reinterpret_cast<void*>(replacement), 0, nullptr);
        if (activation_thread) {
            WaitForSingleObject(activation_started, INFINITE);
            activation_returned_inside_setter =
                WaitForSingleObject(activation_done, 25) == WAIT_OBJECT_0;
        }
    }
    return displaced;
}

sfh::Imp fake_lookup(sfh::ObjcId receiver, sfh::Selector selector) {
    if (selector == utf8_selector() &&
        (receiver == resource_name_object() || receiver == resource_type_object())) {
        return method_imps[2];
    }
    if (selector == data_selector() &&
        receiver == reinterpret_cast<sfh::ObjcId>(data_class())) {
        return method_imps[3];
    }
    return nullptr;
}

sfh::ResourceBytes fake_loader(const void* context, std::string_view resource,
                               std::string_view type) noexcept {
    auto& loader = *static_cast<LoaderContext*>(const_cast<void*>(context));
    ++loader.calls;
    if (loader.reenter) {
        loader.reenter = false;
        const auto replacement = std::bit_cast<ResourceFn>(method_imps[1]);
        loader.inner_result = replacement(reinterpret_cast<sfh::ObjcId>(bundle_class()),
                                          resource_selector(), resource_name_object(),
                                          resource_type_object());
    }
    if (resource != "zh_Baskerville" || type != "ktx") return {};
    if (loader.outcome == LoaderOutcome::empty) {
        return {std::make_shared<std::vector<std::byte>>()};
    }
    if (loader.outcome != LoaderOutcome::success) return {};
    return {loader.bytes};
}

sfh::ResourceBytes fake_spellbook_loader(const void* context, std::string_view resource) noexcept {
    auto& loader = *static_cast<SpellbookLoaderContext*>(const_cast<void*>(context));
    ++loader.calls;
    return resource == "spellbook-01-left" ? sfh::ResourceBytes{loader.bytes} : sfh::ResourceBytes{};
}

sfh::ResourceBytes fake_locale_loader(const void* context, std::string_view resource,
                                      std::string_view type, sfh::LocaleMode mode,
                                      std::string_view container_directory) noexcept {
    auto& loader = *static_cast<LocaleLoaderContext*>(const_cast<void*>(context));
    ++loader.calls;
    return resource == "Sorcery1" && type == "inkcontent" && mode == sfh::LocaleMode::zh &&
            container_directory == "common"
        ? sfh::ResourceBytes{loader.bytes} : sfh::ResourceBytes{};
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

void close_handle(HANDLE& handle) {
    if (handle) {
        CloseHandle(handle);
        handle = nullptr;
    }
}

void reset_fake() {
    if (activation_thread) {
        WaitForSingleObject(activation_thread, INFINITE);
        close_handle(activation_thread);
    }
    close_handle(activation_started);
    close_handle(activation_done);
    close_handle(original_entered);
    close_handle(original_release);
    activation_started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    activation_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    original_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    original_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SFH_REQUIRE(activation_started && activation_done && original_entered && original_release);

    method_imps = {as_imp(&instance_resource), as_imp(&original_resource),
                   as_imp(&utf8_string), as_imp(&data_with_bytes)};
    method_encodings = {"@16@0:4@8@12", "@16@0:4@8@12", "r*8@0:4",
                        "@16@0:4r^v8I12"};
    original_calls = 0;
    instance_calls = 0;
    stale_calls = 0;
    utf8_calls = 0;
    data_calls = 0;
    setter_calls = 0;
    stale_pre_read = false;
    activate_during_setter = false;
    activation_returned_inside_setter = false;
    fail_set = false;
    fail_name_utf8 = false;
    fail_type_utf8 = false;
    throw_name_utf8 = false;
    fail_data = false;
    throw_data = false;
    block_original = false;
    observed_locale_container = nullptr;
    resource_name_utf8 = "zh_Baskerville";
    resource_type_utf8 = "ktx";
    copied_data.clear();
    activation_result = nullptr;
}

sfh::ObjcId invoke_class_resource(sfh::ObjcId resource_name = resource_name_object(),
                                  sfh::ObjcId resource_type = resource_type_object()) {
    const auto method = std::bit_cast<ResourceFn>(method_imps[1]);
    return method(reinterpret_cast<sfh::ObjcId>(bundle_class()), resource_selector(),
                  resource_name, resource_type);
}

void retire(sfh::ResourceHookState& hooks, sfh::HookTransaction& transaction,
            sfh::HookGate& gate) {
    gate.disable();
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
}

DWORD WINAPI invoke_resource_entry(void*) {
    invoke_class_resource();
    return 0;
}

bool enter_isolated_resource_case(const wchar_t* case_name, const wchar_t* filter) {
    std::array<wchar_t, 128> selected{};
    const auto selected_length = GetEnvironmentVariableW(
        L"SFH_TASK8_RESOURCE_CASE", selected.data(), static_cast<DWORD>(selected.size()));
    if (selected_length != 0) {
        SFH_REQUIRE(selected_length < selected.size());
        return std::wstring_view{selected.data(), selected_length} == case_name;
    }

    std::array<wchar_t, MAX_PATH> executable{};
    const auto executable_length = GetModuleFileNameW(
        nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    SFH_REQUIRE(executable_length != 0 && executable_length < executable.size());
    std::wstring command = L"\"" + std::wstring(executable.data(), executable_length) +
        L"\" --filter " + filter;
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_TASK8_RESOURCE_CASE", case_name) != 0);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"SFH_TASK8_RESOURCE_CASE", nullptr);
    SFH_REQUIRE(created != 0);
    SFH_REQUIRE(WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0);
    DWORD exit_code = 1;
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code) != 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    SFH_REQUIRE(exit_code == 0);
    return false;
}

}

SFH_TEST(resource_hook_atlas_loader_preserves_store_exact_and_bounded_reads) {
    TempDirectory temp;
    std::error_code error;
    SFH_REQUIRE(std::filesystem::create_directories(temp.path() / L"mods" / L"fonts", error));
    SFH_REQUIRE(!error);
    write_file(temp.path() / L"mods" / L"SorceryFontHook.ini",
               "[general]\nfont_root=mods/fonts\nmax_resource_bytes=1024\n"
               "[fonts]\nBaskerville=zh_Baskerville\n");
    const auto atlas_path = temp.path() / L"mods" / L"fonts" / L"zh_Baskerville.ktx";
    write_file(atlas_path, "atlas");
    const auto loaded = sfh::load_config(temp.path());
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const sfh::ExternalResourceStore store(*loaded.config);
    const auto loader = sfh::make_atlas_loader(store);
    SFH_REQUIRE(loader.context == &store);
    SFH_REQUIRE(loader.load_atlas != nullptr);
    const auto exact = loader.load_atlas(loader.context, "zh_Baskerville", "ktx");
    SFH_REQUIRE(exact.bytes != nullptr);
    SFH_REQUIRE(exact.bytes->size() == 5);
    SFH_REQUIRE(!loader.load_atlas(loader.context, "Baskerville", "ktx").bytes);
    SFH_REQUIRE(!loader.load_atlas(loader.context, "zh_Baskerville", "png").bytes);

    write_file(atlas_path, "");
    SFH_REQUIRE(!loader.load_atlas(loader.context, "zh_Baskerville", "ktx").bytes);
    write_file(atlas_path, std::string(1025, 'x'));
    SFH_REQUIRE(!loader.load_atlas(loader.context, "zh_Baskerville", "ktx").bytes);
}

SFH_TEST(resource_hook_ui_textures_follow_locale_without_shadowing_fonts_or_spellbook) {
    reset_fake();
    TempDirectory temp;
    const auto mods = temp.path() / L"mods";
    const auto textures = mods / L"textures" / L"zh";
    SFH_REQUIRE(std::filesystem::create_directories(textures));
    SFH_REQUIRE(std::filesystem::create_directory(mods / L"fonts"));
    write_file(mods / L"SorceryFontHook.ini",
               "[general]\nfont_root=mods/fonts\nui_textures_root=mods/textures/zh\n"
               "max_resource_bytes=1024\n[fonts]\nBaskerville=zh_Baskerville\n");

    constexpr std::string_view rgba_png_header{
        "\x89PNG\r\n\x1a\n\0\0\0\x0d" "IHDR\0\0\0\x01\0\0\0\x01\x08\x06\0\0\0"
        "\x1f\x15\xc4\x89", 33};
    std::string ktx{"\xABKTX 11\xBB\r\n\x1A\n\x01\x02\x03\x04"};
    ktx.resize(64, '\0');
    write_file(textures / L"title.png", rgba_png_header);
    write_file(textures / L"title.ktx", ktx);
    write_file(textures / L"settings.ktx", ktx);
    write_file(textures / L"bad.png", "broken PNG");
    write_file(textures / L"bad-ktx.ktx", std::string(64, 'x'));
    write_file(textures / L"too-large.ktx", ktx + std::string(1024, 'x'));
    write_file(textures / L"Baskerville.ktx", ktx);
    write_file(textures / L"zh_Baskerville.ktx", ktx);
    write_file(textures / L"spellbook-01-left.ktx", ktx);
    write_file(textures / L"spellbook-01-custom.ktx", ktx);
    write_file(textures.parent_path() / L"title.ktx", ktx);

    const auto loaded = sfh::load_config(temp.path());
    SFH_REQUIRE(loaded.config.has_value());
    const sfh::ExternalResourceStore store(*loaded.config);
    for (const auto* invalid : {"../title", "..\\title", "bad", "bad-ktx", "too-large",
                                "Baskerville", "zh_baskerville", "spellbook-01-custom"}) {
        SFH_REQUIRE(!store.load_ui_texture(invalid, "ktx", sfh::LocaleMode::zh).bytes);
    }

    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext atlas_loader;
    SpellbookLoaderContext spellbook_loader;
    sfh::LocaleState locale_state({});
    sfh::ResourceHookState hooks(api, {&atlas_loader, &fake_loader},
        {&spellbook_loader, &fake_spellbook_loader}, {}, &locale_state, nullptr,
        sfh::make_ui_texture_loader(store));
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    const auto data_result = pointer_at<sfh::ObjcId>(data_result_value);
    const auto original_result = pointer_at<sfh::ObjcId>(original_result_value);
    const auto received = [] {
        return std::string_view(reinterpret_cast<const char*>(copied_data.data()), copied_data.size());
    };

    resource_name_utf8 = "title";
    SFH_REQUIRE(invoke_class_resource() == data_result);
    SFH_REQUIRE(received() == rgba_png_header);
    resource_name_utf8 = "title.png";
    SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) == data_result);
    SFH_REQUIRE(received() == rgba_png_header);
    resource_name_utf8 = "settings";
    SFH_REQUIRE(invoke_class_resource() == data_result);
    SFH_REQUIRE(received() == ktx);

    resource_name_utf8 = "bad";
    SFH_REQUIRE(invoke_class_resource() == original_result);
    resource_name_utf8 = "title";
    locale_state.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(invoke_class_resource() == original_result);
    resource_name_utf8 = "title.png";
    SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) == original_result);

    locale_state.set_mode(sfh::LocaleMode::zh);
    resource_name_utf8 = "zh_Baskerville";
    SFH_REQUIRE(invoke_class_resource() == data_result);
    SFH_REQUIRE(copied_data == *atlas_loader.bytes);
    resource_name_utf8 = "spellbook-01-left.ktx";
    SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) == data_result);
    SFH_REQUIRE(copied_data == *spellbook_loader.bytes);

    retire(hooks, transaction, gate);
}

SFH_TEST(resource_hook_prepare_validates_resource_and_object_helper_encodings) {
    for (const auto invalid_index : {1u, 2u, 3u}) {
        reset_fake();
        method_encodings[invalid_index] = "invalid";
        auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        LoaderContext loader;
        sfh::ResourceHookState hooks(api, {&loader, &fake_loader});
        SFH_REQUIRE(!hooks.prepare(bridge, gate));
        SFH_REQUIRE(setter_calls == 0);
    }
}

SFH_TEST(resource_hook_stages_only_metaclass_and_publishes_before_setter_activation) {
    if (!enter_isolated_resource_case(
            L"staging", L"resource_hook_stages_only_metaclass_and_publishes")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext loader;
    sfh::ResourceHookState hooks(api, {&loader, &fake_loader});
    SFH_REQUIRE(hooks.prepare(bridge, gate));

    stale_pre_read = true;
    activate_during_setter = true;
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    SFH_REQUIRE(WaitForSingleObject(activation_done, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(!activation_returned_inside_setter);
    SFH_REQUIRE(activation_result == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == 1);
    SFH_REQUIRE(stale_calls == 0);
    SFH_REQUIRE(method_imps[0] == as_imp(&instance_resource));
    SFH_REQUIRE(method_imps[1] != as_imp(&original_resource));

    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == 2);
    SFH_REQUIRE(loader.calls == 0);
    SFH_REQUIRE(utf8_calls == 0);
    SFH_REQUIRE(data_calls == 0);

    retire(hooks, transaction, gate);
    SFH_REQUIRE(method_imps[0] == as_imp(&instance_resource));
    SFH_REQUIRE(method_imps[1] == as_imp(&original_resource));
    SFH_REQUIRE(std::bit_cast<ResourceFn>(method_imps[0])(
                    reinterpret_cast<sfh::ObjcId>(bundle_class()), resource_selector(),
                    resource_name_object(), resource_type_object()) ==
                pointer_at<sfh::ObjcId>(instance_result_value));
    SFH_REQUIRE(instance_calls == 1);
}

SFH_TEST(resource_hook_success_and_all_failures_delegate_with_exact_counts) {
    if (!enter_isolated_resource_case(
            L"success", L"resource_hook_success_and_all_failures")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext loader;
    sfh::ResourceHookState hooks(api, {&loader, &fake_loader});
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(data_result_value));
    SFH_REQUIRE(loader.calls == 1);
    SFH_REQUIRE(original_calls == 0);
    SFH_REQUIRE(utf8_calls == 2);
    SFH_REQUIRE(data_calls == 1);
    SFH_REQUIRE(copied_data == *loader.bytes);

    resource_name_utf8 = "zh_Baskerville.ktx";
    {
        const auto original_before = original_calls;
        const auto loader_before = loader.calls;
        const auto utf8_before = utf8_calls;
        const auto data_before = data_calls;
        SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) ==
                    pointer_at<sfh::ObjcId>(data_result_value));
        SFH_REQUIRE(original_calls == original_before);
        SFH_REQUIRE(loader.calls == loader_before + 1);
        SFH_REQUIRE(utf8_calls == utf8_before + 1);
        SFH_REQUIRE(data_calls == data_before + 1);
    }

    for (const auto* name : {"zh_Baskerville", "zh_Baskerville.png",
                             "zh_Baskerville.KTX", "zh_Baskerville.ktx.bak", ".ktx", ""}) {
        resource_name_utf8 = name;
        const auto original_before = original_calls;
        const auto loader_before = loader.calls;
        const auto data_before = data_calls;
        SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) ==
                    pointer_at<sfh::ObjcId>(original_result_value));
        SFH_REQUIRE(original_calls == original_before + 1);
        SFH_REQUIRE(loader.calls == loader_before);
        SFH_REQUIRE(data_calls == data_before);
    }
    {
        const auto original_before = original_calls;
        const auto loader_before = loader.calls;
        const auto utf8_before = utf8_calls;
        SFH_REQUIRE(invoke_class_resource(nullptr, nullptr) ==
                    pointer_at<sfh::ObjcId>(original_result_value));
        SFH_REQUIRE(original_calls == original_before + 1);
        SFH_REQUIRE(loader.calls == loader_before);
        SFH_REQUIRE(utf8_calls == utf8_before);
    }

    const std::array variants{
        std::pair{"Baskerville", "ktx"},
        std::pair{"zh_Baskerville.ktx", "ktx"},
        std::pair{"zh_Baskerville", "png"},
        std::pair{"prefix_zh_Baskerville", "ktx"},
        std::pair{"zh_Baskerville_suffix", "ktx"},
    };
    for (const auto& [name, type] : variants) {
        resource_name_utf8 = name;
        resource_type_utf8 = type;
        const auto original_before = original_calls;
        const auto data_before = data_calls;
        SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
        SFH_REQUIRE(original_calls == original_before + 1);
        SFH_REQUIRE(data_calls == data_before);
    }

    resource_name_utf8 = "zh_Baskerville";
    resource_type_utf8 = "ktx";
    for (const auto outcome : {LoaderOutcome::missing, LoaderOutcome::empty,
                               LoaderOutcome::oversized_rejected}) {
        loader.outcome = outcome;
        const auto original_before = original_calls;
        const auto data_before = data_calls;
        SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
        SFH_REQUIRE(original_calls == original_before + 1);
        SFH_REQUIRE(data_calls == data_before);
    }

    loader.outcome = LoaderOutcome::success;
    fail_name_utf8 = true;
    auto original_before = original_calls;
    auto loader_before = loader.calls;
    auto data_before = data_calls;
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == original_before + 1);
    SFH_REQUIRE(loader.calls == loader_before);
    SFH_REQUIRE(data_calls == data_before);
    fail_name_utf8 = false;

    fail_type_utf8 = true;
    original_before = original_calls;
    loader_before = loader.calls;
    data_before = data_calls;
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == original_before + 1);
    SFH_REQUIRE(loader.calls == loader_before);
    SFH_REQUIRE(data_calls == data_before);
    fail_type_utf8 = false;

    throw_name_utf8 = true;
    original_before = original_calls;
    loader_before = loader.calls;
    data_before = data_calls;
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == original_before + 1);
    SFH_REQUIRE(loader.calls == loader_before);
    SFH_REQUIRE(data_calls == data_before);
    throw_name_utf8 = false;

    fail_data = true;
    original_before = original_calls;
    loader_before = loader.calls;
    data_before = data_calls;
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == original_before + 1);
    SFH_REQUIRE(loader.calls == loader_before + 1);
    SFH_REQUIRE(data_calls == data_before + 1);
    fail_data = false;

    throw_data = true;
    original_before = original_calls;
    loader_before = loader.calls;
    data_before = data_calls;
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == original_before + 1);
    SFH_REQUIRE(loader.calls == loader_before + 1);
    SFH_REQUIRE(data_calls == data_before + 1);
    throw_data = false;

    retire(hooks, transaction, gate);
}

SFH_TEST(resource_hook_failed_stage_can_be_retired_and_prepared_again) {
    if (!enter_isolated_resource_case(
            L"stage_failure_retry", L"resource_hook_failed_stage_can_be_retired_and_prepared_again")) {
        return;
    }
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext loader;
    sfh::ResourceHookState first(api, {&loader, &fake_loader});
    SFH_REQUIRE(first.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    fail_set = true;
    SFH_REQUIRE(!first.stage(transaction));
    fail_set = false;
    retire(first, transaction, gate);

    sfh::ResourceHookState retry(api, {&loader, &fake_loader});
    SFH_REQUIRE(retry.prepare(bridge, gate));
}

SFH_TEST(resource_hook_locale_store_allows_only_json_and_inkcontent) {
    TempDirectory temp;
    std::error_code error;
    SFH_REQUIRE(std::filesystem::create_directories(temp.path() / L"mods" / L"fonts", error));
    SFH_REQUIRE(!error);
    SFH_REQUIRE(std::filesystem::create_directories(
        temp.path() / L"mods" / L"locales" / L"zh" / L"common", error));
    SFH_REQUIRE(!error);
    write_file(temp.path() / L"mods" / L"SorceryFontHook.ini",
               "[general]\nfont_root=mods/fonts\nlocale_root=mods/locales\n"
               "max_resource_bytes=1024\n[fonts]\nBaskerville=zh_Baskerville\n");
    write_file(temp.path() / L"mods" / L"locales" / L"zh" / L"common" / L"Sorcery1.inkcontent",
               "story");
    const auto loaded = sfh::load_config(temp.path());
    SFH_REQUIRE(loaded.config.has_value());
    const sfh::ExternalResourceStore store(*loaded.config);

    const auto story = store.load_locale_json("Sorcery1", "inkcontent", sfh::LocaleMode::zh,
                                              "common");
    SFH_REQUIRE(story.bytes != nullptr);
    SFH_REQUIRE(story.bytes->size() == 5);
    SFH_REQUIRE(!store.load_locale_json("Sorcery1", "bin", sfh::LocaleMode::zh, "common").bytes);
    SFH_REQUIRE(!store.load_locale_json("Sorcery1", "inkcontent", sfh::LocaleMode::zh,
                                        "unknown").bytes);
}

SFH_TEST(resource_hook_normalizes_split_and_suffixed_locale_requests) {
    const auto split = sfh::normalize_locale_resource_request("Sorcery1", "inkcontent");
    SFH_REQUIRE(split.has_value());
    SFH_REQUIRE(split->resource == "Sorcery1");
    SFH_REQUIRE(split->type == "inkcontent");
    SFH_REQUIRE(split->canonical_resource == "Sorcery1.inkcontent");

    const auto suffixed_nil = sfh::normalize_locale_resource_request(
        "Sorcery1.inkcontent", std::nullopt);
    SFH_REQUIRE(suffixed_nil.has_value());
    SFH_REQUIRE(suffixed_nil->resource == "Sorcery1");
    SFH_REQUIRE(suffixed_nil->type == "inkcontent");
    SFH_REQUIRE(suffixed_nil->canonical_resource == "Sorcery1.inkcontent");

    const auto suffixed_explicit = sfh::normalize_locale_resource_request(
        "Sorcery1.inkcontent", "inkcontent");
    SFH_REQUIRE(suffixed_explicit.has_value());
    SFH_REQUIRE(suffixed_explicit->resource == "Sorcery1");
    SFH_REQUIRE(suffixed_explicit->type == "inkcontent");
    SFH_REQUIRE(suffixed_explicit->canonical_resource == "Sorcery1.inkcontent");

    SFH_REQUIRE(!sfh::normalize_locale_resource_request("zh_Baskerville", "ktx").has_value());
    SFH_REQUIRE(!sfh::normalize_locale_resource_request("Sorcery1.json", "inkcontent").has_value());
}

SFH_TEST(resource_hook_nil_type_spellbook_pages_use_independent_loader_and_preserve_font_fallback) {
    if (!enter_isolated_resource_case(
            L"spellbook", L"resource_hook_nil_type_spellbook_pages")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext atlas_loader;
    SpellbookLoaderContext spellbook_loader;
    sfh::ResourceHookState hooks(
        api, {&atlas_loader, &fake_loader}, {&spellbook_loader, &fake_spellbook_loader});
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    resource_name_utf8 = "spellbook-01-left.ktx";
    SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) ==
                pointer_at<sfh::ObjcId>(data_result_value));
    SFH_REQUIRE(spellbook_loader.calls == 1);
    SFH_REQUIRE(atlas_loader.calls == 0);
    SFH_REQUIRE(original_calls == 0);
    SFH_REQUIRE(copied_data == *spellbook_loader.bytes);

    SFH_REQUIRE(invoke_class_resource(resource_name_object(), resource_type_object()) ==
                pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(spellbook_loader.calls == 1);
    SFH_REQUIRE(atlas_loader.calls == 1);
    SFH_REQUIRE(original_calls == 1);

    resource_name_utf8 = "spellbook-01-right.ktx";
    SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) ==
                pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(spellbook_loader.calls == 2);
    SFH_REQUIRE(atlas_loader.calls == 2);
    SFH_REQUIRE(original_calls == 2);

    resource_name_utf8 = "zh_Baskerville.ktx";
    SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) ==
                pointer_at<sfh::ObjcId>(data_result_value));
    SFH_REQUIRE(spellbook_loader.calls == 3);
    SFH_REQUIRE(atlas_loader.calls == 3);
    SFH_REQUIRE(original_calls == 2);
    SFH_REQUIRE(copied_data == *atlas_loader.bytes);

    retire(hooks, transaction, gate);
}

SFH_TEST(resource_hook_locale_loader_delegates_when_no_pak_container_is_observed) {
    if (!enter_isolated_resource_case(
            L"locale_inkcontent", L"resource_hook_locale_loader_delegates_when_no_pak_container_is_observed")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext atlas_loader;
    LocaleLoaderContext locale_loader;
    sfh::LocaleState locale_state({});
    sfh::ResourceHookState hooks(
        api, {&atlas_loader, &fake_loader}, {}, {&locale_loader, &fake_locale_loader}, &locale_state);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    resource_name_utf8 = "Sorcery1";
    resource_type_utf8 = "inkcontent";
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(locale_loader.calls == 0);
    SFH_REQUIRE(original_calls == 1);
    SFH_REQUIRE(data_calls == 0);

    resource_type_utf8 = "bin";
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(locale_loader.calls == 0);
    SFH_REQUIRE(original_calls == 2);

    retire(hooks, transaction, gate);
}

SFH_TEST(resource_hook_locale_loader_replaces_only_after_matching_pak_container_is_observed) {
    if (!enter_isolated_resource_case(
            L"locale_container", L"resource_hook_locale_loader_replaces_only_after_matching_pak_container_is_observed")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext atlas_loader;
    LocaleLoaderContext locale_loader;
    sfh::LocaleState locale_state({});
    sfh::ResourceHookState hooks(
        api, {&atlas_loader, &fake_loader}, {}, {&locale_loader, &fake_locale_loader}, &locale_state);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    resource_name_utf8 = "Sorcery1";
    resource_type_utf8 = "inkcontent";
    observed_locale_container = "common";
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(data_result_value));
    SFH_REQUIRE(original_calls == 1);
    SFH_REQUIRE(locale_loader.calls == 1);
    SFH_REQUIRE(data_calls == 1);
    SFH_REQUIRE(copied_data == *locale_loader.bytes);

    retire(hooks, transaction, gate);
}

SFH_TEST(resource_hook_locale_loader_accepts_suffixed_nil_type_request) {
    if (!enter_isolated_resource_case(
            L"locale_suffixed_nil", L"resource_hook_locale_loader_accepts_suffixed_nil_type_request")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext atlas_loader;
    LocaleLoaderContext locale_loader;
    sfh::LocaleState locale_state({});
    sfh::ResourceHookState hooks(
        api, {&atlas_loader, &fake_loader}, {}, {&locale_loader, &fake_locale_loader}, &locale_state);
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    resource_name_utf8 = "Sorcery1.inkcontent";
    observed_locale_container = "common";
    SFH_REQUIRE(invoke_class_resource(resource_name_object(), nullptr) ==
                pointer_at<sfh::ObjcId>(data_result_value));
    SFH_REQUIRE(original_calls == 1);
    SFH_REQUIRE(locale_loader.calls == 1);
    SFH_REQUIRE(data_calls == 1);

    retire(hooks, transaction, gate);
}

SFH_TEST(resource_hook_recursive_loader_delegates_inner_and_restores_tls) {
    if (!enter_isolated_resource_case(
            L"recursion", L"resource_hook_recursive_loader")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext loader;
    loader.reenter = true;
    sfh::ResourceHookState hooks(api, {&loader, &fake_loader});
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();

    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(data_result_value));
    SFH_REQUIRE(loader.calls == 1);
    SFH_REQUIRE(loader.inner_result == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == 1);
    SFH_REQUIRE(utf8_calls == 2);
    SFH_REQUIRE(data_calls == 1);

    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(data_result_value));
    SFH_REQUIRE(loader.calls == 2);
    SFH_REQUIRE(original_calls == 1);
    SFH_REQUIRE(utf8_calls == 4);
    SFH_REQUIRE(data_calls == 2);

    retire(hooks, transaction, gate);
}

SFH_TEST(resource_hook_committed_rollback_waits_idle_before_retirement) {
    if (!enter_isolated_resource_case(
            L"rollback", L"resource_hook_committed_rollback")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext loader;
    sfh::ResourceHookState hooks(api, {&loader, &fake_loader});
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    gate.enable();
    gate.disable();

    block_original = true;
    HANDLE callback_thread = CreateThread(nullptr, 0, &invoke_resource_entry, nullptr, 0, nullptr);
    SFH_REQUIRE(callback_thread != nullptr);
    SFH_REQUIRE(WaitForSingleObject(original_entered, 1000) == WAIT_OBJECT_0);
    transaction.rollback();
    SFH_REQUIRE(!gate.wait_idle(0));
    SFH_REQUIRE(SetEvent(original_release) != FALSE);
    SFH_REQUIRE(WaitForSingleObject(callback_thread, 1000) == WAIT_OBJECT_0);
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();
    SFH_REQUIRE(CloseHandle(callback_thread) != FALSE);

    block_original = false;
    SFH_REQUIRE(method_imps[1] == as_imp(&original_resource));
    SFH_REQUIRE(invoke_class_resource() == pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == 2);
    SFH_REQUIRE(loader.calls == 0);
    SFH_REQUIRE(data_calls == 0);
}

SFH_TEST(resource_hook_captured_replacement_delegates_after_retirement) {
    if (!enter_isolated_resource_case(
            L"stale", L"resource_hook_captured_replacement")) return;
    reset_fake();
    auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    LoaderContext loader;
    sfh::ResourceHookState hooks(api, {&loader, &fake_loader});
    SFH_REQUIRE(hooks.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hooks.stage(transaction));
    transaction.commit();
    const auto captured_replacement = std::bit_cast<ResourceFn>(method_imps[1]);

    gate.disable();
    transaction.rollback();
    SFH_REQUIRE(gate.wait_idle(1000));
    hooks.retire_after_rollback();

    SFH_REQUIRE(captured_replacement(reinterpret_cast<sfh::ObjcId>(bundle_class()),
                                     resource_selector(), resource_name_object(),
                                     resource_type_object()) ==
                pointer_at<sfh::ObjcId>(original_result_value));
    SFH_REQUIRE(original_calls == 1);
    SFH_REQUIRE(loader.calls == 0);
    SFH_REQUIRE(utf8_calls == 0);
    SFH_REQUIRE(data_calls == 0);
}
