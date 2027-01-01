#include "../runtime/src/pak_route_hook.h"
#include "../runtime/src/story_refresh_hook.h"
#include "sfh/hook_slot.h"
#include "sfh/ui_text_hook.h"
#include "test_framework.h"
#include "test_objc_stub.h"
#include <deque>
#include <fstream>
#include <iostream>

struct sfh::objc_object {
    ObjcId fields[5]{};
    std::string text;
    std::vector<ObjcId> items;
    std::map<Selector, ObjcId> properties;
    std::map<std::string, ObjcId> dictionary;
    int releases{};
};

namespace sfh::test {
void write_pak(const std::filesystem::path&, std::initializer_list<std::pair<std::string_view, std::string_view>>, uint32_t = 0);
namespace {
using Id = ObjcId;
using Sel = Selector;
using List = std::vector<Id>;
namespace fs = std::filesystem;
constexpr auto setter = "v12@0:4@8";
constexpr auto getter = "@8@0:4";
constexpr auto factory = "pakWithMemoryMappedFile:";
constexpr auto no_copy = "dataWithBytesNoCopy:length:freeWhenDone:";
constexpr auto evaluate = "evaluateInChunk:";
constexpr auto add_text = "appendString:asNewContentObject:";
constexpr auto make_views = "createContentViewsFromContentArray:reusingChunkView:";
constexpr auto simple_init = "initWithFrame:forChunk:textColor:useOutOfMetaphorOptions:";

struct Files {
    fs::path root = fs::temp_directory_path() / ("sfh-route-" + std::to_string(GetCurrentProcessId()));
    fs::path dir = root / "localization", main = dir / "locale.sfhpak";
    Files() { SFH_REQUIRE(fs::create_directories(dir)); }
    ~Files() { fs::remove_all(root); }
};

test::StubRuntime& runtime() { return *test::StubRuntime::active; }
Sel sel(const char* name) { return runtime().selector(name); }
Id receiver(ObjcClass cls) { return reinterpret_cast<Id>(cls); }
template<class Result = Id, class... Args>
Result send(Id self, const char* name, Args... args) {
    auto command = sel(name);
    auto imp = runtime().lookup(runtime().object_class(self), command);
    SFH_REQUIRE(imp);
    return typed_imp<Result (*)(Id, Sel, Args...)>(imp)(self, command, args...);
}
ObjcMethod method(ObjcClass cls, const char* name, auto fn, const char* encoding = getter) {
    return runtime().add_method(cls, name, callback_imp(+fn), encoding);
}
struct World {
    std::deque<objc_object> objects;
    std::map<std::string, Id> strings;
    ObjcClass base{}, string_class{}, data_class{}, item_class{}, pak_class{}, search_class{};
    Id pak{}, item{}, original{}, external{}, mapped{}, ink{}, root{}, temporary{}, zh{}, en{};
    std::string_view mapping;
    std::string request;
    int installs{}, factories{}, searches{}, delegates{}, copies{}, mappings{}, loads{}, retains{}, deallocs{}, parses{}, clears{};
    ObjcMethod fail{}, factory_method{}, data_method{};
    bool activate{};
} game;
ObjcClass subclass(const char* name, std::initializer_list<const char*> fields = {}) {
    auto cls = runtime().add_class(name, game.base);
    for (auto field : fields) runtime().add_ivar(cls, field, cls->ivars.size() * sizeof(Id));
    return cls;
}
Id object(ObjcClass cls = nullptr, List items = {}) {
    auto value = &game.objects.emplace_back();
    value->items = std::move(items);
    runtime().objects[value] = cls ? cls : game.base;
    return value;
}
Id array(List items) { return object(nullptr, std::move(items)); }
Id str(const std::string& text) {
    auto& value = game.strings[text];
    if (!value) value = object(game.string_class);
    value->text = text;
    return value;
}
Id& property(Id self, const char* name) {
    method(game.base, name, [](Id value, Sel key) { return value->properties[key]; });
    return self->properties[sel(name)];
}
Id read(const char* name) {
    game.item->fields[1] = str(name);
    return send(game.item, "data");
}
void route(const char* file, bool reopen = false) {
    if (reopen) send<void>(game.pak, "dealloc");
    SFH_REQUIRE(send(receiver(game.pak_class), factory, str(file)) == game.pak);
}
void destroy(Id, Sel) { ++game.deallocs; }
Id original_data(Id self, Sel) {
    ++game.delegates;
    return game.root && self->fields[1]->text.ends_with(".inkcontent") ? game.ink : game.original;
}
Id retain(Id self, Sel) {
    ++game.retains;
    return self;
}
ResourceBytes loose(const void*, std::string_view name, std::string_view type, LocaleMode, std::string_view dir) noexcept {
    ++game.loads;
    game.request = std::string(dir) + "/" + std::string(name) + "." + std::string(type);
    return {std::make_shared<std::vector<std::byte>>(2, std::byte{'z'})};
}
Imp install(ObjcMethod target, Imp next) {
    ++game.installs;
    if (target == game.fail) {
        game.fail = nullptr;
        return nullptr;
    }
    auto prior = std::exchange(target->implementation, next);
    if (game.activate && target == game.factory_method) route("common.obb");
    if (game.activate && target == game.data_method) SFH_REQUIRE(read("Sorcery1.json") == game.original);
    return prior;
}
struct Routes {
    test::StubRuntime stub;
    RuntimeApi api = stub.api();
    RuntimeBridge bridge{api};
    HookGate gate;
    LocaleState locale{{}};
    SharedDeallocHub labels;
    HookTransaction transaction{api};
    std::optional<PakRouteObserver> observer;
    std::optional<StoryRefreshHook> story;
    Routes() {
        game = {};
        api.method_setImplementation = install;
        game.base = stub.add_class("NSObject", nullptr, sizeof(objc_object::fields));
        game.string_class = subclass("NSString");
        game.data_class = subclass("NSData");
        game.item_class = subclass("PAK_Item", {"_parent", "_name"});
        game.pak_class = subclass("PAK");
        game.item = object(game.item_class);
        game.search_class = subclass("PAK_Search");
        game.item->fields[0] = game.pak = object(game.pak_class);
        for (auto slot : {&game.original, &game.external, &game.mapped, &game.ink}) *slot = object(game.data_class);
        method(game.base, "retain", retain);
        method(game.base, "release", [](Id self, Sel) {
            ++self->releases;
            if (self == game.temporary) send<void>(self, "dealloc");
        }, "Vv8@0:4");
        method(game.string_class, "UTF8String", [](Id self, Sel) { return self->text.c_str(); }, "r*8@0:4");
        method(stub.object_class(receiver(game.string_class)), "stringWithUTF8String:",
               [](Id, Sel, const char* text) { return str(text); }, "@12@0:4r*8");
        game.factory_method = method(stub.object_class(receiver(game.pak_class)), factory, [](Id, Sel, Id) {
            ++game.factories;
            return game.pak;
        }, "@12@0:4@8");
        method(stub.object_class(receiver(game.search_class)), "item:", [](Id, Sel, Id name) {
            ++game.searches;
            game.item->fields[1] = name;
            return game.item;
        }, "@12@0:4@8");
        method(game.pak_class, "dealloc", destroy, "v8@0:4");
        game.data_method = method(game.item_class, "data", original_data);
        auto meta = stub.object_class(receiver(game.data_class));
        method(meta, "dataWithBytes:length:", [](Id, Sel, const void* bytes, unsigned size) {
            ++game.copies;
            game.external->text.assign(static_cast<const char*>(bytes), size);
            return game.external;
        }, "@16@0:4r^v8I12");
        method(meta, no_copy, [](Id, Sel, const void* bytes, unsigned size, int free_when_done) {
            SFH_REQUIRE(!free_when_done);
            ++game.mappings;
            game.mapping = {static_cast<const char*>(bytes), size};
            return game.mapped;
        }, "@20@0:4^v8I12i16");
    }
    void start(std::shared_ptr<const LocalePak> pak = {}, Logger* log = nullptr, UiTextHookState* ui = nullptr) {
        observer.emplace(api, game.root ? PakLocaleLoader{} : PakLocaleLoader{nullptr, loose}, &locale, log, std::move(pak));
        SFH_REQUIRE(observer->prepare(bridge, gate));
        if (game.root) SFH_REQUIRE(story.emplace(*observer).prepare());
        if (ui) SFH_REQUIRE(ui->prepare(bridge, gate));
        SFH_REQUIRE(observer->stage(transaction));
        if (story) SFH_REQUIRE(story->stage(transaction));
        if (ui) SFH_REQUIRE(ui->stage(transaction));
        transaction.commit();
        gate.enable();
    }
    void stop(UiTextHookState* ui = nullptr) {
        gate.disable();
        SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
        if (ui) ui->retire_after_rollback();
        if (story) story->retire_after_rollback();
        story.reset();
        observer->retire_after_rollback();
        observer.reset();
    }
    ~Routes() { if (observer) stop(); }
};

SFH_TEST(pak_route_observer_validates_contract_and_preserves_prior_hooks) {
    Routes r;
    auto& parent = game.item_class->ivars.at("_parent");
    for (bool invalid_layout : {false, true}) {
        parent.offset = invalid_layout ? 24 : 0;
        game.factory_method->encoding = invalid_layout ? "@12@0:4@8" : "invalid";
        PakRouteObserver invalid(r.api);
        SFH_REQUIRE(!invalid.prepare(r.bridge, r.gate) && !game.installs);
    }
    parent.offset = 0;
    auto cleanup = r.bridge.instance_method("PAK", sel("dealloc"));
    cleanup->encoding = "invalid";
    PakRouteObserver optional(r.api);
    SFH_REQUIRE(optional.prepare(r.bridge, r.gate) && optional.stage(r.transaction));
    SFH_REQUIRE(game.installs == 1 && r.transaction.rollback());
    optional.retire_after_rollback();
    cleanup->encoding = "v8@0:4";
    OriginalImpSlot prior;
    auto keep = r.bridge.instance_method("NSData", sel("retain"));
    SFH_REQUIRE(r.transaction.stage(keep, getter, callback_imp(original_data), prior));
    PakRouteObserver observer(r.api, {nullptr, loose}, &r.locale);
    SFH_REQUIRE(observer.prepare(r.bridge, r.gate));
    game.fail = game.data_method;
    const auto factory_imp = game.factory_method->implementation;
    SFH_REQUIRE(!observer.stage(r.transaction) && r.transaction.checkpoint() == 1);
    SFH_REQUIRE(game.factory_method->implementation == factory_imp && keep->implementation == callback_imp(original_data));
    SFH_REQUIRE(r.transaction.rollback() && keep->implementation == callback_imp(retain));
    observer.retire_after_rollback();
}
SFH_TEST(pak_route_observer_routes_items_and_forgets_deallocated_containers) {
    Files files;
    Logger logger;
    logger.set_min_level(LogSeverity::info);
    SFH_REQUIRE(logger.open(files.main.c_str()));
    Routes r;
    const auto prior = game.factory_method->implementation;
    game.activate = true;
    r.start({}, &logger);
    game.activate = false;
    SFH_REQUIRE(game.factories == 1 && game.delegates == 1);
    const auto lookup = [] { return send(receiver(game.search_class), "item:", str("FightScenes/ogre.json")); };
    SFH_REQUIRE(read("Sorcery1.json") == game.original && !game.loads);
    route("C:\\Sorcery!\\COMMON.OBB");
    SFH_REQUIRE(lookup() == game.item && game.factories == 2 && game.searches == 1);
    SFH_REQUIRE(read("Textures/page.ktx") == game.original && game.delegates == 3 && !game.loads);
    SFH_REQUIRE(read("Sorcery1.json") == game.external && game.request == "common/Sorcery1.json");
    SFH_REQUIRE(game.loads == 1 && game.delegates == 3);
    route("unrelated.obb");
    SFH_REQUIRE(lookup() == game.item && game.searches == 2);
    route("common.obb");
    send<void>(game.pak, "dealloc");
    SFH_REQUIRE(lookup() == game.item && game.searches == 3 && game.deallocs == 1);
    SFH_REQUIRE(read("Sorcery1.json") == game.original && game.loads == 1);
    // Two live PAK instances for the same OBB (e.g. book switch or prologue reload) must both route.
    const auto first_s1 = object(game.pak_class);
    const auto second_s1 = object(game.pak_class);
    game.pak = first_s1;
    route("C:\\Sorcery!\\s1_stub.obb");
    game.pak = second_s1;
    route("C:\\Sorcery!\\s1_stub.obb");
    game.item->fields[0] = second_s1;
    SFH_REQUIRE(read("map.json") == game.external && game.request == "s1_stub/map.json");
    SFH_REQUIRE(read("Sorcery1.json") == game.external && game.request == "s1_stub/Sorcery1.inkcontent");
    send<void>(first_s1, "dealloc");
    game.request.clear();
    SFH_REQUIRE(read("map.json") == game.external && game.request == "s1_stub/map.json");
    // Reusing a live PAK pointer for a different container must be rejected as ambiguous.
    game.pak = second_s1;
    route("s2_stub.obb");
    game.request.clear();
    SFH_REQUIRE(read("map.json") == game.external && game.request == "s1_stub/map.json");
    send<void>(second_s1, "dealloc");
    for (int i = 0; i < 65; ++i) {
        game.pak = object(game.pak_class);
        route("common.obb");
    }
    r.gate.disable();
    game.fail = game.factory_method;
    SFH_REQUIRE(!r.transaction.rollback() && game.factory_method->implementation != prior);
    r.stop();
    SFH_REQUIRE(game.factory_method->implementation == prior && game.data_method->implementation == callback_imp(original_data));
    SFH_REQUIRE(read("Sorcery1.json") == game.original && game.delegates == 5);
    logger.close();
    std::ifstream input(files.main);
    const std::string log{std::istreambuf_iterator<char>(input), {}};
    for (auto token : {"pak route factory", "container=common.obb", "pak route lookup", "pak route mapping",
                       "pak route miss", "reason=ambiguous", "reason=capacity", "pak item locale override", "name=Sorcery1.json"})
        SFH_REQUIRE(log.find(token) != log.npos);
}

SFH_TEST(pak_route_overlay_prefers_updated_main_and_keeps_story_pairs_together) {
    Files files;
    constexpr std::string_view tsv = "exact\tCancel\ttranslated\n";
    write_pak(files.main, {{"s1_stub/Sorcery1.json", "main table"}, {"s2/credits.html", "s2 main"},
        {"s4_stub/Sorcery4.json", "partial"}, {"ui-strings.tsv", tsv}});
    write_pak(files.dir / "locale-s1.sfhpak", {{"s1_stub/Sorcery1.inkcontent", "split story"}, {"ui-strings.tsv", "ignored"}});
    std::ofstream(files.dir / "locale-s2.sfhpak") << "invalid pak";
    write_pak(files.dir / "locale-s3.sfhpak", {{"s3/credits.html", "old credits"}, {"s3/fallback.json", "split only"},
        {"s3_stub/Sorcery3.inkcontent", "old story"}, {"s3_stub/Sorcery3.json", "old table"}});
    write_pak(files.dir / "locale-s4.sfhpak", {{"s3/fallback.json", "wrong book"}, {"s4/credits.html", "s4 split"},
        {"s4_stub/Sorcery4.inkcontent", "s4 story"}, {"s4_stub/Sorcery4.json", "s4 table"}});
    auto dict = read_locale_pak_metadata(open_locale_pak(files.main), "ui-strings.tsv");
    SFH_REQUIRE(dict.bytes.size() == tsv.size() && !std::memcmp(dict.bytes.data(), tsv.data(), tsv.size()));
    enum Source { bad_abi, volume, main_pak };
    for (auto source : {bad_abi, volume, main_pak}) {
        const bool updated = source == main_pak;
        if (updated) write_pak(files.main, {{"s1_stub/Sorcery1.json", "main table"}, {"s2/credits.html", "s2 main"},
            {"s3/credits.html", "new credits"}, {"s3_stub/Sorcery3.inkcontent", "new story"},
            {"s3_stub/Sorcery3.json", "new table"}, {"s4_stub/Sorcery4.json", "partial"}});
        auto pak = open_locale_pak(files.main);
        for (auto key : {"s1_stub/Sorcery1.json", "missing"}) SFH_REQUIRE(read_locale_pak_metadata(pak, key).bytes.empty());
        Routes r;
        if (source == bad_abi) r.bridge.class_method("NSData", sel(no_copy))->encoding = "@20@0:4^v8I12c16";
        r.start(std::move(pak));
        route("s1_stub.obb");
        SFH_REQUIRE(read("Sorcery1.json") == game.original && read("Sorcery1.inkcontent") == game.original);
        SFH_REQUIRE(!game.mappings && !game.copies);
        route("s2.obb", true);
        SFH_REQUIRE(read("credits.html") == game.external && game.external->text == "s2 main");
        route("C:/Sorcery! 3/S3.OBB", true);
        SFH_REQUIRE(read("credits.html") == game.external && game.external->text == (updated ? "new credits" : "old credits"));
        SFH_REQUIRE(read("credits.html") == game.external && game.copies == 2);
        SFH_REQUIRE(read("fallback.json") == game.external && game.external->text == "split only");
        route("s3_stub.obb", true);
        if (source == bad_abi) {
            SFH_REQUIRE(read("Sorcery3.json") == game.original && read("Sorcery3.inkcontent") == game.original);
            SFH_REQUIRE(game.delegates == 4 && !game.mappings && !game.loads);
            continue;
        }
        SFH_REQUIRE(read("Sorcery3.inkcontent") == game.mapped && game.mapping == (updated ? "new story" : "old story"));
        SFH_REQUIRE(read("Sorcery3.json") == game.external && game.external->text == (updated ? "new table" : "old table"));
        auto story = game.mapping;
        SFH_REQUIRE(game.mappings == 1 && reinterpret_cast<uintptr_t>(story.data()) % 16 == 0);
        for (auto mode : {LocaleMode::en, LocaleMode::en, LocaleMode::zh}) {
            r.locale.set_mode(mode);
            SFH_REQUIRE(read("Sorcery3.inkcontent") == (mode == LocaleMode::zh ? game.mapped : game.original));
            SFH_REQUIRE(read("Sorcery3.json") == (mode == LocaleMode::zh ? game.external : game.original));
        }
        SFH_REQUIRE(game.copies == 4 && game.mappings == 1 && game.delegates == 4 && !game.loads);
        route("s4.obb", true);
        SFH_REQUIRE(read("credits.html") == game.external && game.external->text == "s4 split");
        route("s4_stub.obb", true);
        SFH_REQUIRE(read("Sorcery4.json") == game.external && game.external->text == "s4 table");
        SFH_REQUIRE(read("FightScenes/ogre.json") == game.external && game.request == "s4_stub/FightScenes/ogre.json");
        r.stop();
        SFH_REQUIRE(story == (updated ? "new story" : "old story") && game.mapping == "s4 story");
        SFH_REQUIRE(game.original->releases == 4 && game.mapped->releases == 2 && game.external->releases == 6);
        SFH_REQUIRE(game.retains == 12 && game.loads == 1);
    }
}
struct Range { unsigned start, length; };
struct Frame { float x, y, width, height; };
struct Turn { Id chunk, entry, array, option, view, views, second; };
struct Scene {
    Turn turns[5];
    Id story, content, other, parent, options, button, marker, custom, action, sequence, shadow;
    int history{}, index{}, changes{}, labels{}, replacements{}, sizes{}, second_sizes{}, restyles{}, invalidations{};
    int sequences{};
    bool silent{}, shorter{}, longer{};
    std::vector<int> order;
    std::vector<Sel> layout;
    const List* replay{};
} scene;
auto& turns = scene.turns;
Id line(int i, bool english) {
    constexpr const char* en[]{"First", "Second", "Third", "Fourth", "Fifth", "Sequence"};
    constexpr const char* zh[]{"第一段", "第二段", "第三段", "第四段", "第五段", "序列"};
    return str(english ? en[i] : zh[i]);
}
Id& title(Id value) { return property(value, "title"); }
Id& body(int i) { return turns[i].view->fields[0]; }
List& chunk_items(Id self) { return property(self, "evaluatedContentObjects")->items; }
void setup_knot(test::StubRuntime& stub) {
    auto knot = subclass("INKKnot", {"_buildingBlocks", "_indexedContent", "_indexedStitchRanges", "_indexedContentFilename", "_stitches"});
    game.root = object(knot);
    game.temporary = object(knot);
    method(knot, "dealloc", destroy, "v8@0:4");
    method(knot, "commonInitWithDictionary:", [](Id self, Sel, Id dict) {
        self->fields[0] = dict;
        self->fields[2] = dict == game.zh ? str("zh ranges") : str("en ranges");
        self->fields[3] = str("Sorcery1.inkcontent");
        self->fields[4] = self;
    }, setter);
    for (auto name : {"stitchNamed:", "buildingBlockWithName:"}) {
        method(knot, name, [](Id self, Sel, Id) {
            if (!self->fields[1]) self->fields[1] = read("Sorcery1.inkcontent");
            return self->fields[0];
        }, "@12@0:4@8");
    }
    method(game.base, "removeAllObjects", [](Id, Sel) { ++game.clears; }, "v8@0:4");
    method(stub.object_class(receiver(knot)), "alloc", [](Id, Sel) { return game.temporary; });
    auto json = stub.add_class("NSJSONSerialization");
    method(stub.object_class(receiver(json)), "JSONObjectWithData:options:error:", [](Id, Sel, Id data, unsigned, Id*) {
        ++game.parses;
        return data == game.external ? game.zh : game.en;
    }, "@20@0:4@8I12^@16");
}
void process(Id self, Sel) {
    if (self == turns[2].chunk) return send<void>(turns[3].chunk, "processResult");
    if (self == turns[3].chunk) {
        send<void>(self, "evaluateBuildingBlock:", line(3, false));
        send<void>(turns[2].chunk, add_text, scene.custom, 1);
        return send<void>(self, "appendCustomContent:", scene.custom);
    }
    SFH_REQUIRE(self == scene.shadow && scene.silent);
    scene.silent = false;
    scene.order.push_back(scene.index);
    const bool en = game.root->fields[0] == game.en;
    SFH_REQUIRE(game.root->fields[1] == (en ? game.ink : game.mapped));
    auto& items = chunk_items(self);
    items = {line(scene.index, en)};
    title(scene.shadow) = items.front();
    property(scene.shadow, "linkPath") = turns[scene.index].entry;
    send<void>(scene.action, evaluate, self);
    if (scene.index == 1) {
        send<void>(scene.custom, evaluate, self);
        if (en || !scene.shorter) send<void>(scene.sequence, evaluate, self);
    }
    if (en && scene.index == 3 && scene.longer) items.push_back(line(5, true));
    if (scene.replay) items = *scene.replay;
}
void setup_scene(test::StubRuntime& stub) {
    scene = {};
    const auto base = game.base;
    for (auto name : {"contentView", "extraData", "fullName", "contentViews", "state"})
        method(base, name, [](Id self, Sel) { return self; });
    method(base, "objectForKey:", [](Id self, Sel, Id key) { return self->dictionary[key->text]; });
    method(base, "boolValue", [](Id, Sel) { return 1; }, "i8@0:4");
    method(base, "count", [](Id self, Sel) { return self->items.size(); });
    method(base, "objectAtIndex:", [](Id self, Sel, unsigned i) { return self->items.at(i); });
    method(base, "replaceObjectAtIndex:withObject:", [](Id self, Sel, unsigned i, Id value) {
        ++scene.replacements;
        self->items.at(i) = value;
    }, "v16@0:4I8@12");
    method(base, "isKindOfClass:", [](Id self, Sel, ObjcClass cls) -> ObjcBool {
        for (auto type = runtime().object_class(self); type; type = type->parent) if (type == cls) return true;
        return false;
    });
    method(base, "copyWithZone:", [](Id self, Sel, void*) { return str(self->text + " copy"); });
    method(base, "numberOfChunks", [](Id, Sel) { return scene.history; });
    method(base, "chunkAtIndex:", [](Id, Sel, int i) { return turns[i].chunk; });
    method(base, "latestChunk", [](Id, Sel) { return scene.history ? turns[scene.history - 1].chunk : nullptr; });
    method(base, "setTitle:", [](Id self, Sel, Id value) { title(self) = value; }, setter);
    method(game.data_class, "bytes", [](Id self, Sel) { return self->text.c_str(); });
    method(game.data_class, "length", [](Id self, Sel) { return self->text.size(); });
    auto parser = stub.add_class("INKMarkupParser");
    method(stub.object_class(receiver(parser)), "attributedStringFromMarkedUpString:withFont:customStyles:options:",
           [](Id, Sel, Id value, Id, Id, unsigned) { return value; });
    method(stub.add_class("AP_AlertView"), "setTitle:", [](Id, Sel, Id) {}, setter);
    method(base, "dealloc", destroy, "v8@0:4");
    auto story = stub.add_class("INKStory", base);
    scene.story = object(story);
    property(scene.story, "initialLogicContext") = str("initial");
    method(story, "initFromStoryJson:data:", [](Id self, Sel, Id, Id) { return self; }, "@16@0:4@8@12");
    method(story, "processNewChunkWithStitch:silently:", [](Id, Sel, Id, int) { return turns[scene.history++].chunk; }, "@16@0:4@8i12");
    auto chunk = subclass("INKStoryChunk", {"_entryStitchFullName"});
    scene.shadow = object(chunk);
    property(scene.shadow, "evaluatedContentObjects") = object();
    property(scene.shadow, "options") = array({scene.shadow});
    method(chunk, "parent", [](Id, Sel) { return scene.story; });
    stub.add_class_method(chunk, "alloc", callback_imp(+[](Id, Sel) { return scene.shadow; }), getter);
    method(chunk, "initFromDictionary:usingInitialContext:story:", [](Id self, Sel, Id, Id, Id) { return self; }, "@20@0:4@8@12@16");
    method(chunk, "initWithStitchName:inLogicContext:parent:", [](Id self, Sel, Id entry, Id context, Id parent) {
        SFH_REQUIRE(parent == scene.story);
        scene.index = std::stoi(entry->text.substr(5));
        turns[scene.index].chunk->fields[3] = context;
        return self;
    });
    method(chunk, "setSilent:", [](Id, Sel, int flag) { scene.silent = flag == 1; });
    method(chunk, "processResult", process, "v8@0:4");
    method(chunk, "removeAllContent", [](Id self, Sel) { chunk_items(self).clear(); }, "v8@0:4");
    method(chunk, add_text, [](Id self, Sel, Id value, int) { chunk_items(self).push_back(value); }, "v16@0:4@8i12");
    method(chunk, "appendCustomContent:", [](Id self, Sel, Id value) { chunk_items(self).push_back(value); }, setter);
    method(chunk, "evaluateBuildingBlock:", [](Id self, Sel, Id value) { chunk_items(self) = {value}; }, setter);
    auto illustration = stub.add_class("IllustrationContent", base);
    scene.custom = object(stub.add_class("INKCustomContentElement", illustration));
    property(scene.custom, "customContentClassName") = str("IllustrationContent");
    scene.action = object(stub.add_class("INKActionContentElement", base));
    scene.sequence = object(subclass("INKSequenceContentElement"));
    for (auto value : {scene.custom, scene.action, scene.sequence})
        method(stub.object_class(value), evaluate, [](Id element, Sel, Id self) {
            SFH_REQUIRE(element == scene.sequence && self == scene.shadow && turns[scene.index].chunk->fields[3]->text.ends_with(" copy"));
            SFH_REQUIRE(chunk_items(self).size() == 2 && chunk_items(self).back() == scene.custom);
            ++scene.sequences;
            chunk_items(self).push_back(line(5, game.root->fields[0] == game.en));
        }, setter);
    auto content = stub.add_class("StoryContentView", base);
    scene.content = object(content);
    scene.other = object(content);
    scene.parent = property(scene.content, "superview") = object(stub.add_class("StoryView", base));
    property(scene.parent, "storyContentView") = scene.content;
    property(scene.other, "superview") = object();
    method(content, make_views, [](Id self, Sel, Id source, Id reused) {
        auto views = object();
        auto cls = &runtime().classes.at(self == scene.other ? "ChunkView" : "DirectView").cls;
        for (auto item : source->items) {
            auto view = item;
            if (runtime().object_class(item) == game.string_class) view = reused ? std::exchange(reused, nullptr) : object(cls);
            view->fields[0] = item;
            views->items.push_back(view);
            self->items.push_back(view);
        }
        return views;
    }, "@16@0:4@8@12");
    method(content, "lastChunkView", [](Id self, Sel) { return self->items.back(); });
    method(content, "appendStringContent:", [](Id, Sel, Id) {}, setter);
    method(content, "removeContentInRange:", [](Id self, Sel, Range range) {
        self->items.erase(self->items.begin() + range.start, self->items.begin() + range.start + range.length);
    }, "v16@0:4{_NSRange=II}8");
    auto views = stub.add_class("ChunkView", base);
    auto direct = stub.add_class("DirectView", views);
    const auto set_text = [](Id self, Sel key, Id value) {
        ++(key == sel("setContent:") ? scene.changes : scene.labels);
        self->fields[0] = value;
    };
    method(direct, "setContent:", set_text, setter);
    method(base, "setAttributedText:", set_text, setter);
    for (int i = 0; i < 5; ++i) {
        auto& t = turns[i];
        t.chunk = object(chunk);
        t.array = property(t.chunk, "evaluatedContentObjects") = array({line(i, false)});
        t.entry = t.chunk->fields[0] = property(t.chunk, "entryStitch") = str("story" + std::to_string(i));
        property(t.chunk, "logicContext") = str("after" + std::to_string(i));
        t.option = object();
        property(t.option, "linkPath") = t.entry;
        property(t.chunk, "options") = array({t.option});
        t.view = object(direct);
        title(t.option) = line(i, false);
    }
    turns[1].array->items = {line(1, false), scene.custom, line(5, false)};
    title(turns[1].view) = title(turns[0].option);
    auto options = stub.add_class("StoryOptionsView", base);
    scene.options = property(scene.parent, "storyOptionsView") = object(options);
    property(scene.options, "superview") = scene.parent;
    scene.button = object();
    property(scene.button, "titleView") = object();
    for (auto key : {"createOptionViewsForChunk:width:", "createOptionViews:width:"})
        method(options, key, [](Id self, Sel, Id, float) { property(self, "optionViews") = array({scene.button}); }, "v16@0:4@8f12");
    method(options, "createOptionViewsWithTitles:", [](Id, Sel, Id value) { title(scene.button) = value; }, setter);
    method(options, "setOptionTitleAtIndex:to:", [](Id, Sel, int, Id text) { title(scene.button) = text; });
    method(stub.object_class(scene.parent), "storyOptionIndexWasChosen:", [](Id, Sel, int) {
        SFH_REQUIRE(title(turns[scene.history - 1].option) == line(scene.history - 1, true));
    }, "v12@0:4i8");
    method(stub.object_class(scene.parent), "choiceTransitionWithOptionIndex:newChunkContent:extraViewCreation:",
           [](Id, Sel, int, Id, Id) {}, "v20@0:4i8@12@?16");
    auto marker = stub.add_class("MapMarkerView", base);
    scene.marker = object(marker);
    method(marker, "setTitle:", [](Id self, Sel, Id text) { title(self) = text; }, setter);
    method(marker, "setNeedsRestyle", [](Id, Sel) { ++scene.restyles; });
    for (auto name : {"setNeedsTextLayout", "sizeToFit", "allowLayoutUpdate", "setNeedsLayout", "layoutSubviews", "updateContentSize"})
        method(base, name, [](Id self, Sel key) {
            if (self == scene.parent || self == scene.options || self == scene.content) scene.layout.push_back(key);
            SFH_REQUIRE(self != property(scene.button, "titleView") || key != sel("sizeToFit"));
            if (key == sel("sizeToFit")) {
                const auto option_cls = &runtime().classes.at("SimpleOptionButton").cls;
                SFH_REQUIRE(runtime().object_class(self) != option_cls);
                SFH_REQUIRE(!property(self, "simpleOptionLabel"));
            }
            if (self == property(scene.button, "titleView") && key == sel("setNeedsTextLayout")) ++scene.invalidations;
            if (key == sel("updateContentSize")) ++(self == scene.parent ? scene.sizes : scene.second_sizes);
        });
    auto simple = subclass("SimpleChunkView", {"_contentLabel", "_options"});
    subclass("SimpleOptionButton", {"_linkPath", "_label"});
    stub.add_class_method(simple, "alloc", callback_imp(+[](Id cls, Sel) { return object(reinterpret_cast<ObjcClass>(cls)); }), getter);
    method(simple, simple_init, [](Id self, Sel, Frame, Id, Id color, int mode) {
        SFH_REQUIRE(color == str("color") && mode == 1);
        const bool english = game.root->fields[0] == game.en;
        auto choice = object(&runtime().classes.at("SimpleOptionButton").cls);
        choice->fields[0] = str("crossing");
        self->fields[1] = array({choice});
        self->fields[0] = object();
        choice->fields[1] = object();
        property(choice->fields[1], "simpleOptionLabel") = choice;
        property(self->fields[0], "attributedText") = line(scene.index, english);
        property(choice->fields[1], "attributedText") = str(english ? "Cross" : "渡河");
        return self;
    }, "@36@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32");
    auto location = stub.add_class("MapLocation", base);
    method(location, "descriptiveName", [](Id, Sel) { return str("Tower"); });
    method(location, "alternativeDescription", [](Id, Sel) { return str("旧塔"); });
    for (auto slot : {&game.zh, &game.en}) {
        auto dict = *slot = object();
        dict->dictionary["locations"] = dict->dictionary["tower"] = dict;
        property(dict, "allKeys") = array({str("tower")});
        dict->dictionary["descriptiveName"] = str(dict == game.zh ? "塔楼" : "Tower");
        dict->dictionary["ancientDescriptiveName"] = str(dict == game.zh ? "旧塔" : "Old Tower");
    }
}

void advance(int i) {
    property(scene.story, "currentLogicContext") = str("live" + std::to_string(i));
    SFH_REQUIRE(send(scene.story, "processNewChunkWithStitch:silently:", turns[i].entry, 0) == turns[i].chunk);
}
void restore(int i, List notes = {}) {
    auto chunk = turns[i].chunk;
    if (!notes.empty()) {
        chunk->dictionary["isCombatOnlyChunk"] = chunk;
        turns[i].array->items = std::move(notes);
    }
    SFH_REQUIRE(send(chunk, "initFromDictionary:usingInitialContext:story:", Id{}, str("initial"), scene.story) == chunk);
}
void build(int i, bool reuse = false, bool copy = false) {
    auto& t = turns[i];
    auto source = copy ? array(t.array->items) : t.array;
    t.views = send(scene.content, make_views, source, reuse ? t.view : nullptr);
    t.view = t.views->items.front();
}
void toggle(LocaleState& locale) {
    scene.layout.clear();
    scene.order.clear();
    locale.toggle();
    locale.poll_refresh_on_main_thread();
}
struct Story {
    Files files;
    Routes routes;
    LocaleState& locale = routes.locale;
    std::optional<UiTextHookState> ui;
    Story(std::string en = {}, std::string zh = "{}") {
        write_pak(files.main, {{"s1_stub/FightScenes/beggar_tutorial.json", zh}, {"s1_stub/Sorcery1.inkcontent", "zh ink"},
            {"s1_stub/Sorcery1.json", "zh JSON"}, {"s1_stub/map.json", "zh map"},
            {"ui-strings.tsv", "exact\tCross\t渡河\nexact\tPerfect punch-up!\t漂亮的对拳！\n"
                               "exact\t@[round1]Strike\t@[round1]出击\nexact\t@[round2]Parry\t@[round2]格挡\n"}});
        setup_knot(routes.stub);
        setup_scene(routes.stub);
        game.original->text = en;
        const auto pak = open_locale_pak(files.main);
        ui.emplace(routes.api, routes.labels, files.root, false, &locale, pak);
        routes.start(pak, nullptr, &*ui);
        route("s1_stub.obb");
        SFH_REQUIRE(read("Sorcery1.json") == game.external);
        send<void>(game.root, "commonInitWithDictionary:", game.zh);
    }
    ~Story() {
        routes.stop(&*ui);
        SFH_REQUIRE(localized_map_title(str("Tower"), LocaleMode::zh) == str("Tower"));
    }
};
SFH_TEST(pak_route_refreshes_root_knot_before_ui_and_at_story_entry_points) {
    Story test;
    Id ranges{};
    SFH_REQUIRE(test.locale.register_refresh_listener(&ranges, [](void* context, LocaleMode) noexcept {
        *static_cast<Id*>(context) = game.root->fields[2];
    }));
    SFH_REQUIRE(send(game.root, "stitchNamed:", str("name")) == game.zh && game.root->fields[1] == game.mapped);
    toggle(test.locale);
    SFH_REQUIRE(ranges == str("en ranges") && game.root->fields[0] == game.en && game.root->fields[1] == game.ink);
    SFH_REQUIRE(game.parses == 1 && game.clears == 1 && game.delegates == 2);
    test.locale.toggle();
    SFH_REQUIRE(send(game.root, "buildingBlockWithName:", str("name")) == game.zh);
    SFH_REQUIRE(game.root->fields[2] == str("zh ranges") && game.root->fields[1] == game.mapped);
    test.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(ranges == game.root->fields[2] && game.clears == 2);
    test.locale.toggle();
    SFH_REQUIRE(send(game.root, "stitchNamed:", str("name")) == game.en);
    SFH_REQUIRE(game.parses == 1 && game.clears == 3 && game.delegates == 2);
    send<void>(game.root, "dealloc");
    toggle(test.locale);
    SFH_REQUIRE(game.clears == 3 && game.deallocs == 2);
    test.locale.unregister_refresh_listener(&ranges);
}
SFH_TEST(pak_route_replays_live_and_saved_history_in_both_binding_orders) {
    for (auto [saved, content_first] : {std::pair{false, false}, {true, false}, {true, true}}) {
        Story test;
        const auto show = [] { send<void>(scene.options, "createOptionViewsForChunk:width:", turns[2].chunk, 300.f); };
        if (saved) {
            scene.history = 3;
            turns[1].chunk->fields[0] = nullptr;
            if (!content_first) show();
        }
        for (int i = 0; i < 3; ++i) {
            if (!saved) advance(i);
            build(i, i == 1);
            turns[i].second = send(scene.other, make_views, turns[i].array, Id{});
        }
        if (!saved || content_first) show();
        property(scene.marker, "userInfo") = property(turns[2].option, "linkPath");
        send<void>(scene.marker, "setTitle:", line(2, false));
        for (int pass = 1; pass <= 3; ++pass) {
            toggle(test.locale);
            bool en = pass % 2 == 1;
            SFH_REQUIRE((scene.order == std::vector<int>{0, 1, 2}));
            for (int i = 0; i < 3; ++i) {
                SFH_REQUIRE(body(i) == line(i, en) && turns[i].second->items.front()->fields[0] == body(i));
                auto expected = saved ? (i ? "after" + std::to_string(i - 1) : "initial") : "live" + std::to_string(i) + " copy";
                SFH_REQUIRE(turns[i].chunk->fields[3] == str(expected + " copy"));
            }
            for (auto views : {turns[1].views, turns[1].second}) SFH_REQUIRE(views->items.back()->fields[0] == line(5, en));
            SFH_REQUIRE(title(turns[1].view) == line(0, en) && title(turns[2].option) == line(2, en));
            SFH_REQUIRE(title(scene.button) == line(2, en) && title(scene.marker) == line(2, en));
            SFH_REQUIRE(scene.sizes == pass && scene.second_sizes == pass && scene.restyles == pass);
        }
        SFH_REQUIRE(scene.changes == 12 && scene.labels == 12 && scene.sequences == 3);
        const auto hide = [](unsigned n) { send<void>(scene.content, "removeContentInRange:", Range{0, n}); };
        hide(1);
        send<void>(scene.other, "dealloc");
        SFH_REQUIRE(!turns[0].chunk->releases);
        toggle(test.locale);
        SFH_REQUIRE(body(0) == line(0, true) && body(1) == line(1, false) && title(turns[1].view) == line(0, false));
        SFH_REQUIRE(scene.sizes == 4 && scene.second_sizes == 3 && turns[1].second->items.front()->fields[0] == line(1, true));
        hide(3);
        if (!saved) SFH_REQUIRE(turns[0].chunk->releases == 1 && !turns[1].chunk->releases);
        hide(1);
        if (!saved) SFH_REQUIRE(turns[1].chunk->releases == 1 && !turns[2].chunk->releases);
        for (auto view : {scene.content, scene.options, scene.marker, scene.story}) send<void>(view, "dealloc");
        toggle(test.locale);
        SFH_REQUIRE(scene.order.empty() && scene.restyles == 4);
    }
}
SFH_TEST(pak_route_switches_five_turns_with_saved_and_live_choices_simple_views_and_map) {
    Story test;
    auto map = object(&runtime().classes.at("MapLocation").cls);
    SFH_REQUIRE(send(map, "descriptiveName") == str("塔楼") && send(map, "alternativeDescription") == str("旧塔"));
    SFH_REQUIRE(localized_map_title(str("Old Tower"), LocaleMode::zh) == str("旧塔"));
    send(scene.story, "initFromStoryJson:data:", Id{}, Id{});
    scene.history = 2;
    scene.shorter = true;
    turns[1].array->items = {line(1, false), scene.custom, object(), line(5, false)};
    build(0);
    build(1, true);
    toggle(test.locale);
    SFH_REQUIRE(body(0) == line(0, true) && body(1) == line(1, true));
    SFH_REQUIRE(title(turns[1].view) == line(0, true) && title(turns[1].option) == line(1, false));
    toggle(test.locale);
    for (int i = 1; i < 5; ++i) {
        if (i > 1) {
            send<void>(scene.parent, "storyOptionIndexWasChosen:", 0);
            advance(i);
            send<void>(scene.parent, "choiceTransitionWithOptionIndex:newChunkContent:extraViewCreation:", 0, turns[i].chunk, Id{});
            build(i, true, i == 4);
        }
        send<void>(scene.options, "createOptionViews:width:", property(turns[i].chunk, "options"), 300.f);
        if (i > 1) toggle(test.locale);
        toggle(test.locale);
        SFH_REQUIRE(title(turns[i].option) == line(i, true) && title(scene.button) == line(i, true));
    }
    SFH_REQUIRE(scene.invalidations && send(map, "alternativeDescription") == str("Old Tower"));
    SFH_REQUIRE(localized_map_title(str("塔楼"), LocaleMode::en) == str("Tower"));
    scene.longer = true;
    send<void>(scene.content, "appendStringContent:", str(" + tail"));
    auto simple = send(receiver(&runtime().classes.at("SimpleChunkView").cls), "alloc");
    SFH_REQUIRE(send(simple, simple_init, Frame{}, turns[4].chunk, str("color"), 1) == simple);
    const std::vector<Sel> layout{sel("allowLayoutUpdate"), sel("setNeedsLayout"), sel("layoutSubviews"), sel("setNeedsLayout"),
        sel("layoutSubviews"), sel("setNeedsLayout"), sel("layoutSubviews"), sel("updateContentSize")};
    for (bool en : {false, true, false, true}) {
        toggle(test.locale);
        for (int i = 1; i < 5; ++i) SFH_REQUIRE(title(turns[i].view) == line(i - 1, en));
        SFH_REQUIRE(body(0) == line(0, en) && body(2) == line(2, en));
        SFH_REQUIRE(body(1) == line(1, true) && turns[1].views->items.back()->fields[0] == line(5, true));
        SFH_REQUIRE(body(3) == (en ? str("Fourth<br><br>Sequence") : line(3, false)));
        SFH_REQUIRE(body(4) == str(line(4, en)->text + " + tail") && scene.layout == layout);
        SFH_REQUIRE(simple->fields[0]->fields[0] == line(4, en));
        SFH_REQUIRE(simple->fields[1]->items[0]->fields[1]->fields[0] == str(en ? "Cross" : "渡河"));
    }
    send<void>(scene.options, "createOptionViewsWithTitles:", str("Cross"));
    for (auto text : {"渡河", "Cross"}) {
        toggle(test.locale);
        SFH_REQUIRE(title(scene.button) == str(text) && title(turns[4].option) == line(4, true));
    }
    send<void>(simple, "dealloc");
    toggle(test.locale);
    SFH_REQUIRE(simple->fields[0]->fields[0] == line(4, true));
}

constexpr auto strike = "@[round1]出击";
constexpr auto parry = "@[round2]格挡";
void check_rounds(int i, const List& expected) {
    SFH_REQUIRE(turns[i].array->items == expected);
    for (size_t j = 0; j < expected.size(); ++j) SFH_REQUIRE(turns[i].views->items[j]->fields[0] == expected[j]);
}
SFH_TEST(pak_route_saved_combat_recovers_rounds_without_runtime_pairs) {
    std::string enemy_json = R"({"name":"Beggar",
        "endText":{"victorious":"The Beggar falls."},
        "situationContent":{
            "opening":{"plays":{"playerLines":{"defend":[["You defend.<br>"]]},"monsterLines":{"defend":[[[{"tag":["The monster"]}," ",{"condition":"Draw","then":"blocks.","otherwise":"wins."}]]]}}},
            "monstersPlan":{"plays":{"monsterLines":{"strong":[[[{"sequence":["<t>Attack!</t>","<t>Defend!</t>"]}]]]}}}
        }})";
    std::string localized_enemy_json = R"({"name":"乞丐",
        "endText":{"victorious":"乞丐倒下了。"},
        "situationContent":{
            "opening":{"plays":{"playerLines":{"defend":[["你防守。<br>"]]},"monsterLines":{"defend":[[[{"tag":["The monster"]},{"condition":"Draw","then":"格挡。","otherwise":"赢了。"}]]]}}},
            "monstersPlan":{"plays":{"monsterLines":{"strong":[[[{"sequence":["<t>进攻！</t>","<t>防守！</t>"]}]]]}}}
        }})";
    std::string saved[]{"  你防守。<Br>  乞丐格挡。", "<T>防守！</t>", "乞丐倒下了。<Br><i>损失了否点体力。漂亮的对拳！</i>"};
    const bool sample = GetEnvironmentVariableW(L"SFH_SAVED_REPORT_SAMPLE", nullptr, 0) != 0;
    if (sample) for (auto field : {&enemy_json, &localized_enemy_json, &saved[0], &saved[1], &saved[2]})
        std::getline(std::cin, *field, '\0');
    Story test(enemy_json, localized_enemy_json);
    scene.history = 1;
    auto chunk = turns[0].chunk;
    chunk->dictionary["combat"] = chunk->dictionary["enemyData"] = chunk;
    chunk->dictionary["ref"] = str("beggar_tutorial");
    restore(0, {str(saved[0]), str(saved[1]), str(saved[2])});
    build(0);
    toggle(test.locale);
    const auto english = turns[0].array->items;
    const char* fragments[]{"The round is a stalemate.", "Prepare to defend!", "collapses into the dirt."};
    for (int i = 0; i < 3; ++i) {
        const auto& text = english[i]->text;
        if (sample) std::cout << text << '\n';
        SFH_REQUIRE(text != saved[i] && text.find("乞丐") == text.npos);
        if (sample) SFH_REQUIRE(text.find(fragments[i]) != text.npos);
    }
    if (!sample) SFH_REQUIRE(english[0] == str("You defend.<br> The Beggar blocks.") && english[1] == str("<t>Defend!</t>"));
    SFH_REQUIRE(english[2]->text.ends_with("<br><i>No stamina lost. Perfect punch-up!</i>"));
    check_rounds(0, english);
    toggle(test.locale);
    const auto corrected = turns[0].array->items;
    SFH_REQUIRE(corrected[0] == str(saved[0]) && corrected[1] == str(saved[1]));
    SFH_REQUIRE(corrected[2]->text.ends_with("<i>未损失体力。漂亮的对拳！</i>"));
    check_rounds(0, corrected);
    for (auto expected : {english, corrected}) {
        toggle(test.locale);
        check_rounds(0, expected);
    }
    SFH_REQUIRE(scene.order.empty() && scene.replacements == 12 && scene.changes == 12);
}
SFH_TEST(pak_route_remembered_rounds_sync_combat_before_and_after_binding_the_full_array) {
    Story test;
    const List en{str("@[round1]Dodge"), str("@[round2]Block"), str("@[round3]Riposte")};
    const List zh{str("@[round1]闪避"), str("@[round2]防御"), str("@[round3]反击")};
    for (int i = 0; i < 3; ++i) remember_ui_pair(en[i]->text, zh[i]->text);
    scene.history = 1;
    restore(0, zh);
    for (int i : {0, 1}) {
        turns[i + 2].array->items = {zh[i]};
        build(i + 2);
    }
    for (int pass = 1; pass <= 4; ++pass) {
        if (pass == 3) build(0);
        toggle(test.locale);
        const auto& expected = pass % 2 ? en : zh;
        SFH_REQUIRE(turns[0].array->items == expected && scene.replacements == 3 * pass);
        for (int i : {0, 1}) SFH_REQUIRE(body(i + 2) == expected[i] && turns[i + 2].array->items.front() == zh[i]);
        if (pass >= 3) check_rounds(0, expected);
        SFH_REQUIRE(scene.sizes == pass && scene.order.empty());
    }
    SFH_REQUIRE(scene.changes == 14);
}
SFH_TEST(pak_route_live_combat_keeps_initial_and_appended_rounds_when_history_changes) {
    Story test;
    advance(0);
    turns[0].chunk->dictionary["isCombatOnlyChunk"] = scene.story;
    auto& notes = turns[0].array->items;
    notes = {str(strike)};
    build(0);
    send<void>(scene.content, "appendStringContent:", str(parry));
    auto joined = str(std::string(strike) + parry);
    notes = {joined};
    body(0) = joined;
    for (auto expected : {str("@[round1]Strike@[round2]Parry"), joined}) {
        toggle(test.locale);
        SFH_REQUIRE(body(0) == expected && scene.order.empty() && notes.front() == joined && !scene.replacements);
    }
    SFH_REQUIRE(scene.changes == 2 && scene.sizes == 2);
}
SFH_TEST(pak_route_restored_combat_switches_only_paired_notes_and_resumes_story_choices) {
    Story test;
    scene.history = 5;
    auto unknown = str("@[round3]Unpaired");
    turns[4].chunk->dictionary["isDiceScratchChunk"] = scene.story;
    turns[4].array->items = {str(parry)};
    send<void>(turns[2].chunk, "evaluateBuildingBlock:", str("Item"));
    title(turns[2].view) = line(0, false);
    title(turns[3].view) = line(2, false);
    for (int i = 0; i < 5; ++i) {
        restore(i, i == 1 ? List{str(strike), scene.custom, unknown, str(parry)} : List{});
        build(i, i == 2 || i == 3);
    }
    for (bool en : {true, false}) {
        toggle(test.locale);
        check_rounds(1, {str(en ? "@[round1]Strike" : strike), scene.custom, unknown, str(en ? "@[round2]Parry" : parry)});
        SFH_REQUIRE((scene.order == std::vector<int>{0, 2, 3} && turns[2].chunk->fields[3] == str("after1 copy")));
        SFH_REQUIRE(title(turns[2].view) == line(0, false) && title(turns[3].view) == line(2, en));
        SFH_REQUIRE(body(2) == line(2, en) && body(4) == str(en ? "@[round2]Parry" : parry));
        SFH_REQUIRE(turns[2].array->items.front() == str("Item") && turns[4].array->items.front() == str(parry));
        SFH_REQUIRE(scene.sizes == (en ? 1 : 2) && scene.changes == scene.sizes * 6 && scene.replacements == scene.sizes * 2);
    }
}
SFH_TEST(pak_route_preserves_hidden_dice_spells_custom_items_and_nested_evaluations) {
    Story test;
    advance(0);
    auto dice = turns[0].chunk;
    dice->dictionary["isDiceScratchChunk"] = dice;
    send<void>(dice, "removeAllContent");
    send<void>(dice, add_text, str("Unpaired"), 1);
    dice->dictionary.clear();
    build(0);
    send<void>(scene.content, "removeContentInRange:", Range{0, 1});
    advance(1);
    turns[1].array->items.clear();
    send<void>(turns[1].chunk, add_text, str("Spell"), 0);
    advance(2);
    build(2);
    advance(3);
    turns[3].chunk->fields[0] = str("start");
    send<void>(turns[2].chunk, "processResult");
    build(3);
    advance(4);
    turns[4].array->items = {str("Item")};
    send<void>(turns[4].chunk, "appendCustomContent:", scene.custom);
    for (int i : {4, 0, 1}) build(i);
    toggle(test.locale);
    SFH_REQUIRE((scene.order == std::vector<int>{2, 3} && turns[2].chunk->fields[3] == str("live2 copy copy")));
    SFH_REQUIRE(body(0) == str("Unpaired") && body(1) == str("Spell") && body(4) == str("Item"));
    SFH_REQUIRE(scene.changes == 2 && body(2) == line(2, true) && body(3) == line(3, true));
    SFH_REQUIRE(turns[4].array->items.back() == scene.custom && !scene.replacements);
}
SFH_TEST(pak_route_unbound_item_array_and_incomplete_or_blank_replay) {
    Story test;
    advance(0);
    turns[0].chunk->fields[0] = str("start");
    send<void>(turns[0].chunk, "evaluateBuildingBlock:", str(strike));
    build(0);
    turns[4].array->items = {str("Item"), str(strike)};
    build(4, false, true);
    for (auto expected : {"@[round1]Strike", strike}) {
        toggle(test.locale);
        SFH_REQUIRE(body(0) == str(expected) && body(4) == str("Item") && turns[4].views->items.back()->fields[0] == str(expected));
    }
    SFH_REQUIRE(scene.changes == 4 && scene.sizes == 2 && !scene.replacements);
    SFH_REQUIRE(turns[0].array->items.front() == str(strike));
    send<void>(scene.content, "removeContentInRange:", Range{0, 3});
    advance(1);
    build(1);
    auto en = str("Cross");
    const List results[]{{}, {en}, {en, str(" \t\n")}, {str(""), en}};
    for (const auto& result : results) {
        scene.replay = &result;
        toggle(test.locale);
        SFH_REQUIRE(scene.order == std::vector<int>{1} && scene.changes == 4 && scene.sizes == 2);
    }
}
} // namespace
} // namespace sfh::test
