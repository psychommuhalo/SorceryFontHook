#include "../src/pak_route_hook.h"
#include "sfh/ui_text_hook.h"
#include "../tools/manager_pack_import.h"
#include "native_test_paths.h"
#include "sfh/install_manifest.h"
#include "sfh/native_archive_io.h"
#include "test_framework.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

template <typename Pointer>
Pointer pointer_at(uintptr_t value) {
    return reinterpret_cast<Pointer>(value);
}

template <typename Function>
sfh::Imp as_imp(Function function) {
    static_assert(sizeof(Function) == sizeof(sfh::Imp));
    return std::bit_cast<sfh::Imp>(function);
}

using ObjectFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
using NoArgObjectFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector);
using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);

constexpr uintptr_t pak_class_value = 10;
constexpr uintptr_t pak_meta_value = 11;
constexpr uintptr_t search_class_value = 12;
constexpr uintptr_t search_meta_value = 13;
constexpr uintptr_t item_class_value = 14;
constexpr uintptr_t string_class_value = 15;
constexpr uintptr_t data_class_value = 16;
constexpr uintptr_t data_meta_value = 17;
constexpr uintptr_t factory_selector_value = 20;
constexpr uintptr_t item_selector_value = 21;
constexpr uintptr_t dealloc_selector_value = 22;
constexpr uintptr_t utf8_selector_value = 23;
constexpr uintptr_t data_selector_value = 24;
constexpr uintptr_t data_with_bytes_selector_value = 25;
constexpr uintptr_t no_copy_selector_value = 26;
constexpr uintptr_t retain_selector_value = 27;
constexpr uintptr_t release_selector_value = 28;
constexpr uintptr_t file_value = 30;
constexpr uintptr_t resource_value = 31;
constexpr uintptr_t pak_value = 32;
constexpr uintptr_t item_value = 33;
constexpr uintptr_t unknown_pak_value = 34;
constexpr uintptr_t unknown_item_value = 35;
constexpr uintptr_t name_value = 36;
constexpr uintptr_t original_data_value = 37;
constexpr uintptr_t external_data_value = 38;
constexpr uintptr_t mapped_data_value = 39;
constexpr uintptr_t parent_ivar_value = 40;
constexpr uintptr_t name_ivar_value = 41;
constexpr uintptr_t method_base_value = 100;

std::array<sfh::Imp, 10> method_imps{};
std::array<const char*, 10> method_encodings{};
int factory_calls{};
int item_calls{};
int dealloc_calls{};
int data_calls{};
int locale_load_calls{};
int copied_data_calls{};
int no_copy_calls{};
int retains{};
int releases{};
std::string copied_data;
std::string_view mapped_data;
int setter_calls{};
int failed_setter_calls{};
bool parent_layout_valid{true};
bool name_layout_valid{true};
bool activate_factory_during_setter{};
bool activate_data_during_setter{};
sfh::ObjcId factory_activation_result{};
sfh::ObjcId data_activation_result{};
const char* file_utf8{"C:\\SteamLibrary\\steamapps\\common\\Sorcery!\\COMMON.OBB"};
const char* resource_utf8{"FightScenes/ogre.json"};
const char* name_utf8{"Sorcery1.json"};
sfh::ObjcId factory_result{};
sfh::ObjcId data_result{};
std::string loaded_resource;
std::string loaded_type;
std::string loaded_container;

sfh::ObjcClass pak_class() { return pointer_at<sfh::ObjcClass>(pak_class_value); }
sfh::ObjcClass pak_meta() { return pointer_at<sfh::ObjcClass>(pak_meta_value); }
sfh::ObjcClass search_class() { return pointer_at<sfh::ObjcClass>(search_class_value); }
sfh::ObjcClass search_meta() { return pointer_at<sfh::ObjcClass>(search_meta_value); }
sfh::ObjcClass item_class() { return pointer_at<sfh::ObjcClass>(item_class_value); }
sfh::ObjcClass string_class() { return pointer_at<sfh::ObjcClass>(string_class_value); }
sfh::ObjcClass data_class() { return pointer_at<sfh::ObjcClass>(data_class_value); }
sfh::ObjcClass data_meta() { return pointer_at<sfh::ObjcClass>(data_meta_value); }
sfh::Selector factory_selector() { return pointer_at<sfh::Selector>(factory_selector_value); }
sfh::Selector item_selector() { return pointer_at<sfh::Selector>(item_selector_value); }
sfh::Selector dealloc_selector() { return pointer_at<sfh::Selector>(dealloc_selector_value); }
sfh::Selector utf8_selector() { return pointer_at<sfh::Selector>(utf8_selector_value); }
sfh::Selector data_selector() { return pointer_at<sfh::Selector>(data_selector_value); }
sfh::Selector data_with_bytes_selector() {
    return pointer_at<sfh::Selector>(data_with_bytes_selector_value);
}
sfh::Selector no_copy_selector() { return pointer_at<sfh::Selector>(no_copy_selector_value); }
sfh::Selector retain_selector() { return pointer_at<sfh::Selector>(retain_selector_value); }
sfh::Selector release_selector() { return pointer_at<sfh::Selector>(release_selector_value); }
sfh::ObjcId file_object() { return pointer_at<sfh::ObjcId>(file_value); }
sfh::ObjcId resource_object() { return pointer_at<sfh::ObjcId>(resource_value); }
sfh::ObjcId pak_object() { return pointer_at<sfh::ObjcId>(pak_value); }
sfh::ObjcId item_object() { return pointer_at<sfh::ObjcId>(item_value); }
sfh::ObjcId unknown_pak_object() { return pointer_at<sfh::ObjcId>(unknown_pak_value); }
sfh::ObjcId unknown_item_object() { return pointer_at<sfh::ObjcId>(unknown_item_value); }
sfh::ObjcId name_object() { return pointer_at<sfh::ObjcId>(name_value); }
sfh::ObjcId original_data_object() { return pointer_at<sfh::ObjcId>(original_data_value); }
sfh::ObjcId external_data_object() { return pointer_at<sfh::ObjcId>(external_data_value); }
sfh::ObjcId mapped_data_object() { return pointer_at<sfh::ObjcId>(mapped_data_value); }
sfh::ObjcIvar parent_ivar() { return pointer_at<sfh::ObjcIvar>(parent_ivar_value); }
sfh::ObjcIvar name_ivar() { return pointer_at<sfh::ObjcIvar>(name_ivar_value); }
sfh::ObjcMethod method_at(std::size_t index) {
    return pointer_at<sfh::ObjcMethod>(method_base_value + index);
}
std::size_t method_index(sfh::ObjcMethod method) {
    return reinterpret_cast<uintptr_t>(method) - method_base_value;
}

sfh::ObjcId original_factory(sfh::ObjcId, sfh::Selector, sfh::ObjcId) {
    ++factory_calls;
    return factory_result;
}

sfh::ObjcId original_item(sfh::ObjcId, sfh::Selector, sfh::ObjcId) {
    ++item_calls;
    return item_object();
}

void original_dealloc(sfh::ObjcId, sfh::Selector) {
    ++dealloc_calls;
}

sfh::ObjcId original_data(sfh::ObjcId, sfh::Selector) {
    ++data_calls;
    return data_result;
}

sfh::ObjcId data_with_bytes(sfh::ObjcId, sfh::Selector, const void* bytes, std::uint32_t size) {
    ++copied_data_calls;
    copied_data.assign(static_cast<const char*>(bytes), size);
    return external_data_object();
}

sfh::ObjcId data_with_no_copy(sfh::ObjcId, sfh::Selector, const void* bytes,
                             std::uint32_t size, int free_when_done) {
    SFH_REQUIRE(free_when_done == 0);
    ++no_copy_calls;
    mapped_data = {static_cast<const char*>(bytes), size};
    return mapped_data_object();
}

sfh::ObjcId retain_data(sfh::ObjcId self, sfh::Selector) {
    ++retains;
    return self;
}

void release_data(sfh::ObjcId, sfh::Selector) { ++releases; }

const char* utf8_string(sfh::ObjcId object, sfh::Selector) {
    if (object == file_object()) return file_utf8;
    if (object == resource_object()) return resource_utf8;
    if (object == name_object()) return name_utf8;
    return nullptr;
}

sfh::ResourceBytes load_locale(const void*, std::string_view resource,
                               std::string_view type, sfh::LocaleMode,
                               std::string_view container) noexcept {
    ++locale_load_calls;
    loaded_resource = resource;
    loaded_type = type;
    loaded_container = container;
    auto bytes = std::make_shared<std::vector<std::byte>>();
    bytes->push_back(std::byte{'z'});
    bytes->push_back(std::byte{'h'});
    return {std::move(bytes)};
}

sfh::ObjcClass fake_get_class(const char* name) {
    if (std::string_view{name} == "PAK") return pak_class();
    if (std::string_view{name} == "PAK_Search") return search_class();
    if (std::string_view{name} == "PAK_Item") return item_class();
    if (std::string_view{name} == "NSString") return string_class();
    if (std::string_view{name} == "NSData") return data_class();
    return nullptr;
}

sfh::Selector fake_selector(const char* name) {
    if (std::string_view{name} == "pakWithMemoryMappedFile:") return factory_selector();
    if (std::string_view{name} == "item:") return item_selector();
    if (std::string_view{name} == "dealloc") return dealloc_selector();
    if (std::string_view{name} == "UTF8String") return utf8_selector();
    if (std::string_view{name} == "data") return data_selector();
    if (std::string_view{name} == "dataWithBytes:length:") return data_with_bytes_selector();
    if (std::string_view{name} == "dataWithBytesNoCopy:length:freeWhenDone:") return no_copy_selector();
    if (std::string_view{name} == "retain") return retain_selector();
    if (std::string_view{name} == "release") return release_selector();
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (object == reinterpret_cast<sfh::ObjcId>(pak_class())) return pak_meta();
    if (object == reinterpret_cast<sfh::ObjcId>(search_class())) return search_meta();
    if (object == reinterpret_cast<sfh::ObjcId>(data_class())) return data_meta();
    if (object == external_data_object() || object == mapped_data_object()) return data_class();
    if (object == item_object() || object == unknown_item_object()) return item_class();
    if (object == file_object() || object == resource_object() || object == name_object()) {
        return string_class();
    }
    if (object == pak_object() || object == unknown_pak_object()) return pak_class();
    return nullptr;
}

sfh::ObjcMethod fake_get_instance_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (cls == pak_meta() && selector == factory_selector()) return method_at(1);
    if (cls == search_meta() && selector == item_selector()) return method_at(2);
    if (cls == pak_class() && selector == dealloc_selector()) return method_at(3);
    if (cls == string_class() && selector == utf8_selector()) return method_at(4);
    if (cls == item_class() && selector == data_selector()) return method_at(5);
    if (cls == data_meta() && selector == data_with_bytes_selector()) return method_at(6);
    if (cls == data_meta() && selector == no_copy_selector()) return method_at(7);
    if (cls == data_class() && selector == retain_selector()) return method_at(8);
    if (cls == data_class() && selector == release_selector()) return method_at(9);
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
    if (failed_setter_calls != 0) {
        --failed_setter_calls;
        return nullptr;
    }
    const auto displaced = method_imps[index];
    method_imps[index] = replacement;
    if (activate_factory_during_setter && method == method_at(1)) {
        factory_activation_result = std::bit_cast<ObjectFn>(replacement)(
            reinterpret_cast<sfh::ObjcId>(pak_class()), factory_selector(), file_object());
    }
    if (activate_data_during_setter && method == method_at(5)) {
        data_activation_result = std::bit_cast<NoArgObjectFn>(replacement)(
            item_object(), data_selector());
    }
    return displaced;
}

sfh::ObjcIvar fake_get_ivar(sfh::ObjcClass cls, const char* name) {
    if (cls != item_class()) return nullptr;
    if (std::string_view{name} == "_parent") return parent_ivar();
    if (std::string_view{name} == "_name") return name_ivar();
    return nullptr;
}

std::ptrdiff_t fake_ivar_offset(sfh::ObjcIvar ivar) {
    if (ivar == parent_ivar()) return parent_layout_valid ? 8 : 24;
    if (ivar == name_ivar()) return name_layout_valid ? 12 : 24;
    return 24;
}

std::size_t fake_instance_size(sfh::ObjcClass cls) {
    return cls == item_class() ? 20 : 24;
}

sfh::ObjcId fake_object_get_ivar(sfh::ObjcId object, sfh::ObjcIvar ivar) {
    if (ivar == parent_ivar()) {
        if (object == item_object()) return pak_object();
        if (object == unknown_item_object()) return unknown_pak_object();
    }
    if (ivar == name_ivar() && (object == item_object() || object == unknown_item_object())) {
        return name_object();
    }
    return nullptr;
}

sfh::Imp fake_lookup(sfh::ObjcId receiver, sfh::Selector selector) {
    if (receiver == reinterpret_cast<sfh::ObjcId>(pak_class()) &&
        selector == factory_selector()) return method_imps[1];
    if (receiver == reinterpret_cast<sfh::ObjcId>(search_class()) &&
        selector == item_selector()) return method_imps[2];
    if ((receiver == file_object() || receiver == resource_object()) &&
        selector == utf8_selector()) return method_imps[4];
    if (receiver == name_object() && selector == utf8_selector()) return method_imps[4];
    if ((receiver == item_object() || receiver == unknown_item_object()) &&
        selector == data_selector()) return method_imps[5];
    if (receiver == reinterpret_cast<sfh::ObjcId>(data_class()) &&
        selector == data_with_bytes_selector()) return method_imps[6];
    if (receiver == external_data_object() || receiver == mapped_data_object()) {
        if (selector == retain_selector()) return method_imps[8];
        if (selector == release_selector()) return method_imps[9];
    }
    if ((receiver == pak_object() || receiver == unknown_pak_object()) &&
        selector == dealloc_selector()) return method_imps[3];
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
    api.class_getInstanceVariable = &fake_get_ivar;
    api.ivar_getOffset = &fake_ivar_offset;
    api.object_getIvar = &fake_object_get_ivar;
    api.class_getInstanceSize = &fake_instance_size;
    api.objc_msg_lookup = &fake_lookup;
    return api;
}

void reset_fake() {
    method_imps = {nullptr, as_imp(&original_factory), as_imp(&original_item),
                   as_imp(&original_dealloc), as_imp(&utf8_string),
                   as_imp(&original_data), as_imp(&data_with_bytes),
                   as_imp(&data_with_no_copy), as_imp(&retain_data), as_imp(&release_data)};
    method_encodings = {nullptr, "@12@0:4@8", "@12@0:4@8", "v8@0:4", "r*8@0:4",
                        "@8@0:4", "@16@0:4r^v8I12", "@20@0:4^v8I12i16",
                        "@8@0:4", "Vv8@0:4"};
    factory_calls = item_calls = dealloc_calls = data_calls = locale_load_calls = setter_calls = 0;
    failed_setter_calls = 0;
    copied_data_calls = no_copy_calls = retains = releases = 0;
    copied_data.clear();
    mapped_data = {};
    parent_layout_valid = true;
    name_layout_valid = true;
    activate_factory_during_setter = false;
    activate_data_during_setter = false;
    factory_activation_result = nullptr;
    data_activation_result = nullptr;
    file_utf8 = "C:\\SteamLibrary\\steamapps\\common\\Sorcery!\\COMMON.OBB";
    resource_utf8 = "FightScenes/ogre.json";
    name_utf8 = "Sorcery1.json";
    factory_result = pak_object();
    data_result = original_data_object();
    loaded_resource.clear();
    loaded_type.clear();
    loaded_container.clear();
}

class TempLog {
public:
    TempLog() {
        std::array<wchar_t, MAX_PATH> path{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(path.size()), path.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(path.data(), L"sfh", 0, path.data()) != 0);
        path_ = path.data();
    }

    ~TempLog() {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

struct PakFixtureEntry {
    std::string_view key;
    std::string_view stored;
    std::uint32_t size;
    std::uint32_t codec{};
};

void write_pak(const std::filesystem::path& path, std::initializer_list<PakFixtureEntry> entries) {
    std::string package = "SFHPAK01";
    package.resize(16 + 24 * entries.size());
    const auto write_u32 = [&](std::size_t offset, std::uint32_t value) {
        std::memcpy(package.data() + offset, &value, sizeof(value));
    };
    write_u32(8, static_cast<std::uint32_t>(entries.size()));
    std::size_t row = 16;
    for (const auto& entry : entries) {
        write_u32(row, static_cast<std::uint32_t>(package.size()));
        write_u32(row + 4, static_cast<std::uint32_t>(entry.key.size()));
        package.append(entry.key);
        row += 24;
    }
    package.resize((package.size() + 15) & ~std::size_t{15});
    write_u32(12, static_cast<std::uint32_t>(package.size()));
    row = 16;
    for (const auto& entry : entries) {
        package.resize((package.size() + 15) & ~std::size_t{15});
        write_u32(row + 8, static_cast<std::uint32_t>(package.size()));
        write_u32(row + 12, static_cast<std::uint32_t>(entry.stored.size()));
        write_u32(row + 16, entry.size);
        write_u32(row + 20, entry.codec);
        package.append(entry.stored);
        row += 24;
    }
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(static_cast<bool>(output.write(package.data(), package.size())));
}

sfh::ObjcId invoke_factory() {
    return std::bit_cast<ObjectFn>(method_imps[1])(
        reinterpret_cast<sfh::ObjcId>(pak_class()), factory_selector(), file_object());
}

sfh::ObjcId invoke_item(sfh::ObjcId resource = resource_object()) {
    return std::bit_cast<ObjectFn>(method_imps[2])(
        reinterpret_cast<sfh::ObjcId>(search_class()), item_selector(), resource);
}

void invoke_dealloc() {
    std::bit_cast<DeallocFn>(method_imps[3])(pak_object(), dealloc_selector());
}

sfh::ObjcId invoke_data(sfh::ObjcId item = item_object()) {
    return std::bit_cast<NoArgObjectFn>(method_imps[5])(item, data_selector());
}

bool enter_isolated_case(const wchar_t* case_name, const wchar_t* filter) {
    std::array<wchar_t, 128> selected{};
    const auto selected_length = GetEnvironmentVariableW(
        L"SFH_PAK_ROUTE_CASE", selected.data(), static_cast<DWORD>(selected.size()));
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
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PAK_ROUTE_CASE", case_name) != 0);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"SFH_PAK_ROUTE_CASE", nullptr);
    SFH_REQUIRE(created != 0);
    const auto wait_result = WaitForSingleObject(process.hProcess, 2000);
    if (wait_result != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, INFINITE);
    }
    SFH_REQUIRE(wait_result == WAIT_OBJECT_0);
    DWORD exit_code = 1;
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code) != 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    SFH_REQUIRE(exit_code == 0);
    return false;
}

}

SFH_TEST(pak_route_observer_rejects_invalid_contract_before_mutation) {
    for (const auto invalid_index : {1u, 2u, 3u}) {
        reset_fake();
        if (invalid_index == 3) parent_layout_valid = false;
        else method_encodings[invalid_index] = "invalid";
        const auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::PakRouteObserver observer(api);
        SFH_REQUIRE(!observer.prepare(bridge, gate));
        SFH_REQUIRE(setter_calls == 0);
    }
}

SFH_TEST(pak_route_observer_releases_global_state_after_rollback) {
    if (!enter_isolated_case(
            L"retry", L"pak_route_observer_releases_global_state_after_rollback")) {
        return;
    }
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver first(api);
    SFH_REQUIRE(first.prepare(bridge, gate));
    SFH_REQUIRE(first.stage());
    gate.disable();
    SFH_REQUIRE(first.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    first.retire_after_rollback();

    sfh::PakRouteObserver second(api);
    SFH_REQUIRE(second.prepare(bridge, gate));
    SFH_REQUIRE(second.stage());
    SFH_REQUIRE(second.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    second.retire_after_rollback();
}

SFH_TEST(pak_route_observer_retries_a_failed_rollback_before_retirement) {
    if (!enter_isolated_case(
            L"rollback_retry", L"pak_route_observer_retries_a_failed_rollback_before_retirement")) {
        return;
    }
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver observer(api);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    SFH_REQUIRE(observer.stage());

    gate.disable();
    failed_setter_calls = 1;
    SFH_REQUIRE(!observer.rollback());
    SFH_REQUIRE(method_imps[1] != as_imp(&original_factory) ||
                method_imps[2] != as_imp(&original_item) ||
                method_imps[3] != as_imp(&original_dealloc));
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    SFH_REQUIRE(method_imps[1] == as_imp(&original_factory));
    SFH_REQUIRE(method_imps[2] == as_imp(&original_item));
}

SFH_TEST(pak_route_observer_delegates_factory_callback_activated_during_staging) {
    if (!enter_isolated_case(
            L"first_callback", L"pak_route_observer_delegates_factory_callback_activated_during_staging")) {
        return;
    }
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver observer(api);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    activate_factory_during_setter = true;
    SFH_REQUIRE(observer.stage());
    SFH_REQUIRE(factory_activation_result == pak_object());
    SFH_REQUIRE(factory_calls == 1);
    gate.disable();
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_observer_logs_allowed_factory_lookup_mapping_and_dealloc_miss) {
    reset_fake();
    TempLog log_file;
    sfh::Logger logger;
    logger.set_min_level(sfh::LogSeverity::info);
    SFH_REQUIRE(logger.open(log_file.path().c_str()));
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver observer(api, &logger);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    SFH_REQUIRE(observer.stage());

    SFH_REQUIRE(invoke_factory() == pak_object());
    SFH_REQUIRE(invoke_item() == item_object());
    SFH_REQUIRE(factory_calls == 1);
    SFH_REQUIRE(item_calls == 1);

    file_utf8 = "C:\\SteamLibrary\\steamapps\\common\\Sorcery!\\unrelated.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    SFH_REQUIRE(invoke_item() == item_object());
    SFH_REQUIRE(item_calls == 2);

    file_utf8 = "C:\\SteamLibrary\\steamapps\\common\\Sorcery!\\common.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    invoke_dealloc();
    SFH_REQUIRE(dealloc_calls == 1);
    SFH_REQUIRE(invoke_item() == item_object());
    SFH_REQUIRE(item_calls == 3);

    for (uintptr_t index = 0; index < 9; ++index) {
        factory_result = pointer_at<sfh::ObjcId>(1000 + index);
        SFH_REQUIRE(invoke_factory() == factory_result);
    }

    gate.disable();
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    logger.close();
    const auto log = read_file(log_file.path());
    SFH_REQUIRE(log.find("pak route factory") != std::string::npos);
    SFH_REQUIRE(log.find("container=common.obb") != std::string::npos);
    SFH_REQUIRE(log.find("pak route lookup") != std::string::npos);
    SFH_REQUIRE(log.find("pak route mapping") != std::string::npos);
    SFH_REQUIRE(log.find("pak route miss") != std::string::npos);
    SFH_REQUIRE(log.find("capacity") != std::string::npos);
    SFH_REQUIRE(method_imps[1] == as_imp(&original_factory));
    SFH_REQUIRE(method_imps[2] == as_imp(&original_item));
    SFH_REQUIRE(method_imps[3] == as_imp(&original_dealloc));
}

SFH_TEST(pak_route_observer_omits_dealloc_hook_when_abi_is_not_exact) {
    if (!enter_isolated_case(
            L"dealloc_optional", L"pak_route_observer_omits_dealloc_hook_when_abi_is_not_exact")) {
        return;
    }
    reset_fake();
    method_encodings[3] = "invalid";
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver observer(api);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    SFH_REQUIRE(observer.stage());
    SFH_REQUIRE(setter_calls == 2);
    gate.disable();
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_observer_overrides_direct_pak_item_locale_data) {
    reset_fake();
    TempLog log_file;
    sfh::Logger logger;
    logger.set_min_level(sfh::LogSeverity::info);
    SFH_REQUIRE(logger.open(log_file.path().c_str()));
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    const sfh::PakLocaleLoader loader{nullptr, &load_locale};
    sfh::PakRouteObserver observer(api, loader, &locale, &logger);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    SFH_REQUIRE(observer.stage());
    gate.enable();

    SFH_REQUIRE(invoke_factory() == pak_object());
    SFH_REQUIRE(invoke_data() == external_data_object());
    SFH_REQUIRE(data_calls == 0);
    SFH_REQUIRE(locale_load_calls == 1);
    SFH_REQUIRE(loaded_resource == "Sorcery1");
    SFH_REQUIRE(loaded_type == "json");
    SFH_REQUIRE(loaded_container == "common");

    gate.disable();
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    logger.close();
    const auto log = read_file(log_file.path());
    SFH_REQUIRE(log.find("pak item locale override") != std::string::npos);
    SFH_REQUIRE(log.find("name=Sorcery1.json") != std::string::npos);
    SFH_REQUIRE(log.find("container=common") != std::string::npos);
}

SFH_TEST(pak_route_observer_falls_back_for_unknown_container_and_nonlocale_item) {
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    const sfh::PakLocaleLoader loader{nullptr, &load_locale};
    sfh::PakRouteObserver observer(api, loader, &locale);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    SFH_REQUIRE(observer.stage());
    gate.enable();

    SFH_REQUIRE(invoke_data(unknown_item_object()) == original_data_object());
    SFH_REQUIRE(data_calls == 1);
    SFH_REQUIRE(locale_load_calls == 0);

    SFH_REQUIRE(invoke_factory() == pak_object());
    name_utf8 = "Textures/page.ktx";
    SFH_REQUIRE(invoke_data() == original_data_object());
    SFH_REQUIRE(data_calls == 2);
    SFH_REQUIRE(locale_load_calls == 0);

    gate.disable();
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_observer_direct_data_hook_delegates_during_staging_and_rolls_back) {
    if (!enter_isolated_case(
            L"item_data_first_callback",
            L"pak_route_observer_direct_data_hook_delegates_during_staging_and_rolls_back")) {
        return;
    }
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    const sfh::PakLocaleLoader loader{nullptr, &load_locale};
    sfh::PakRouteObserver observer(api, loader, &locale);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    activate_data_during_setter = true;
    SFH_REQUIRE(observer.stage());
    SFH_REQUIRE(data_activation_result == original_data_object());
    SFH_REQUIRE(data_calls == 1);

    activate_data_during_setter = false;
    gate.disable();
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    SFH_REQUIRE(method_imps[5] == as_imp(&original_data));
    SFH_REQUIRE(invoke_data() == original_data_object());
    SFH_REQUIRE(data_calls == 2);
}

SFH_TEST(pak_route_overlay_supplies_ui_dictionary_without_loose_json) {
    TempLog unique;
    const auto directory = unique.path();
    std::filesystem::remove(directory);
    const auto localization = directory / "localization";
    std::filesystem::create_directories(localization);
    struct Cleanup {
        const std::filesystem::path& path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{directory};
    constexpr std::string_view json =
        R"({"schema":"sorcery-ui-strings/v1","exact":{"Cancel":"translated"},"format":{}})";
    write_pak(localization / "locale.sfhpak", {
        {"ui-strings.json", json, static_cast<std::uint32_t>(json.size())}});
    auto api = fake_api();
    api.objc_getClass = [](const char* name) {
        return std::string_view{name} == "AP_Label" ? item_class() : nullptr;
    };
    api.sel_registerName = [](const char* name) {
        return std::string_view{name} == "setText:" ? data_selector() : nullptr;
    };
    api.method_getTypeEncoding = [](sfh::ObjcMethod) { return "v12@0:4@8"; };
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    hook.retire_after_rollback();
}

SFH_TEST(pak_route_overlay_caches_paired_story_and_keeps_mapped_bytes_alive) {
    reset_fake();
    TempLog fixture;
    write_pak(fixture.path(), {
        {"runtime-layouts.rlb", "RLB test", 8},
        {"s1_stub/Sorcery1.inkcontent", "story bytes", 11},
        {"s1_stub/Sorcery1.json", "range table", 11},
        {"ui-strings.json", "dictionary", 10},
    });
    auto pak = sfh::open_locale_pak(fixture.path());
    SFH_REQUIRE(pak);
    const auto metadata = sfh::read_locale_pak_metadata(pak, "runtime-layouts.rlb");
    SFH_REQUIRE((std::string_view{reinterpret_cast<const char*>(metadata.bytes.data()),
                                 metadata.bytes.size()} == "RLB test"));
    SFH_REQUIRE(reinterpret_cast<std::uintptr_t>(metadata.bytes.data()) % 16 == 0);
    SFH_REQUIRE(sfh::read_locale_pak_metadata(pak, "s1_stub/Sorcery1.json").bytes.empty());
    SFH_REQUIRE(sfh::read_locale_pak_metadata(pak, "missing").bytes.empty());
    {
        const auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::LocaleState locale({});
        sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale, nullptr, std::move(pak));
        SFH_REQUIRE(observer.prepare(bridge, gate));
        SFH_REQUIRE(observer.stage());
        gate.enable();
        file_utf8 = "s1_stub.obb";
        SFH_REQUIRE(invoke_factory() == pak_object());
        name_utf8 = "Sorcery1.inkcontent";
        SFH_REQUIRE(invoke_data() == mapped_data_object());
        SFH_REQUIRE(mapped_data == "story bytes");
        SFH_REQUIRE(reinterpret_cast<std::uintptr_t>(mapped_data.data()) % 16 == 0);
        SFH_REQUIRE(copied_data == "range table");
        name_utf8 = "Sorcery1.json";
        SFH_REQUIRE(invoke_data() == external_data_object());
        locale.set_mode(sfh::LocaleMode::en);
        name_utf8 = "Sorcery1.inkcontent";
        SFH_REQUIRE(invoke_data() == mapped_data_object());
        SFH_REQUIRE(copied_data_calls == 1 && no_copy_calls == 1 && retains == 2);
        SFH_REQUIRE(data_calls == 0 && locale_load_calls == 0);
        gate.disable();
        SFH_REQUIRE(observer.rollback());
        SFH_REQUIRE(gate.wait_idle(1000));
        observer.retire_after_rollback();
    }
    SFH_REQUIRE(releases == 2);
    SFH_REQUIRE(mapped_data == "story bytes");
}

SFH_TEST(pak_route_overlay_uses_original_pair_if_missing_or_abi_is_unavailable) {
    for (bool missing : {true, false}) {
        reset_fake();
        TempLog fixture;
        if (missing) {
            write_pak(fixture.path(), {{"s2_stub/Sorcery2.json", "only table", 10}});
        } else {
            write_pak(fixture.path(), {
                {"s2_stub/Sorcery2.inkcontent", "story bytes", 11},
                {"s2_stub/Sorcery2.json", "range table", 11},
            });
            method_encodings[7] = "@20@0:4^v8I12c16";
        }
        const auto pak = sfh::open_locale_pak(fixture.path());
        SFH_REQUIRE(pak);
        const auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::LocaleState locale({});
        sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale, nullptr, pak);
        SFH_REQUIRE(observer.prepare(bridge, gate));
        SFH_REQUIRE(observer.stage());
        gate.enable();
        file_utf8 = "s2_stub.obb";
        SFH_REQUIRE(invoke_factory() == pak_object());
        name_utf8 = "Sorcery2.json";
        SFH_REQUIRE(invoke_data() == original_data_object());
        name_utf8 = "Sorcery2.inkcontent";
        SFH_REQUIRE(invoke_data() == original_data_object());
        SFH_REQUIRE(data_calls == 2 && no_copy_calls == 0 && locale_load_calls == 0);
        gate.disable();
        SFH_REQUIRE(observer.rollback());
        SFH_REQUIRE(gate.wait_idle(1000));
        observer.retire_after_rollback();
    }
}

SFH_TEST(pak_route_overlay_can_replace_an_open_pak) {
    TempLog installed;
    TempLog staged;
    write_pak(installed.path(), {{"runtime-layouts.rlb", "old", 3}});
    write_pak(staged.path(), {{"runtime-layouts.rlb", "new", 3}});
    const auto old_bytes = sfh::read_locale_pak_metadata(
        sfh::open_locale_pak(installed.path()), "runtime-layouts.rlb");
    SFH_REQUIRE(old_bytes.bytes.size() == 3);
    SFH_REQUIRE(MoveFileExW(staged.path().c_str(), installed.path().c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
    const auto new_bytes = sfh::read_locale_pak_metadata(
        sfh::open_locale_pak(installed.path()), "runtime-layouts.rlb");
    SFH_REQUIRE(new_bytes.bytes.size() == 3);
    SFH_REQUIRE(std::memcmp(old_bytes.bytes.data(), "old", 3) == 0);
    SFH_REQUIRE(std::memcmp(new_bytes.bytes.data(), "new", 3) == 0);
}

SFH_TEST(pak_route_overlay_reads_compressed_metadata_if_game_zlib_exists) {
    const auto zlib_path = sfh::test::game_directory() / L"zlib1.dll";
    if (!std::filesystem::is_regular_file(zlib_path)) return;
    const auto unload = [](HMODULE module) { FreeLibrary(module); };
    const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(unload)> zlib{
        LoadLibraryW(zlib_path.c_str()), unload};
    SFH_REQUIRE(zlib);
    TempLog fixture;
    write_pak(fixture.path(), {{"ui-strings.json", {"\x78\x9c\xab\xae\x05\x00\x01\x75\x00\xf9", 10}, 2, 1}});
    const auto metadata = sfh::read_locale_pak_metadata(
        sfh::open_locale_pak(fixture.path()), "ui-strings.json");
    SFH_REQUIRE(metadata.owner && metadata.bytes.size() == 2);
    SFH_REQUIRE(std::memcmp(metadata.bytes.data(), "{}", 2) == 0);
}

SFH_TEST(pak_route_overlay_caches_credits_and_uses_loose_files_for_unlisted_keys) {
    reset_fake();
    TempLog fixture;
    write_pak(fixture.path(), {{"s1/credits.html", "<p>credits</p>", 14}});
    const auto pak = sfh::open_locale_pak(fixture.path());
    SFH_REQUIRE(pak);
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale, nullptr, pak);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    SFH_REQUIRE(observer.stage());
    gate.enable();
    file_utf8 = "s1.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    name_utf8 = "credits.html";
    SFH_REQUIRE(invoke_data() == external_data_object());
    SFH_REQUIRE(invoke_data() == external_data_object());
    SFH_REQUIRE(copied_data == "<p>credits</p>" && copied_data_calls == 1);
    name_utf8 = "FightScenes/ogre.json";
    SFH_REQUIRE(invoke_data() == external_data_object());
    SFH_REQUIRE(loaded_container == "s1" && locale_load_calls == 1);
    SFH_REQUIRE(data_calls == 0);
    gate.disable();
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_overlay_matches_all_rendered_entries_if_supplied) {
    const auto zip_path = [](const wchar_t* name) -> std::filesystem::path {
        const auto capacity = GetEnvironmentVariableW(name, nullptr, 0);
        if (!capacity) return {};
        std::wstring value(capacity, L'\0');
        const auto length = GetEnvironmentVariableW(name, value.data(), capacity);
        SFH_REQUIRE(length && length < capacity);
        value.resize(length);
        return value;
    };
    const auto legacy_zip = zip_path(L"SFH_G2_LEGACY_ZIP");
    const auto overlay_zip = zip_path(L"SFH_G2_OVERLAY_ZIP");
    const auto rendered = zip_path(L"SFH_RENDERED_LOCALE_DIR");
    if (legacy_zip.empty() && overlay_zip.empty() && rendered.empty()) return;
    SFH_REQUIRE(!overlay_zip.empty() && (!rendered.empty() || !legacy_zip.empty()));

    // Import the update into a private game root.
    TempLog unique_name;
    const auto root = std::filesystem::path(unique_name.path()).concat(L".game");
    SFH_REQUIRE(std::filesystem::create_directory(root));
    const auto remove_root = [](const std::filesystem::path* path) {
        std::error_code error;
        std::filesystem::remove_all(*path, error);
    };
    const std::unique_ptr<const std::filesystem::path, decltype(remove_root)> cleanup{&root, remove_root};
    const auto resources = root / L"SorceryFontHook";
    const auto zlib_path = sfh::test::game_directory() / L"zlib1.dll";
    sfh::installer::ZlibApi zlib;
    std::wstring error;
    SFH_REQUIRE(zlib.load(zlib_path, false, error));
    sfh::installer::InstallManifest manifest;
    if (rendered.empty()) {
        SFH_REQUIRE(sfh::launcher::ImportLocalizationPack(root, legacy_zip, zlib_path).ok);
        auto legacy = sfh::installer::load_install_manifest(resources.wstring());
        SFH_REQUIRE(legacy.ok);
        manifest = std::move(legacy.manifest);
    } else {
        for (const auto& tree : std::filesystem::directory_iterator(rendered)) {
            if (!tree.is_directory()) continue;
            auto& obb = manifest.obbs.emplace_back();
            obb.original.relative_path = tree.path().filename().string() + ".obb";
            for (const auto& file : std::filesystem::recursive_directory_iterator(tree)) {
                if (!file.is_regular_file()) continue;
                auto& entry = obb.replacements.emplace_back();
                entry.entry_name = file.path().lexically_relative(tree.path()).generic_string();
                entry.payload.relative_path = file.path().lexically_relative(rendered).generic_string();
                entry.decoded_size = static_cast<std::uint32_t>(file.file_size());
            }
        }
    }
    SFH_REQUIRE(manifest.obbs.size() == 5);
    const auto& expected_root = rendered.empty() ? resources : rendered;
    SFH_REQUIRE(sfh::launcher::ImportLocalizationPack(root, overlay_zip, zlib_path).ok);
    auto pak = sfh::open_locale_pak(resources / L"localization" / L"locale.sfhpak");
    SFH_REQUIRE(pak);

    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale, nullptr, std::move(pak));
    SFH_REQUIRE(observer.prepare(bridge, gate));
    SFH_REQUIRE(observer.stage());
    SFH_REQUIRE(method_imps[5] != as_imp(&original_data));
    gate.enable();
    std::size_t checked = 0;
    std::vector<std::string> mismatches;
    std::size_t expected_entries = 0;
    for (auto& obb : manifest.obbs) {
        expected_entries += obb.replacements.size();
        file_utf8 = obb.original.relative_path.c_str();
        SFH_REQUIRE(invoke_factory() == pak_object());
        // Keep each story's two reads adjacent. The fake NSData uses one slot
        // apiece for copied and mapped bytes, and the hook primes both at once.
        std::ranges::sort(obb.replacements, {}, &sfh::installer::InstallReplacement::entry_name);
        for (const auto& entry : obb.replacements) {
            const auto stored = read_file(expected_root / entry.payload.relative_path);
            std::string_view expected = stored;
            std::vector<std::byte> decoded;
            if (entry.compressed) {
                SFH_REQUIRE(zlib.decompress(std::as_bytes(std::span{stored}), entry.decoded_size, decoded));
                expected = {reinterpret_cast<const char*>(decoded.data()), decoded.size()};
            }
            SFH_REQUIRE(!expected.empty() && expected.size() == entry.decoded_size);
            name_utf8 = entry.entry_name.c_str();
            const auto result = invoke_data();
            const bool ink = entry.entry_name.ends_with(".inkcontent");
            if (result == (ink ? mapped_data_object() : external_data_object()) &&
                (ink ? mapped_data : std::string_view{copied_data}) == expected) {
                ++checked;
            } else {
                mismatches.push_back(obb.original.relative_path + "/" + entry.entry_name);
            }
        }
        invoke_dealloc();
    }
    gate.disable();
    SFH_REQUIRE(observer.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();

    for (const auto& key : mismatches) std::printf("PAK_Item data mismatch: %s\n", key.c_str());
    std::printf("PAK_Item data byte-for-byte: %zu/%zu entries\n", checked, checked + mismatches.size());
    SFH_REQUIRE(expected_entries >= 81 && checked == expected_entries && mismatches.empty());
    SFH_REQUIRE(data_calls == 0 && locale_load_calls == 0);
    SFH_REQUIRE(static_cast<std::size_t>(copied_data_calls + no_copy_calls) == expected_entries);
    SFH_REQUIRE(no_copy_calls == 2);
}
