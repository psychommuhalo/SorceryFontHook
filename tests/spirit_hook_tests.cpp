#include "../runtime/src/pak_route_hook.h"
#include "../runtime/src/spirit_hook.h"
#include "test_framework.h"
#include "test_objc_stub.h"
#include "sfh/hook_slot.h"
#include "sfh/locale.h"

#include <fstream>
#include <set>

namespace {
using namespace sfh;

struct SpiritFixture {
    std::filesystem::path root = std::filesystem::temp_directory_path() /
        (L"sfh-spirit-" + std::to_wstring(GetCurrentProcessId()));
    Config config;

    ~SpiritFixture() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    struct View {
        ObjcId name{}, heading{}, description{};
    } view;
    struct Controller {
        ObjcId spirit{}, description{};
        int god{};
    } controller;
    static inline SpiritFixture* active{};
    test::StubRuntime runtime;
    RuntimeApi api = runtime.api();
    RuntimeBridge bridge{api};
    HookGate gate;
    HookTransaction transaction{api};
    LocaleState locale{{}};
    ObjcClass base = runtime.add_class("NSObject");
    ObjcClass strings = runtime.add_class("NSString", base);
    ObjcClass spirit = runtime.add_class("SpiritView", base, sizeof(View));
    ObjcClass owner = runtime.add_class("SpiritViewController", base, sizeof(Controller));
    ObjcId resource = reinterpret_cast<ObjcId>(&resource);
    ObjcId spirits = reinterpret_cast<ObjcId>(&spirits);
    ObjcId screen = reinterpret_cast<ObjcId>(&view);
    ObjcId panel = reinterpret_cast<ObjcId>(&controller);
    ObjcId name{}, heading{}, description{}, instructions{}, pray{};
    std::map<ObjcId, int> refs;
    std::set<std::string> values;
    int loads{}, refreshes{}, layouts{}, destroyed{}, name_updates{};
    bool fallback{}, fail_write{};
    Selector init = runtime.selector("initWithFrame:spiritName:description:isSpirit:noSpirit:isFemale:");

    ObjcId text(const char* value) {
        auto result = reinterpret_cast<ObjcId>(const_cast<char*>(values.emplace(value).first->c_str()));
        runtime.objects[result] = strings;
        return result;
    }

    static ObjcId load(ObjcId, Selector, ObjcId file, ObjcId type) {
        if (file != active->text("spirit.json") || type) return nullptr;
        ++active->loads;
        return active->resource;
    }

    static ObjcId entry(ObjcId self, Selector, ObjcId key) {
        auto& f = *active;
        if (self == f.resource && key == f.text("spirits")) return f.spirits;
        if (self != f.spirits || key != f.text(f.fallback ? "other" : "Panther"))
            return nullptr;
        return f.text(f.locale.mode() == LocaleMode::zh ? "守护灵描述" : "Spirit description");
    }

    static void refresh(ObjcId, Selector) {
        ++active->refreshes;
        const bool zh = active->locale.mode() == LocaleMode::zh;
        active->instructions = active->text(zh ? "说明" : "Instructions");
        active->pray = active->text(zh ? "祈祷" : "Pray");
    }

    SpiritFixture() {
        SFH_REQUIRE(std::filesystem::create_directory(root));
        SFH_REQUIRE(std::filesystem::create_directories(root / L"mods" / L"fonts"));
        std::ofstream output(root / L"mods" / L"SorceryFontHook.ini", std::ios::binary);
        output << "[general]\nfont_root=mods/fonts\nmax_resource_bytes=1024\n"
                  "[fonts]\nBaskerville=zh_Baskerville\n"
                  "[spirit_names]\nPanther=黑豹\n";
        output.close();
        auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
        config = std::move(*loaded.config);
        active = this;
        const auto label = runtime.add_class("AP_Label", base);
        const auto dictionary = runtime.add_class("NSDictionary", base);
        runtime.objects[screen] = spirit;
        runtime.objects[panel] = owner;
        runtime.objects[resource] = dictionary;
        runtime.objects[spirits] = dictionary;
        view.name = reinterpret_cast<ObjcId>(&name);
        view.heading = reinterpret_cast<ObjcId>(&heading);
        view.description = reinterpret_cast<ObjcId>(&description);
        for (auto item : {view.name, view.heading, view.description}) runtime.objects[item] = label;
        runtime.add_ivar(spirit, "_nameLabel", offsetof(View, name));
        runtime.add_ivar(spirit, "_yourSpiritIsLabel", offsetof(View, heading));
        runtime.add_ivar(spirit, "_descriptionLabel", offsetof(View, description));
        runtime.add_ivar(owner, "_currentSpirit", offsetof(Controller, spirit));
        runtime.add_ivar(owner, "_currentSpiritDescription", offsetof(Controller, description));
        runtime.add_ivar(owner, "_currentGod", offsetof(Controller, god), "i");
        runtime.add_method(base, "retain", callback_imp(+[](ObjcId self, Selector) {
            ++active->refs[self];
            return self;
        }), "@8@0:4");
        runtime.add_method(base, "release", callback_imp(+[](ObjcId self, Selector) {
            --active->refs[self];
        }), "Vv8@0:4");
        runtime.add_method(base, "dealloc", callback_imp(+[](ObjcId self, Selector) {
            ++active->destroyed;
            if (self == active->panel) --active->refs[std::exchange(active->controller.description, nullptr)];
        }), "v8@0:4");
        runtime.add_method(base, "layoutIfNeeded", callback_imp(+[](ObjcId, Selector) {
            ++active->layouts;
        }), "v8@0:4");
        runtime.add_method(strings, "UTF8String", callback_imp(+[](ObjcId self, Selector) {
            return reinterpret_cast<const char*>(self);
        }), "r*8@0:4");
        runtime.add_class_method(strings, "stringWithUTF8String:", callback_imp(+[](ObjcId, Selector, const char* s) {
            return active->fail_write ? nullptr : active->text(s);
        }), "@12@0:4r*8");
        runtime.add_method(label, "setText:", callback_imp(+[](ObjcId self, Selector, ObjcId value) {
            if (self == active->view.name) ++active->name_updates;
            *reinterpret_cast<ObjcId*>(self) = value;
        }), "v12@0:4@8");
        runtime.add_method(spirit, init, callback_imp(+[](ObjcId self, Selector, SpiritFrame frame,
                ObjcId value, ObjcId body, int is_spirit, int none, int female) {
            SFH_REQUIRE(frame.origin.x == 1.25f && frame.origin.y == 2.5f);
            SFH_REQUIRE(frame.size.width == 3.75f && frame.size.height == 4.5f);
            SFH_REQUIRE(body == active->text("Body") && is_spirit == 7 && none == 8 && female == 9);
            active->name = value;
            return self;
        }), "@44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32i36i40");
        runtime.add_class_method(dictionary, "dictionaryWithResource:ofType:", callback_imp(&load), "@16@0:4@8@12");
        runtime.add_method(dictionary, "objectForKeyedSubscript:", callback_imp(&entry), "@12@0:4@8");
        runtime.add_method(owner, "refreshTextContent", callback_imp(&refresh), "v8@0:4");
        runtime.add_method(owner, "spiritView", callback_imp(+[](ObjcId, Selector) { return active->screen; }), "@8@0:4");
        runtime.add_method(owner, "initWithFile:", callback_imp(+[](ObjcId self, Selector cmd, ObjcId file) -> ObjcId {
            auto& f = *active;
            const auto resource_root = load(self, cmd, file, nullptr);
            if (!resource_root) return nullptr;
            f.controller.spirit = f.text("Panther");
            f.description = entry(entry(resource_root, cmd, f.text("spirits")), cmd, f.controller.spirit);
            f.controller.description = f.description;
            ++f.refs[f.description];
            refresh(self, cmd);
            return self;
        }), "@12@0:4@8");
    }

    void show(const char* source, const char* expected) {
        using Init = ObjcId (*)(ObjcId, Selector, SpiritFrame, ObjcId, ObjcId, int, int, int);
        const auto fn = typed_imp<Init>(api.objc_msg_lookup(screen, init));
        const SpiritFrame frame{{1.25f, 2.5f}, {3.75f, 4.5f}};
        SFH_REQUIRE(fn(screen, init, frame, text(source), text("Body"), 7, 8, 9) == screen);
        SFH_REQUIRE(name == text(expected));
    }

    void toggle() {
        locale.toggle();
        locale.poll_refresh_on_main_thread();
    }

    void retire(SpiritHookState& hooks) {
        gate.disable();
        SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
        hooks.retire_after_rollback();
    }
};
}

SFH_TEST(spirit_hook_prefers_packed_exact_names_to_ini) {
    SpiritFixture f;
    const auto dir = f.root / L"localization";
    std::filesystem::create_directory(dir);
    constexpr char table[] = "exact\tPanther\t豹\nexact\tFox\t狐狸\n";
    constexpr unsigned size = sizeof(table) - 1;
    constexpr std::uint32_t header[]{1, 64, 40, 14, 64, size, size, 0};
    std::ofstream file(dir / L"locale.sfhpak", std::ios::binary);
    file.write("SFHPAK01", 8).write(reinterpret_cast<const char*>(header), sizeof(header));
    file.write("ui-strings.tsv", 14).write("\0\0\0\0\0\0\0\0\0\0", 10).write(table, size);
    file.close();
    const auto pak = sfh::open_locale_pak(dir / L"locale.sfhpak");
    SFH_REQUIRE(pak);
    SpiritHookState hooks(f.api, f.config, &f.locale, nullptr, pak);
    SFH_REQUIRE(hooks.prepare(f.bridge, f.gate) && hooks.stage(f.transaction));
    f.transaction.commit();
    f.show("Panther", "Panther");
    f.gate.enable();
    f.fail_write = true;
    f.show("Panther", "Panther");
    f.fail_write = false;
    f.show("Panther", "豹");
    f.toggle();
    f.show("Panther", "Panther");
    f.toggle();
    f.show("Fox", "Fox");
    f.retire(hooks);
    f.show("Panther", "Panther");
}

SFH_TEST(spirit_hook_requires_exact_32_bit_initializer_and_string_encodings) {
    SpiritFixture f;
    for (auto method : {f.runtime.find_method(f.spirit, f.init),
                        f.bridge.instance_method("NSString", f.runtime.selector("UTF8String")),
                        f.bridge.class_method("NSString", f.runtime.selector("stringWithUTF8String:"))}) {
        const auto original = std::exchange(method->encoding, "invalid");
        SpiritHookState hooks(f.api, f.config, nullptr, nullptr, {});
        SFH_REQUIRE(!hooks.prepare(f.bridge, f.gate));
        method->encoding = original;
    }
}

SFH_TEST(spirit_hook_refreshes_controller_text_zh_en_zh_and_releases_filename) {
    SpiritFixture f;
    SpiritHookState hooks(f.api, f.config, &f.locale, nullptr, {});
    SFH_REQUIRE(hooks.prepare(f.bridge, f.gate) && hooks.stage(f.transaction));
    f.transaction.commit();
    f.gate.enable();
    const auto command = f.runtime.selector("initWithFile:");
    const auto init = typed_imp<ObjcId (*)(ObjcId, Selector, ObjcId)>(f.api.objc_msg_lookup(f.panel, command));
    const auto file = f.text("spirit.json");
    SFH_REQUIRE(!init(f.panel, command, nullptr) && f.refs[file] == 0);
    SFH_REQUIRE(init(f.panel, command, file) == f.panel);
    f.show("Panther", "黑豹");
    const auto check = [&](bool zh, int calls) {
        SFH_REQUIRE(f.loads == calls && f.refreshes == calls);
        SFH_REQUIRE(f.name == f.text(zh ? "黑豹" : "Panther"));
        SFH_REQUIRE(f.description == f.text(zh ? "守护灵描述" : "Spirit description"));
        SFH_REQUIRE(f.controller.description == f.description && f.refs[f.description] == 1);
        SFH_REQUIRE(f.refs[f.text(zh ? "Spirit description" : "守护灵描述")] == 0);
        SFH_REQUIRE(f.instructions == f.text(zh ? "说明" : "Instructions"));
        SFH_REQUIRE(f.pray == f.text(zh ? "祈祷" : "Pray"));
        SFH_REQUIRE(f.refs[file] == 1 && f.refs[f.panel] == 0 && f.refs[f.screen] == 0);
    };
    check(true, 1);
    f.locale.set_mode(LocaleMode::en);
    SFH_REQUIRE(f.name == f.text("黑豹") && f.name_updates == 0);
    f.locale.poll_refresh_on_main_thread();
    check(false, 2);
    SFH_REQUIRE(f.heading == f.text("Your Spirit is the") && f.layouts == 5);
    f.fallback = true;
    f.toggle();
    check(true, 3);
    const auto dealloc = f.runtime.selector("dealloc");
    for (auto item : {f.panel, f.screen})
        typed_imp<void (*)(ObjcId, Selector)>(f.api.objc_msg_lookup(item, dealloc))(item, dealloc);
    SFH_REQUIRE(f.destroyed == 2 && f.refs[file] == 0 && f.refs[f.description] == 0);
    f.toggle();
    SFH_REQUIRE(f.loads == 3 && f.name_updates == 2);
    f.show("Panther", "Panther");
    f.toggle();
    SFH_REQUIRE(f.name == f.text("黑豹") && f.name_updates == 3);
    f.fallback = false;
    SFH_REQUIRE(init(f.panel, command, file) == f.panel && f.refs[file] == 1);
    f.retire(hooks);
    SFH_REQUIRE(f.refs[file] == 0 && f.refs[f.description] == 1);
    typed_imp<void (*)(ObjcId, Selector)>(f.api.objc_msg_lookup(f.panel, dealloc))(f.panel, dealloc);
    SFH_REQUIRE(f.refs[f.description] == 0);
    SFH_REQUIRE(f.refs[f.text("黑豹")] == 0 && f.refs[f.text("Panther")] == 0);
}
