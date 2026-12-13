#include "sfh/story_branch_hook.h"
#include "sfh/native_json.h"
#include "sfh/runtime_layouts.h"
#include "test_framework.h"

#include <Windows.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

template <typename Function>
sfh::Imp as_imp(Function value) {
    static_assert(sizeof(Function) == sizeof(sfh::Imp));
    return std::bit_cast<sfh::Imp>(value);
}

struct FakeClass { const char* name; FakeClass* superclass; std::size_t size; };
struct FakeSelector { const char* name; };
struct FakeMethod { FakeClass* owner; FakeSelector* selector; const char* encoding; sfh::Imp imp; };
struct FakeIvar { FakeClass* owner; const char* name; const char* encoding; std::ptrdiff_t offset; };

enum class Kind { string, array_storage, array_element, literal, logic, condition, divert, chunk };
struct Object {
    FakeClass* cls{};
    Kind kind{};
    std::string text;
    std::vector<Object*> items;
    Object* link{};
    Object* alternate{};
    Object* emitted{};
    Object* executed{};
    bool choose_then{};
    unsigned original_calls{};
    unsigned path_reads{};
    unsigned utf8_reads{};
    unsigned references{1};
};

FakeClass ns_object{"NSObject", nullptr, 4};
FakeClass ns_string{"NSString", &ns_object, 4};
FakeClass ns_string_meta{"NSStringMeta", &ns_object, 4};
FakeClass ns_mutable_string{"NSMutableString", &ns_string, 4};
FakeClass ns_array{"NSArray", &ns_object, 4};
FakeClass ink_content{"INKContentElement", &ns_object, 4};
FakeClass ink_array{"INKArrayContentElement", &ink_content, 8};
FakeClass ink_literal{"INKLiteralValueContentElement", &ink_content, 4};
FakeClass ink_logic{"INKLogicLiteralValue", &ns_object, 4};
FakeClass ink_condition{"INKConditionContentElement", &ink_content, 4};
FakeClass ink_divert{"INKDivertContentElement", &ink_content, 4};
FakeClass ink_chunk{"INKStoryChunk", &ns_object, 4};

std::array<FakeSelector, 20> selectors{{
    {"evaluateInChunk:"}, {"appendString:"}, {"contentValue"}, {"value"},
    {"condition"}, {"then"}, {"otherwise"}, {"destinationPath"},
    {"currentEvaluatedString"}, {"count"}, {"objectAtIndex:"}, {"UTF8String"},
    {"stringWithUTF8String:"}, {"retain"}, {"release"}, {"setString:"}, {"path"},
    {"sentinel"}, {"length"}, {"characterAtIndex:"}}};

FakeIvar content_array_ivar{&ink_array, "_contentArray", "@", 4};
std::vector<FakeMethod> methods;
std::vector<Object*> objects;
std::vector<Object*> appended_objects;
Object factory_string;
unsigned set_string_calls{};
unsigned set_fail_after{};

FakeSelector* selector(std::string_view name) {
    for (auto& value : selectors) if (value.name == name) return &value;
    return nullptr;
}

FakeMethod* direct_method(FakeClass* cls, FakeSelector* command) {
    for (auto& method : methods) {
        if (method.owner == cls && method.selector == command) return &method;
    }
    return nullptr;
}

FakeMethod* inherited_method(FakeClass* cls, FakeSelector* command) {
    for (auto* current = cls; current; current = current->superclass) {
        if (auto* method = direct_method(current, command)) return method;
    }
    return nullptr;
}

Object* object(sfh::ObjcId value) { return reinterpret_cast<Object*>(value); }
sfh::ObjcId objc(Object* value) { return reinterpret_cast<sfh::ObjcId>(value); }
FakeClass* cls(sfh::ObjcClass value) { return reinterpret_cast<FakeClass*>(value); }
sfh::ObjcClass objc(FakeClass* value) { return reinterpret_cast<sfh::ObjcClass>(value); }
FakeSelector* sel(sfh::Selector value) { return reinterpret_cast<FakeSelector*>(value); }
sfh::Selector objc(FakeSelector* value) { return reinterpret_cast<sfh::Selector>(value); }
FakeMethod* method(sfh::ObjcMethod value) { return reinterpret_cast<FakeMethod*>(value); }
sfh::ObjcMethod objc(FakeMethod* value) { return reinterpret_cast<sfh::ObjcMethod>(value); }

using EvalFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
using AppendFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);

void invoke_append(Object* chunk, Object* text) {
    const auto command = selector("appendString:");
    const auto* target = inherited_method(chunk->cls, command);
    std::bit_cast<AppendFn>(target->imp)(objc(chunk), objc(command), objc(text));
}

void invoke_evaluate(Object* value, Object* chunk) {
    auto* target = inherited_method(value->cls, selector("evaluateInChunk:"));
    std::bit_cast<EvalFn>(target->imp)(objc(value), objc(selector("evaluateInChunk:")), objc(chunk));
}

void original_array(sfh::ObjcId self, sfh::Selector, sfh::ObjcId chunk) {
    auto* value = object(self);
    ++value->original_calls;
    for (auto* child : value->link->items) invoke_evaluate(child, object(chunk));
}

void original_literal(sfh::ObjcId self, sfh::Selector, sfh::ObjcId chunk) {
    auto* value = object(self);
    ++value->original_calls;
    auto* text = value->emitted ? value->emitted : value->link->link;
    invoke_append(object(chunk), text);
}

void original_condition(sfh::ObjcId self, sfh::Selector, sfh::ObjcId chunk) {
    auto* value = object(self);
    ++value->original_calls;
    invoke_evaluate(value->executed ? value->executed :
                    (value->choose_then ? value->link : value->alternate), object(chunk));
}

void original_divert(sfh::ObjcId self, sfh::Selector, sfh::ObjcId) {
    ++object(self)->original_calls;
}

void original_append(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text) {
    auto* chunk = object(self);
    chunk->link->text += object(text)->text;
    appended_objects.push_back(object(text));
}

sfh::ObjcId content_value(sfh::ObjcId self, sfh::Selector) { return objc(object(self)->link); }
sfh::ObjcId value(sfh::ObjcId self, sfh::Selector) { return objc(object(self)->link); }
sfh::ObjcId condition_value(sfh::ObjcId self, sfh::Selector) { return objc(object(self)->emitted); }
sfh::ObjcId then_value(sfh::ObjcId self, sfh::Selector) { return objc(object(self)->link); }
sfh::ObjcId otherwise_value(sfh::ObjcId self, sfh::Selector) { return objc(object(self)->alternate); }
sfh::ObjcId destination(sfh::ObjcId self, sfh::Selector) { return objc(object(self)->link); }
sfh::ObjcId current_string(sfh::ObjcId self, sfh::Selector) { return objc(object(self)->link); }
sfh::ObjcId path_value(sfh::ObjcId self, sfh::Selector) {
    ++object(self)->path_reads;
    return objc(object(self)->emitted);
}
unsigned array_count(sfh::ObjcId self, sfh::Selector) {
    return static_cast<unsigned>(object(self)->items.size());
}
sfh::ObjcId array_at(sfh::ObjcId self, sfh::Selector, unsigned index) {
    const auto& values = object(self)->items;
    return index < values.size() ? objc(values[index]) : nullptr;
}
const char* utf8(sfh::ObjcId self, sfh::Selector) {
    ++object(self)->utf8_reads;
    return object(self)->text.c_str();
}

unsigned utf16_length(sfh::ObjcId self, sfh::Selector) {
    const auto& text = object(self)->text;
    if (text.empty()) return 0;
    return static_cast<unsigned>(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0));
}

std::uint16_t utf16_character_at(sfh::ObjcId self, sfh::Selector, unsigned index) {
    const auto& text = object(self)->text;
    std::wstring units(utf16_length(self, nullptr), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), units.data(), static_cast<int>(units.size()));
    return static_cast<std::uint16_t>(units.at(index));
}
sfh::ObjcId make_string(sfh::ObjcId, sfh::Selector, const char* text) {
    factory_string = {&ns_string, Kind::string, text ? text : ""};
    objects.push_back(&factory_string);
    return objc(&factory_string);
}
sfh::ObjcId retain_object(sfh::ObjcId self, sfh::Selector) {
    ++object(self)->references;
    return self;
}
void release_object(sfh::ObjcId self, sfh::Selector) { --object(self)->references; }
void set_string(sfh::ObjcId self, sfh::Selector, sfh::ObjcId replacement) {
    ++set_string_calls;
    object(self)->text = object(replacement)->text;
}
void sentinel(sfh::ObjcId, sfh::Selector, sfh::ObjcId) {}

sfh::ObjcClass get_class(const char* name) {
    const std::string_view value{name ? name : ""};
    for (auto* candidate : std::array{&ns_object, &ns_string, &ns_mutable_string, &ns_array,
                                      &ink_content, &ink_array, &ink_literal, &ink_logic,
                                      &ink_condition, &ink_divert, &ink_chunk}) {
        if (candidate->name == value) return objc(candidate);
    }
    return nullptr;
}
sfh::Selector register_selector(const char* name) { return objc(selector(name ? name : "")); }
sfh::ObjcMethod get_method(sfh::ObjcClass value, sfh::Selector command) {
    return objc(inherited_method(cls(value), sel(command)));
}
sfh::ObjcClass get_superclass(sfh::ObjcClass value) { return objc(cls(value)->superclass); }
sfh::Imp get_imp(sfh::ObjcMethod value) { return value ? method(value)->imp : nullptr; }
const char* get_encoding(sfh::ObjcMethod value) { return value ? method(value)->encoding : nullptr; }
sfh::Imp set_imp(sfh::ObjcMethod value, sfh::Imp replacement) {
    if (!value || (set_fail_after && --set_fail_after == 0)) return nullptr;
    return std::exchange(method(value)->imp, replacement);
}
sfh::ObjcClass object_class(sfh::ObjcId value) {
    if (value == reinterpret_cast<sfh::ObjcId>(&ns_string)) return objc(&ns_string_meta);
    return value ? objc(object(value)->cls) : nullptr;
}
sfh::ObjcIvar get_ivar(sfh::ObjcClass value, const char* name) {
    return cls(value) == &ink_array && std::string_view{name ? name : ""} == "_contentArray"
        ? reinterpret_cast<sfh::ObjcIvar>(&content_array_ivar) : nullptr;
}
std::ptrdiff_t ivar_offset(sfh::ObjcIvar value) {
    return reinterpret_cast<FakeIvar*>(value)->offset;
}
const char* ivar_encoding(sfh::ObjcIvar value) {
    return reinterpret_cast<FakeIvar*>(value)->encoding;
}
sfh::ObjcId object_ivar(sfh::ObjcId self, sfh::ObjcIvar) { return objc(object(self)->link); }
std::size_t class_size(sfh::ObjcClass value) { return cls(value)->size; }
sfh::Imp lookup(sfh::ObjcId receiver, sfh::Selector command) {
    if (!receiver) return nullptr;
    auto* receiver_class = receiver == reinterpret_cast<sfh::ObjcId>(&ns_string)
        ? &ns_string_meta : object(receiver)->cls;
    auto* target = inherited_method(receiver_class, sel(command));
    return target ? target->imp : nullptr;
}

sfh::RuntimeApi fake_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &get_class;
    api.sel_registerName = &register_selector;
    api.class_getInstanceMethod = &get_method;
    api.class_getSuperclass = &get_superclass;
    api.method_getImplementation = &get_imp;
    api.method_getTypeEncoding = &get_encoding;
    api.method_setImplementation = &set_imp;
    api.object_getClass = &object_class;
    api.class_getInstanceVariable = &get_ivar;
    api.ivar_getOffset = &ivar_offset;
    api.ivar_getTypeEncoding = &ivar_encoding;
    api.object_getIvar = &object_ivar;
    api.class_getInstanceSize = &class_size;
    api.objc_msg_lookup = &lookup;
    return api;
}

void reset_runtime() {
    objects.clear();
    appended_objects.clear();
    set_string_calls = 0;
    set_fail_after = 0;
    methods = {
        {&ink_array, selector("evaluateInChunk:"), "v12@0:4@8", as_imp(&original_array)},
        {&ink_literal, selector("evaluateInChunk:"), "v12@0:4@8", as_imp(&original_literal)},
        {&ink_condition, selector("evaluateInChunk:"), "v12@0:4@8", as_imp(&original_condition)},
        {&ink_divert, selector("evaluateInChunk:"), "v12@0:4@8", as_imp(&original_divert)},
        {&ink_chunk, selector("appendString:"), "v12@0:4@8", as_imp(&original_append)},
        {&ink_literal, selector("contentValue"), "@8@0:4", as_imp(&content_value)},
        {&ink_logic, selector("value"), "@8@0:4", as_imp(&value)},
        {&ink_condition, selector("condition"), "@8@0:4", as_imp(&condition_value)},
        {&ink_condition, selector("then"), "@8@0:4", as_imp(&then_value)},
        {&ink_condition, selector("otherwise"), "@8@0:4", as_imp(&otherwise_value)},
        {&ink_divert, selector("destinationPath"), "@8@0:4", as_imp(&destination)},
        {&ink_chunk, selector("currentEvaluatedString"), "@8@0:4", as_imp(&current_string)},
        {&ink_content, selector("path"), "@8@0:4", as_imp(&path_value)},
        {&ns_array, selector("count"), "I8@0:4", as_imp(&array_count)},
        {&ns_array, selector("objectAtIndex:"), "@12@0:4I8", as_imp(&array_at)},
        {&ns_string, selector("UTF8String"), "r*8@0:4", as_imp(&utf8)},
        {&ns_string, selector("retain"), "@8@0:4", as_imp(&retain_object)},
        {&ns_string, selector("release"), "Vv8@0:4", as_imp(&release_object)},
        {&ns_mutable_string, selector("setString:"), "v12@0:4@8", as_imp(&set_string)},
        {&ns_string_meta, selector("stringWithUTF8String:"), "@12@0:4r*8", as_imp(&make_string)},
        {&ink_content, selector("sentinel"), "v12@0:4@8", as_imp(&original_divert)},
    };
}

class TempDirectory {
public:
    TempDirectory() {
        std::array<wchar_t, MAX_PATH> root{};
        std::array<wchar_t, MAX_PATH> name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(root.size()), root.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(root.data(), L"sbh", 0, name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(name.data(), error));
        SFH_REQUIRE(std::filesystem::create_directory(name.data(), error));
        path_ = name.data();
    }
    ~TempDirectory() { std::error_code error; std::filesystem::remove_all(path_, error); }
    std::filesystem::path path_;
};

constexpr std::string_view registry_hash =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

std::shared_ptr<const sfh::RuntimeLayouts> load_layouts(bool punctuated_edges = false) {
    TempDirectory temp;
    const auto path = temp.path_ / L"runtime-layouts.json";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << "{\"schema_version\":3,\"registry_sha256\":\"" << registry_hash << "\",\"layouts\":["
        "{\"backend\":\"branch-flush-v1\",\"layout_id\":\"body\","
        "\"parent_runtime_path\":\"s2/stitches/body/content\",\"window\":[0,2],"
        "\"source_fingerprint\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
        "\"hook_contract_id\":\"sorcery-branch-flush-hook-contract/v1\",\"captures\":["
        "{\"id\":\"/content/0\",\"kind\":\"slot\",\"path\":\"/content/0\",\"slot\":1,"
        "\"expected_text\":\"A\",\"expected_utf8_sha256\":\"559aead08264d5795d3909718cdd05abd49572e84fe55590eef31a88a08fdffd\"},"
        "{\"id\":\"/content/1/then/0\",\"kind\":\"slot\",\"path\":\"/content/1/then/0\",\"slot\":2,"
        "\"expected_text\":\"B\",\"expected_utf8_sha256\":\"df7e70e5021544f4834bbee64a9e3789febc4be81470df629cad6ddb03320a5c\"},"
        "{\"id\":\"/content/1/otherwise/0\",\"kind\":\"slot\",\"path\":\"/content/1/otherwise/0\",\"slot\":3,"
        "\"expected_text\":\"C\",\"expected_utf8_sha256\":\"6b23c0d5f35d1b11f9b683f0b0a617355deb11277d91ae091d399c655b87940d\"}],"
        "\"branches\":[{\"id\":\"/content/1/otherwise\",\"required_captures\":[\"/content/0\",\"/content/1/otherwise/0\"],"
        "\"operations\":[{\"kind\":\"slot\",\"capture\":\"/content/1/otherwise/0\"},{\"kind\":\"literal\",\"text\":\"，。\"},{\"kind\":\"slot\",\"capture\":\"/content/0\"}],\"tail_diverts\":[]},"
        "{\"id\":\"/content/1/then\",\"required_captures\":[\"/content/0\",\"/content/1/then/0\"],"
        "\"operations\":["
        << (punctuated_edges ? "{\"kind\":\"literal\",\"text\":\"。\"}," : "")
        << "{\"kind\":\"slot\",\"capture\":\"/content/1/then/0\"},{\"kind\":\"literal\",\"text\":\"，。\"},{\"kind\":\"slot\",\"capture\":\"/content/0\"}"
        << (punctuated_edges ? ",{\"kind\":\"literal\",\"text\":\"她？\"}" : "")
        << "],"
        "\"tail_diverts\":[{\"path\":\"/content/1/then/1\",\"destination\":\"exit/a\"}]}]}]}";
    output.close();
    auto loaded = sfh::load_runtime_layouts_v3(path, registry_hash, {});
    SFH_REQUIRE(loaded.ok());
    return std::make_shared<const sfh::RuntimeLayouts>(std::move(*loaded.value));
}

std::shared_ptr<const sfh::RuntimeLayouts> load_empty_layouts() {
    TempDirectory temp;
    const auto path = temp.path_ / L"runtime-layouts.json";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << "{\"schema_version\":3,\"registry_sha256\":\"" << registry_hash
           << "\",\"layouts\":[]}";
    output.close();
    auto loaded = sfh::load_runtime_layouts_v3(path, registry_hash, {});
    SFH_REQUIRE(loaded.ok());
    return std::make_shared<const sfh::RuntimeLayouts>(std::move(*loaded.value));
}

std::shared_ptr<const sfh::RuntimeLayouts> load_branch_layouts(std::size_t count) {
    TempDirectory temp;
    const auto path = temp.path_ / L"runtime-layouts.json";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << "{\"schema_version\":3,\"registry_sha256\":\"" << registry_hash
           << "\",\"layouts\":[";
    constexpr std::string_view capture_hash =
        "559aead08264d5795d3909718cdd05abd49572e84fe55590eef31a88a08fdffd";
    for (std::size_t index{}; index != count; ++index) {
        if (index != 0) output << ',';
        const auto id = "branch-0" + std::to_string(index);
        output << "{\"backend\":\"branch-flush-v1\",\"layout_id\":\"" << id
               << "\",\"parent_runtime_path\":\"s2/stitches/body/" << id
               << "\",\"window\":[0,1],\"source_fingerprint\":\""
               << std::string(64, 'c')
               << "\",\"hook_contract_id\":\"sorcery-branch-flush-hook-contract/v1\","
                  "\"captures\":[{\"id\":\"/content/0\",\"kind\":\"slot\","
                  "\"path\":\"/content/0\",\"slot\":1,\"expected_text\":\"A\","
                  "\"expected_utf8_sha256\":\""
               << capture_hash
               << "\"}],\"branches\":[{\"id\":\"/branch\","
                  "\"required_captures\":[\"/content/0\"],\"operations\":[{"
                  "\"kind\":\"slot\",\"capture\":\"/content/0\"}],"
                  "\"tail_diverts\":[]}]}";
    }
    output << "]}";
    output.close();
    auto loaded = sfh::load_runtime_layouts_v3(path, registry_hash, {});
    SFH_REQUIRE(loaded.ok());
    return std::make_shared<const sfh::RuntimeLayouts>(std::move(*loaded.value));
}

struct Scene {
    Object a{&ns_string, Kind::string, "A"};
    Object b{&ns_string, Kind::string, "B"};
    Object c{&ns_string, Kind::string, "C"};
    Object exit{&ns_string, Kind::string, "exit/a"};
    Object parent_path{&ns_string, Kind::string, "s2/stitches/body/content"};
    Object predicate{&ns_string, Kind::string, "flag"};
    Object logic_a{&ink_logic, Kind::logic, {}, {}, &a};
    Object logic_b{&ink_logic, Kind::logic, {}, {}, &b};
    Object logic_c{&ink_logic, Kind::logic, {}, {}, &c};
    Object literal_a{&ink_literal, Kind::literal, {}, {}, &logic_a};
    Object literal_b{&ink_literal, Kind::literal, {}, {}, &logic_b};
    Object literal_c{&ink_literal, Kind::literal, {}, {}, &logic_c};
    Object divert{&ink_divert, Kind::divert, {}, {}, &exit};
    Object then_storage{&ns_array, Kind::array_storage, {}, {&literal_b, &divert}};
    Object else_storage{&ns_array, Kind::array_storage, {}, {&literal_c}};
    Object then_array{&ink_array, Kind::array_element, {}, {}, &then_storage};
    Object else_array{&ink_array, Kind::array_element, {}, {}, &else_storage};
    Object condition{&ink_condition, Kind::condition, {}, {}, &then_array, &else_array, &predicate,
                     nullptr, true};
    Object root_storage{&ns_array, Kind::array_storage, {}, {&literal_a, &condition}};
    Object root{&ink_array, Kind::array_element, {}, {}, &root_storage, {}, &parent_path};
    Object backing{&ns_mutable_string, Kind::string, {}};
    Object chunk{&ink_chunk, Kind::chunk, {}, {}, &backing};

    Scene() {
        objects = {&a, &b, &c, &exit, &parent_path, &predicate, &logic_a, &logic_b, &logic_c,
                   &literal_a, &literal_b, &literal_c, &divert, &then_storage, &else_storage,
                   &then_array, &else_array, &condition, &root_storage, &root, &backing, &chunk};
    }
};

struct Installed {
    Installed(std::shared_ptr<const sfh::RuntimeLayouts> layouts,
              std::filesystem::path trace_path = {}, const sfh::LocaleState* locale = nullptr)
        : api(fake_api()), bridge(api), transaction(api),
          hook(api, std::move(layouts), true, nullptr, {}, std::move(trace_path), locale) {
        prepared = hook.prepare(bridge, gate);
        staged = prepared && hook.stage(transaction);
        if (staged) gate.enable();
    }
    ~Installed() { gate.disable(); transaction.rollback(); gate.wait_idle(1000); hook.retire_after_rollback(); }
    sfh::RuntimeApi api; sfh::RuntimeBridge bridge; sfh::HookGate gate;
    sfh::HookTransaction transaction; sfh::StoryBranchHookState hook;
    bool prepared{}; bool staged{};
};

void run(Scene& scene) { invoke_evaluate(&scene.root, &scene.chunk); }

} // namespace

SFH_TEST(story_branch_hook_records_execution_and_deduplicates_branch_trace) {
    reset_runtime();
    TempDirectory temp;
    const auto trace_path = temp.path_ / L"branch-trace.jsonl";
    Scene scene;
    const auto layouts = load_layouts();
    {
        Installed installed{layouts};
        SFH_REQUIRE(installed.staged);
        run(scene);
        SFH_REQUIRE(scene.backing.text == "B。A");
        SFH_REQUIRE(!std::filesystem::exists(trace_path));
    }

    Installed installed{layouts, trace_path};
    SFH_REQUIRE(installed.staged);
    scene.backing.text.clear();
    run(scene);
    SFH_REQUIRE(scene.backing.text == "B。A");
    run(scene);

    Object wrong{&ns_string, Kind::string, "WRONG"};
    objects.push_back(&wrong);
    scene.literal_b.emitted = &wrong;
    scene.backing.text.clear();
    run(scene);
    SFH_REQUIRE(scene.backing.text == "AWRONG");
    run(scene);

    scene.parent_path.text = "s2/stitches/other/content";
    scene.condition.choose_then = false;
    scene.a.text = std::string(79, 'a') + "文";
    scene.backing.text.clear();
    run(scene);
    SFH_REQUIRE(scene.backing.text == scene.a.text + "C");
    run(scene);

    std::ifstream input(trace_path, std::ios::binary);
    SFH_REQUIRE(input.is_open());
    const auto read_event = [&](std::string_view name, std::string_view direction) {
        std::string line;
        SFH_REQUIRE(static_cast<bool>(std::getline(input, line)));
        std::wstring error;
        auto entry = sfh::native_json::parse_json(line, error);
        SFH_REQUIRE(entry.has_value());
        const auto* event = entry->member("event");
        const auto* branches = entry->member("branches");
        SFH_REQUIRE(event && event->string_value == name);
        SFH_REQUIRE(branches && branches->array_value.size() == 1);
        SFH_REQUIRE(branches->array_value.front().string_value == direction);
        return *entry;
    };
    const auto hit = read_event("flush_hit", "then");
    SFH_REQUIRE(hit.member("layout") && hit.member("layout")->string_value == "body");
    SFH_REQUIRE(hit.member("captures") && hit.member("captures")->number_value == "2");
    const auto replay = read_event("flush_replay", "then");
    SFH_REQUIRE(replay.member("layout") && replay.member("layout")->string_value == "body");
    SFH_REQUIRE(replay.member("reason") && replay.member("reason")->string_value == "append_mismatch");
    const auto unregistered = read_event("unregistered_branch", "otherwise");
    SFH_REQUIRE(unregistered.member("path") &&
                unregistered.member("path")->string_value == scene.parent_path.text);
    SFH_REQUIRE(unregistered.member("snippet") &&
                unregistered.member("snippet")->string_value == std::string(79, 'a'));
    std::string extra;
    SFH_REQUIRE(!std::getline(input, extra));
}

SFH_TEST(story_branch_hook_flushes_nested_selected_branch_before_tail_divert_once) {
    reset_runtime();
    Scene scene;
    Installed installed{load_layouts()};
    SFH_REQUIRE(installed.prepared && installed.staged);
    run(scene);
    SFH_REQUIRE(scene.backing.text == "B。A");
    SFH_REQUIRE(scene.root.original_calls == 1 && scene.then_array.original_calls == 1);
    SFH_REQUIRE(scene.literal_a.original_calls == 1 && scene.literal_b.original_calls == 1);
    SFH_REQUIRE(scene.condition.original_calls == 1 && scene.divert.original_calls == 1);
    SFH_REQUIRE(appended_objects.size() == 1 && appended_objects[0] == &factory_string);
}

SFH_TEST(story_branch_hook_flushes_normal_otherwise_branch_at_root_finish) {
    reset_runtime();
    Scene scene;
    scene.condition.choose_then = false;
    Installed installed{load_layouts()};
    SFH_REQUIRE(installed.prepared && installed.staged);
    run(scene);
    SFH_REQUIRE(scene.backing.text == "C。A");
    SFH_REQUIRE(scene.divert.original_calls == 0);
    SFH_REQUIRE(scene.else_array.original_calls == 1 && scene.literal_c.original_calls == 1);
    SFH_REQUIRE(appended_objects.size() == 1 && appended_objects[0] == &factory_string);
}

SFH_TEST(story_branch_hook_cleans_preceding_and_following_flush_seams) {
    reset_runtime();
    Scene scene;
    Installed installed{load_layouts(true)};
    SFH_REQUIRE(installed.staged);
    scene.backing.text = "他！";
    run(scene);
    SFH_REQUIRE(scene.backing.text == "他！B。A她？");
    Object suffix{&ns_string, Kind::string, "。还有下文。"};
    invoke_append(&scene.chunk, &suffix);
    SFH_REQUIRE(scene.backing.text == "他！B。A她？还有下文。");
}

SFH_TEST(story_branch_hook_cleans_replay_seam_while_forwarding_original_objects) {
    reset_runtime();
    Scene scene;
    Object unexpected{&ns_string, Kind::string, "。"};
    objects.push_back(&unexpected);
    scene.literal_a.emitted = &unexpected;
    scene.backing.text = "“她说，”";
    Installed installed{load_layouts()};
    SFH_REQUIRE(installed.staged);
    run(scene);
    SFH_REQUIRE(scene.backing.text == "“她说。”B");
    SFH_REQUIRE(appended_objects.size() == 2);
    SFH_REQUIRE(appended_objects[0] == &unexpected && appended_objects[1] == &scene.b);
}

SFH_TEST(story_branch_hook_replays_exact_objects_on_capture_mismatch_and_repairs_outside_spacing) {
    reset_runtime();
    Scene scene;
    Object wrong{&ns_string, Kind::string, "WRONG"};
    objects.push_back(&wrong);
    scene.literal_b.emitted = &wrong;
    Installed installed{load_layouts()};
    run(scene);
    SFH_REQUIRE(scene.backing.text == "AWRONG");
    SFH_REQUIRE(appended_objects.size() == 2);
    SFH_REQUIRE(appended_objects[0] == &scene.a && appended_objects[1] == &wrong);
    SFH_REQUIRE(scene.a.references == 1 && wrong.references == 1);

    Object spaced{&ns_string, Kind::string, "祂以 黑豹"};
    Object logic{&ink_logic, Kind::logic, {}, {}, &spaced};
    Object literal{&ink_literal, Kind::literal, {}, {}, &logic};
    Object storage{&ns_array, Kind::array_storage, {}, {&literal}};
    Object array{&ink_array, Kind::array_element, {}, {}, &storage};
    objects.insert(objects.end(), {&spaced, &logic, &literal, &storage, &array});
    scene.backing.text.clear();
    invoke_evaluate(&array, &scene.chunk);
    SFH_REQUIRE(scene.backing.text == "祂以黑豹");
    SFH_REQUIRE(set_string_calls == 1);
}

SFH_TEST(story_branch_hook_cleanup_only_mode_repairs_spacing_without_layouts) {
    reset_runtime();
    Scene scene;
    Object spaced{&ns_string, Kind::string, "祂以 黑豹"};
    Object logic{&ink_logic, Kind::logic, {}, {}, &spaced};
    Object literal{&ink_literal, Kind::literal, {}, {}, &logic};
    Object storage{&ns_array, Kind::array_storage, {}, {&literal}};
    Object array{&ink_array, Kind::array_element, {}, {}, &storage};
    objects.insert(objects.end(), {&spaced, &logic, &literal, &storage, &array});
    Installed installed{nullptr};
    SFH_REQUIRE(installed.prepared && installed.staged);
    invoke_evaluate(&array, &scene.chunk);
    SFH_REQUIRE(scene.backing.text == "祂以黑豹");
    SFH_REQUIRE(set_string_calls == 1);
    SFH_REQUIRE(appended_objects.size() == 1 && appended_objects[0] == &spaced);
    SFH_REQUIRE(array.original_calls == 1 && literal.original_calls == 1);
    SFH_REQUIRE(scene.condition.original_calls == 0 && scene.divert.original_calls == 0);
    SFH_REQUIRE(direct_method(&ink_array, selector("evaluateInChunk:"))->imp == as_imp(&original_array));
    SFH_REQUIRE(direct_method(&ink_literal, selector("evaluateInChunk:"))->imp == as_imp(&original_literal));
    SFH_REQUIRE(direct_method(&ink_condition, selector("evaluateInChunk:"))->imp == as_imp(&original_condition));
    SFH_REQUIRE(direct_method(&ink_divert, selector("evaluateInChunk:"))->imp == as_imp(&original_divert));
}

SFH_TEST(story_branch_hook_append_only_repairs_punctuation_and_honors_live_language) {
    reset_runtime();
    Scene scene;
    sfh::LocaleState locale({});
    Installed installed{nullptr, {}, &locale};
    SFH_REQUIRE(installed.prepared && installed.staged);
    for (const auto& [prefix, fragment, expected] : std::array{
             std::tuple{"她说。", "。", "她说。"},
             std::tuple{"她说，", "。", "她说。"},
             std::tuple{"她说！", "。", "她说！"},
             std::tuple{"她说？", "。", "她说？"},
             std::tuple{"“她说，”", "。", "“她说。”"},
             std::tuple{"她说——", "。", "她说——"},
             std::tuple{"<i>刺客。</i>", "。", "<i>刺客。</i>"},
             std::tuple{"她说，", "\u3000\u00a0。", "她说。"},
             std::tuple{"<i>刺客</i>", "..", "<i>刺客</i>。"},
             std::tuple{"她说！", "？", "她说！？"},
         }) {
        scene.backing.text.clear();
        Object first{&ns_string, Kind::string, prefix};
        Object second{&ns_string, Kind::string, fragment};
        invoke_append(&scene.chunk, &first);
        invoke_append(&scene.chunk, &second);
        SFH_REQUIRE(scene.backing.text == expected);
    }
    locale.set_mode(sfh::LocaleMode::en);
    scene.backing.text = "她说！";
    Object fragment{&ns_string, Kind::string, "。 刺 客"};
    const auto reads = scene.backing.utf8_reads;
    invoke_append(&scene.chunk, &fragment);
    SFH_REQUIRE(scene.backing.text == "她说！。 刺 客");
    SFH_REQUIRE(scene.backing.utf8_reads == reads);
}

SFH_TEST(story_branch_hook_outside_append_timing) {
    reset_runtime();
    Scene scene;
    Object fragment{&ns_string, Kind::string, "祂以黑豹的面目现身"};
    Object spaced{&ns_string, Kind::string, " 祂以黑豹的面目现身"};
    Object* chunks[] = {&fragment, &spaced};
    objects.insert(objects.end(), {&fragment, &spaced});
    Installed installed{load_empty_layouts()};
    SFH_REQUIRE(installed.prepared && installed.staged);
    const auto command = selector("appendString:");
    const auto append = std::bit_cast<AppendFn>(direct_method(&ink_chunk, command)->imp);
    constexpr unsigned repeats = 100;
    constexpr unsigned fragments = 100;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned repeat = 0; repeat < repeats; ++repeat) {
        scene.backing.text.clear();
        appended_objects.clear();
        for (unsigned index = 0; index < fragments; ++index) {
            append(objc(&scene.chunk), objc(command), objc(chunks[index % 25 == 24]));
        }
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    std::printf("Story append: %u x %u fragments, %zu bytes each paragraph in %.3f ms\n",
                repeats, fragments, scene.backing.text.size(), elapsed);
    SFH_REQUIRE(scene.backing.text.size() == fragment.text.size() * fragments);
    SFH_REQUIRE(set_string_calls == repeats * 4);
}

SFH_TEST(story_branch_hook_outside_append_reads_backing_only_for_candidates) {
    reset_runtime();
    methods.push_back({&ns_string, selector("length"), "I8@0:4", as_imp(&utf16_length)});
    methods.push_back({&ns_string, selector("characterAtIndex:"), "S12@0:4I8",
                       as_imp(&utf16_character_at)});
    Scene scene;
    Installed installed{load_empty_layouts()};
    SFH_REQUIRE(installed.prepared && installed.staged);
    const auto command = selector("appendString:");
    const auto append = std::bit_cast<AppendFn>(direct_method(&ink_chunk, command)->imp);
    auto append_text = [&](const char* text) {
        Object fragment{&ns_string, Kind::string, text};
        append(objc(&scene.chunk), objc(command), objc(&fragment));
    };
    scene.backing.text.clear();
    append_text("月");
    append_text("光");
    append_text(" ");
    SFH_REQUIRE(scene.backing.utf8_reads == 0);
    append_text(" 照");
    SFH_REQUIRE(scene.backing.text == "月光照");
    SFH_REQUIRE(scene.backing.utf8_reads == 1);
    append_text("亮 长街");
    SFH_REQUIRE(scene.backing.text == "月光照亮长街");
    append_text("<font name='甲 乙'");
    append_text(">长 夜</font>");
    SFH_REQUIRE(scene.backing.text == "月光照亮长街<font name='甲 乙'>长夜</font>");
}

SFH_TEST(story_branch_hook_accepts_more_than_seven_branch_flush_layouts) {
    reset_runtime();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge{api};
    sfh::HookGate gate;

    sfh::StoryBranchHookState accepted{api, load_branch_layouts(8), true};

    SFH_REQUIRE(accepted.prepare(bridge, gate));

    // prepare() publishes the state before stage() so callbacks can resolve
    // their owner atomically.  This test intentionally stops after prepare;
    // retire that published state before the next test in the same process.
    // Otherwise the following fixture observes the previous test's live
    // owner and fails its own prepare() with the already-installed result.
    accepted.retire_after_rollback();
}

SFH_TEST(story_branch_hook_fails_closed_for_matching_graph_under_a_different_runtime_parent_path) {
    reset_runtime();
    Scene scene;
    scene.parent_path.text = "s2/stitches/other/content";
    Installed installed{load_layouts()};
    SFH_REQUIRE(installed.prepared && installed.staged);
    run(scene);
    SFH_REQUIRE(scene.root.path_reads == 1 && scene.root.original_calls == 1);
    SFH_REQUIRE(scene.backing.text == "AB");
    SFH_REQUIRE(appended_objects.size() == 2);
    SFH_REQUIRE(appended_objects[0] == &scene.a && appended_objects[1] == &scene.b);
}

SFH_TEST(story_branch_hook_fails_closed_when_condition_does_not_evaluate_a_bound_branch_array) {
    reset_runtime();
    Scene scene;
    // The graph accessors still identify `then_array`, but the original condition
    // bypasses it and evaluates the literal directly.  Captured text alone must
    // never stand in for evidence of the selected runtime branch object.
    scene.condition.executed = &scene.literal_c;
    Installed installed{load_layouts()};
    SFH_REQUIRE(installed.prepared && installed.staged);
    run(scene);
    SFH_REQUIRE(scene.backing.text == "AC");
    SFH_REQUIRE(appended_objects.size() == 2);
    SFH_REQUIRE(appended_objects[0] == &scene.a && appended_objects[1] == &scene.c);
}

SFH_TEST(story_branch_hook_stages_five_methods_atomically_without_rolling_back_prior_hooks) {
    reset_runtime();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge{api};
    sfh::HookGate gate;
    sfh::HookTransaction transaction{api};
    sfh::OriginalImpSlot sentinel_original;
    SFH_REQUIRE(transaction.stage(objc(direct_method(&ink_content, selector("sentinel"))),
                                  "v12@0:4@8", as_imp(&sentinel), sentinel_original) != nullptr);
    const auto sentinel_hook = direct_method(&ink_content, selector("sentinel"))->imp;
    sfh::StoryBranchHookState hook{api, load_layouts(), true};
    SFH_REQUIRE(hook.prepare(bridge, gate));
    set_fail_after = 3;
    SFH_REQUIRE(!hook.stage(transaction));
    SFH_REQUIRE(direct_method(&ink_content, selector("sentinel"))->imp == sentinel_hook);
    SFH_REQUIRE(direct_method(&ink_array, selector("evaluateInChunk:"))->imp == as_imp(&original_array));
    SFH_REQUIRE(direct_method(&ink_literal, selector("evaluateInChunk:"))->imp == as_imp(&original_literal));
    SFH_REQUIRE(direct_method(&ink_condition, selector("evaluateInChunk:"))->imp == as_imp(&original_condition));
    SFH_REQUIRE(direct_method(&ink_divert, selector("evaluateInChunk:"))->imp == as_imp(&original_divert));
    SFH_REQUIRE(direct_method(&ink_chunk, selector("appendString:"))->imp == as_imp(&original_append));
}
