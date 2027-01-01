#include "../runtime/src/resource_hook.h"
#include "../runtime/src/pak_route_hook.h"
#include "sfh/hook_slot.h"
#include "native_test_paths.h"
#include "test_objc_stub.h"
#include <array>
#include <filesystem>
#include <fstream>
#include <future>
#include <stdexcept>

namespace {
using namespace sfh;
using namespace std::chrono_literals;
using Id = ObjcId;
using ResourceFn = Id (*)(Id, Selector, Id, Id);
constexpr auto resource = "dataForResource:ofType:";
constexpr auto encoding = "@16@0:4@8@12";
const auto original = reinterpret_cast<Id>(1);
const auto replacement = reinterpret_cast<Id>(2);
const auto instance = reinterpret_cast<Id>(3);

enum class Fault { none, missing, empty, oversized, name, type, throw_name, data, throw_data, recursive };
struct Counts {
    int delegated{}, loaded{}, strings{}, copies{};
    bool operator==(const Counts&) const = default;
};
struct Calls {
    Counts counts;
    Fault fault{};
    std::string copied;
    Id inner{};
    bool block{}, activate{}, fail_set{}, finished_inside{};
    int setters{};
    std::promise<void> entered, resume, started;
    std::future<Id> callback;
} calls;

Id invoke(const char* name = "zh_Baskerville", const char* type = "ktx", Imp captured = nullptr) {
    auto& stub = *test::StubRuntime::active;
    const auto bundle = reinterpret_cast<Id>(&stub.classes.at("AP_Bundle").cls);
    const auto selector = stub.selector(resource);
    auto& strings = stub.classes.at("NSString").cls;
    const auto string_object = [&](const char* text) {
        const auto object = reinterpret_cast<Id>(const_cast<char*>(text));
        if (object) stub.objects[object] = &strings;
        return object;
    };
    const auto method = captured ? captured : stub.lookup(stub.object_class(bundle), selector);
    return typed_imp<ResourceFn>(method)(bundle, selector, string_object(name), string_object(type));
}

Id delegate(Id, Selector, Id, Id) {
    ++calls.counts.delegated;
    if (calls.block) {
        calls.entered.set_value();
        calls.resume.get_future().wait();
    }
    return original;
}
Id instance_method(Id, Selector, Id, Id) { return instance; }
Id stale_method(Id, Selector, Id, Id) { return nullptr; }
const char* utf8(Id object, Selector) {
    ++calls.counts.strings;
    const auto text = reinterpret_cast<const char*>(object);
    if (calls.fault == Fault::throw_name) throw std::runtime_error("UTF8String");
    const bool type = std::string_view(text) == "ktx";
    return calls.fault == (type ? Fault::type : Fault::name) ? nullptr : text;
}
Id copy_bytes(Id, Selector, const void* bytes, uint32_t size) {
    ++calls.counts.copies;
    if (calls.fault == Fault::throw_data) throw std::runtime_error("NSData");
    if (calls.fault == Fault::data) return nullptr;
    calls.copied.assign(static_cast<const char*>(bytes), size);
    return replacement;
}
ResourceBytes load(const void*, std::string_view name, std::string_view type, LocaleMode) noexcept {
    ++calls.counts.loaded;
    if (name != "zh_Baskerville" || type != "ktx") return {};
    if (calls.fault == Fault::recursive) {
        calls.fault = Fault::none;
        calls.inner = invoke();
    }
    if (calls.fault == Fault::missing || calls.fault == Fault::oversized) return {};
    auto bytes = std::make_shared<std::vector<std::byte>>();
    if (calls.fault != Fault::empty) *bytes = {std::byte{16}, std::byte{32}, std::byte{48}};
    return {bytes};
}

Imp install(ObjcMethod method, Imp next) {
    ++calls.setters;
    if (calls.fail_set) return nullptr;
    auto previous = std::exchange(method->implementation, next);
    if (std::exchange(calls.activate, false)) {
        calls.callback = std::async(std::launch::async, [next] {
            calls.started.set_value();
            return invoke("zh_Baskerville", "ktx", next);
        });
        calls.started.get_future().wait();
        calls.finished_inside = calls.callback.wait_for(25ms) == std::future_status::ready;
    }
    return previous;
}

struct Resources {
    test::StubRuntime stub;
    ObjcClass bundle = stub.add_class("AP_Bundle");
    ObjcMethod local = stub.add_method(bundle, resource, callback_imp(instance_method), encoding);
    ObjcMethod target = stub.add_class_method(bundle, resource, callback_imp(delegate), encoding);
    ObjcMethod string = stub.add_method(stub.add_class("NSString"), "UTF8String", callback_imp(utf8), "r*8@0:4");
    ObjcMethod data = stub.add_class_method(stub.add_class("NSData"), "dataWithBytes:length:",
                                            callback_imp(copy_bytes), "@16@0:4r^v8I12");
    RuntimeApi api = stub.api();
    RuntimeBridge bridge{api};
    HookGate gate;
    LocaleState locale{{}};
    HookTransaction transaction{api};
    Resources() {
        calls = {};
        api.method_setImplementation = install;
    }
    void start(ResourceHookState& hooks) {
        SFH_REQUIRE(hooks.prepare(bridge, gate));
        SFH_REQUIRE(hooks.stage(transaction));
        transaction.commit();
        gate.enable();
    }
    void retire(ResourceHookState& hooks) {
        gate.disable();
        SFH_REQUIRE(transaction.rollback());
        SFH_REQUIRE(gate.wait_idle(1000));
        hooks.retire_after_rollback();
        SFH_REQUIRE(target->implementation == callback_imp(delegate));
    }
};

SFH_TEST(resource_hook_validates_encodings_and_retries_failed_stage) {
    Resources r;
    for (auto method : {r.target, r.string, r.data}) {
        auto valid = std::exchange(method->encoding, "invalid");
        ResourceHookState hooks(r.api, {nullptr, load});
        SFH_REQUIRE(!hooks.prepare(r.bridge, r.gate) && calls.setters == 0);
        method->encoding = valid;
    }
    ResourceHookState first(r.api, {nullptr, load});
    SFH_REQUIRE(first.prepare(r.bridge, r.gate));
    calls.fail_set = true;
    SFH_REQUIRE(!first.stage(r.transaction));
    calls.fail_set = false;
    r.retire(first);
    r.api.method_getImplementation = [](ObjcMethod) { return callback_imp(stale_method); };
    ResourceHookState hooks(r.api, {nullptr, load});
    SFH_REQUIRE(hooks.prepare(r.bridge, r.gate));
    calls.activate = true;
    SFH_REQUIRE(hooks.stage(r.transaction));
    SFH_REQUIRE(calls.callback.wait_for(1s) == std::future_status::ready);
    SFH_REQUIRE(!calls.finished_inside && calls.callback.get() == original);
    SFH_REQUIRE(r.local->implementation == callback_imp(instance_method));
    SFH_REQUIRE(r.target->implementation != callback_imp(delegate));
    SFH_REQUIRE(invoke() == original && calls.counts == Counts{2});
    SFH_REQUIRE(invoke("name", "ktx", r.local->implementation) == instance);
    r.transaction.commit();
    r.gate.enable();
    const auto captured = r.target->implementation;
    r.gate.disable();
    calls.block = true;
    auto worker = std::async(std::launch::async, [] { return invoke(); });
    SFH_REQUIRE(calls.entered.get_future().wait_for(1s) == std::future_status::ready);
    SFH_REQUIRE(r.transaction.rollback() && !r.gate.wait_idle(0));
    calls.resume.set_value();
    SFH_REQUIRE(worker.wait_for(1s) == std::future_status::ready && worker.get() == original);
    SFH_REQUIRE(r.gate.wait_idle(1000));
    hooks.retire_after_rollback();
    calls.block = false;
    SFH_REQUIRE(r.target->implementation == callback_imp(delegate));
    SFH_REQUIRE(invoke() == original && invoke("name", "ktx", captured) == original);
    SFH_REQUIRE(calls.counts == Counts{5});
}

SFH_TEST(resource_hook_success_and_all_failures_delegate_with_exact_counts) {
    Resources r;
    ResourceHookState hooks(r.api, {nullptr, load});
    r.start(hooks);
    const auto check = [](const char* name, const char* type, Id expected, Counts counts, Fault fault = {}) {
        calls.fault = fault;
        calls.counts = {};
        SFH_REQUIRE(invoke(name, type) == expected);
        SFH_REQUIRE(calls.counts == counts);
    };
    constexpr auto font = "zh_Baskerville";
    check(font, "ktx", replacement, {0, 1, 2, 1});
    SFH_REQUIRE(calls.copied == "\x10\x20\x30");
    check("zh_Baskerville.ktx", nullptr, replacement, {0, 1, 1, 1});
    check(nullptr, nullptr, original, {1});
    for (auto name : {font, "zh_Baskerville.KTX", "zh_Baskerville.ktx.bak", ".ktx", "", "Sorcery1.inkcontent", "credits.html"})
        check(name, nullptr, original, {1, 0, 1});
    for (auto [name, type] : {std::pair{"credits", "html"}, {"Sorcery1", "inkcontent"}, {"FightScenes/ogre", "json"}}) {
        const auto file = std::string(name) + "." + type;
        const auto request = normalize_locale_resource_request(file);
        SFH_REQUIRE(request && request->resource == name && request->type == type);
        check(name, type, original, {1, 0, 2});
    }
    for (auto name : {"zh_Baskerville.ktx", ".json"}) SFH_REQUIRE(!normalize_locale_resource_request(name));
    for (auto name : {"Baskerville", "zh_Baskerville.ktx", "prefix_zh_Baskerville", "zh_Baskerville_suffix"})
        check(name, "ktx", original, {1, 1, 2});
    check(font, "png", original, {1, 1, 2});
    for (auto fault : {Fault::missing, Fault::empty, Fault::oversized})
        check(font, "ktx", original, {1, 1, 2}, fault);
    for (auto fault : {Fault::name, Fault::throw_name, Fault::type})
        check(font, "ktx", original, {1, 0, fault == Fault::type ? 2 : 1}, fault);
    for (auto fault : {Fault::data, Fault::throw_data})
        check(font, "ktx", original, {1, 1, 2, 1}, fault);
    check(font, "ktx", replacement, {1, 1, 2, 1}, Fault::recursive);
    SFH_REQUIRE(calls.inner == original);
    check(font, "ktx", replacement, {0, 1, 2, 1});
    r.retire(hooks);
}
} // namespace

namespace sfh::test {
void write_pak(const std::filesystem::path& path,
               std::initializer_list<std::pair<std::string_view, std::string_view>> entries, uint32_t decoded) {
    using Row = std::array<uint32_t, 6>;
    std::vector<Row> rows;
    std::string pak = "SFHPAK01";
    pak.resize(16 + entries.size() * sizeof(Row));
    for (auto [key, bytes] : entries) {
        rows.push_back({pak.size(), key.size(), 0, bytes.size(), decoded ? decoded : bytes.size(), decoded ? 1u : 0u});
        pak.append(key);
    }
    size_t index = 0;
    for (auto entry : entries) {
        pak.resize((pak.size() + 15) & ~size_t{15});
        rows[index++][2] = pak.size();
        pak.append(entry.second);
    }
    const uint32_t header[]{rows.size(), rows.front()[2]};
    std::memcpy(pak.data() + 8, header, sizeof header);
    std::memcpy(pak.data() + 16, rows.data(), rows.size() * sizeof(Row));
    const auto staged = path.wstring() + L".new";
    SFH_REQUIRE(std::ofstream(staged, std::ios::binary).write(pak.data(), pak.size()));
    SFH_REQUIRE(MoveFileExW(staged.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
}
}

namespace {
SFH_TEST(resource_hook_replaces_mapped_metadata_and_reads_compressed_entries) {
    using namespace std::filesystem;
    const auto name = temp_directory_path() / ("sfh-zlib-" + std::to_string(GetCurrentProcessId()));
    constexpr auto key = "font-coverage.txt";
    test::write_pak(name, {{key, "old"}}, 0);
    auto old = read_locale_pak_metadata(open_locale_pak(name), key);
    test::write_pak(name, {{key, "new"}}, 0);
    auto current = read_locale_pak_metadata(open_locale_pak(name), key);
    SFH_REQUIRE(old.bytes.size() == 3 && std::memcmp(old.bytes.data(), "old", 3) == 0);
    SFH_REQUIRE(current.bytes.size() == 3 && std::memcmp(current.bytes.data(), "new", 3) == 0);
    const auto dll = test::game_directory() / "zlib1.dll";
    if (is_regular_file(dll)) {
        auto zlib = LoadLibraryW(dll.c_str());
        SFH_REQUIRE(zlib);
        test::write_pak(name, {{key, {"\x78\x9c\xab\xae\x05\x00\x01\x75\x00\xf9", 10}}}, 2);
        auto data = read_locale_pak_metadata(open_locale_pak(name), key);
        SFH_REQUIRE(data.owner && data.bytes.size() == 2 && std::memcmp(data.bytes.data(), "{}", 2) == 0);
        FreeLibrary(zlib);
    }
    remove(name);
}
SFH_TEST(resource_hook_ui_textures_follow_locale_without_shadowing_original_resources) {
    const auto root = std::filesystem::temp_directory_path() / ("sfh-resource-" + std::to_string(GetCurrentProcessId()));
    const auto mods = root / "mods";
    const auto textures = mods / "textures/zh";
    const auto common = mods / "locales/zh/common";
    for (auto path : {textures, common, mods / "fonts"}) SFH_REQUIRE(std::filesystem::create_directories(path));
    const auto write = [](const std::filesystem::path& path, std::string_view bytes) {
        SFH_REQUIRE(std::ofstream(path, std::ios::binary).write(bytes.data(), bytes.size()));
    };
    write(mods / "SorceryFontHook.ini", "[general]\nfont_root=mods/fonts\nlocale_root=mods/locales\n"
          "ui_textures_root=mods/textures/zh\nmax_resource_bytes=1024\n[fonts]\nBaskerville=zh_Baskerville\n");
    write(common / "Sorcery1.inkcontent", "story");
    constexpr std::string_view png{"\x89PNG\r\n\x1a\n\0\0\0\x0d" "IHDR\0\0\0\x01\0\0\0\x01\x08\x06\0\0\0"
                                   "\x1f\x15\xc4\x89", 33};
    std::string ktx{"\xABKTX 11\xBB\r\n\x1A\n\x01\x02\x03\x04"};
    ktx.resize(64);
    for (auto file : {"title.ktx", "settings.ktx", "Baskerville.ktx", "zh_Baskerville.ktx",
                      "spellbook-01-left.ktx", "spellbook-01-custom.ktx"}) write(textures / file, ktx);
    write(textures.parent_path() / "title.ktx", ktx);
    write(textures / "title.png", png);
    write(textures / "bad.png", "broken PNG");
    write(textures / "bad-ktx.ktx", std::string(64, 'x'));
    write(textures / "too-large.ktx", ktx + std::string(1024, 'x'));
    const auto config = load_config(root);
    SFH_REQUIRE(config.config);
    const ExternalResourceStore store(*config.config);
    const auto story = store.load_locale_json("Sorcery1", "inkcontent", LocaleMode::zh, "common");
    SFH_REQUIRE(story.bytes && story.bytes->size() == 5);
    SFH_REQUIRE(!store.load_locale_json("Sorcery1", "bin", LocaleMode::zh, "common").bytes);
    SFH_REQUIRE(!store.load_locale_json("Sorcery1", "inkcontent", LocaleMode::zh, "unknown").bytes);
    for (auto invalid : {"../title", "..\\title", "bad", "bad-ktx", "too-large",
                         "Baskerville", "zh_baskerville", "spellbook-01-custom"})
        SFH_REQUIRE(!store.load_ui_texture(invalid, "ktx", LocaleMode::zh).bytes);
    Resources r;
    ResourceHookState hooks(r.api, make_ui_texture_loader(store), &r.locale);
    r.start(hooks);
    for (auto mode : {LocaleMode::zh, LocaleMode::en, LocaleMode::zh}) {
        r.locale.set_mode(mode);
        calls.counts = {};
        for (std::string_view file : {"title", "title.png", "settings", "bad", "zh_Baskerville", "spellbook-01-left.ktx"}) {
            const bool replace = mode == LocaleMode::zh && (file.starts_with("title") || file == "settings");
            SFH_REQUIRE(invoke(file.data(), file.find('.') == file.npos ? "ktx" : nullptr) == (replace ? replacement : original));
            if (replace) SFH_REQUIRE(calls.copied == (file == "settings" ? std::string_view(ktx) : png));
        }
        if (mode == LocaleMode::en) SFH_REQUIRE((calls.counts == Counts{6, 0, 6, 0}));
    }
    r.retire(hooks);
    std::filesystem::remove_all(root);
}
} // namespace
