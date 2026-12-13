#include "sfh/dynamic_sentence_hook.h"
#include "sfh/runtime_layouts.h"
#include "test_framework.h"
#include "native_test_paths.h"

#include <Windows.h>

#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

template <typename Pointer>
Pointer pointer_at(std::uintptr_t value) {
    return reinterpret_cast<Pointer>(value);
}

template <typename Function>
sfh::Imp as_imp(Function function) {
    static_assert(sizeof(Function) == sizeof(sfh::Imp));
    return std::bit_cast<sfh::Imp>(function);
}

using ConstructFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);

constexpr std::uintptr_t combat_class_value = 10;
constexpr std::uintptr_t content_class_value = 11;
constexpr std::uintptr_t string_class_value = 12;
constexpr std::uintptr_t string_meta_value = 13;
constexpr std::uintptr_t mutable_string_class_value = 14;
constexpr std::uintptr_t combat_self_value = 15;
constexpr std::uintptr_t construct_selector_value = 20;
constexpr std::uintptr_t content_at_selector_value = 21;
constexpr std::uintptr_t content_at_index_selector_value = 22;
constexpr std::uintptr_t path_selector_value = 23;
constexpr std::uintptr_t utf8_selector_value = 24;
constexpr std::uintptr_t string_factory_selector_value = 25;
constexpr std::uintptr_t tidy_selector_value = 26;
constexpr std::uintptr_t set_string_selector_value = 27;
constexpr std::uintptr_t method_base_value = 100;

struct FakeString {
    std::string value;
    bool mutable_value{};
    bool invalid_utf8{};
};

struct Node {
    explicit Node(std::string runtime_path, std::string original_text,
                  bool mutable_result = false)
        : path{std::move(runtime_path), false, false},
          original{std::move(original_text), mutable_result, false} {}

    // Keep the node receiver distinct from its first string member.
    std::uintptr_t object_tag{};
    FakeString path;
    FakeString original;
    std::vector<Node*> children;
    std::vector<sfh::ObjcId> child_returns;
    unsigned original_calls{};
};

std::array<sfh::Imp, 9> method_imps{};
std::array<const char*, 9> method_encodings{};
std::vector<Node*> nodes;
std::vector<Node*> original_order;
std::vector<FakeString*> strings;
FakeString factory_string;
FakeString tidy_string;
unsigned tidy_calls{};
unsigned setter_calls{};
unsigned post_punctuation_calls{};
std::string post_punctuation_input;
unsigned attacker_construct_calls{};
unsigned attacker_path_calls{};
unsigned invalid_path_receiver_calls{};
unsigned literal_original_calls{};
sfh::Imp construct_swap_after_probe{};
sfh::Imp path_swap_after_probe{};
sfh::Imp construct_swap_before_set{};

sfh::ObjcClass combat_class() { return pointer_at<sfh::ObjcClass>(combat_class_value); }
sfh::ObjcClass content_class() { return pointer_at<sfh::ObjcClass>(content_class_value); }
sfh::ObjcClass string_class() { return pointer_at<sfh::ObjcClass>(string_class_value); }
sfh::ObjcClass string_meta() { return pointer_at<sfh::ObjcClass>(string_meta_value); }
sfh::ObjcClass mutable_string_class() {
    return pointer_at<sfh::ObjcClass>(mutable_string_class_value);
}
sfh::ObjcId combat_self() { return pointer_at<sfh::ObjcId>(combat_self_value); }
sfh::Selector selector_at(std::uintptr_t value) { return pointer_at<sfh::Selector>(value); }
sfh::ObjcMethod method_at(std::size_t index) {
    return pointer_at<sfh::ObjcMethod>(method_base_value + index);
}
std::size_t method_index(sfh::ObjcMethod method) {
    return reinterpret_cast<std::uintptr_t>(method) - method_base_value;
}

Node* find_node(sfh::ObjcId object) {
    for (auto* node : nodes) if (reinterpret_cast<sfh::ObjcId>(node) == object) return node;
    return nullptr;
}

FakeString* find_string(sfh::ObjcId object) {
    for (auto* string : strings) {
        if (reinterpret_cast<sfh::ObjcId>(string) == object) return string;
    }
    return nullptr;
}

sfh::ObjcId original_construct(sfh::ObjcId self, sfh::Selector command,
                               sfh::ObjcId value) {
    if (find_string(value)) {
        ++literal_original_calls;
        return value;
    }
    auto* node = find_node(value);
    if (!node) return nullptr;
    ++node->original_calls;
    original_order.push_back(node);
    node->child_returns.clear();
    for (auto* child : node->children) {
        node->child_returns.push_back(std::bit_cast<ConstructFn>(method_imps[1])(
            self, command, reinterpret_cast<sfh::ObjcId>(child)));
    }
    return reinterpret_cast<sfh::ObjcId>(&node->original);
}

sfh::ObjcId attacker_construct(sfh::ObjcId, sfh::Selector, sfh::ObjcId value) {
    ++attacker_construct_calls;
    const auto* node = find_node(value);
    return node ? reinterpret_cast<sfh::ObjcId>(const_cast<FakeString*>(&node->original)) : nullptr;
}

sfh::ObjcId content_at(sfh::ObjcId, sfh::Selector, sfh::ObjcId) { return nullptr; }
sfh::ObjcId content_at_index(sfh::ObjcId, sfh::Selector, int) { return nullptr; }

sfh::ObjcId path_value(sfh::ObjcId value, sfh::Selector) {
    const auto* node = find_node(value);
    if (!node) ++invalid_path_receiver_calls;
    return node ? reinterpret_cast<sfh::ObjcId>(const_cast<FakeString*>(&node->path)) : nullptr;
}

sfh::ObjcId attacker_path(sfh::ObjcId value, sfh::Selector) {
    ++attacker_path_calls;
    return path_value(value, nullptr);
}

const char* utf8_value(sfh::ObjcId value, sfh::Selector) {
    const auto* string = find_string(value);
    if (!string) return nullptr;
    return string->invalid_utf8 ? "\xC3\x28" : string->value.c_str();
}

sfh::ObjcId string_with_utf8(sfh::ObjcId, sfh::Selector, const char* value) {
    if (!value) return nullptr;
    factory_string = {value, false, false};
    return reinterpret_cast<sfh::ObjcId>(&factory_string);
}

sfh::ObjcId tidy(sfh::ObjcId self, sfh::Selector, sfh::ObjcId value) {
    if (self != combat_self()) return nullptr;
    const auto* string = find_string(value);
    if (!string) return nullptr;
    ++tidy_calls;
    tidy_string = {string->value + "|tidy", false, false};
    return reinterpret_cast<sfh::ObjcId>(&tidy_string);
}

sfh::ObjcId post_punctuation_transform(sfh::ObjcId self, sfh::Selector, sfh::ObjcId value) {
    if (self != combat_self()) return nullptr;
    const auto* string = find_string(value);
    if (!string) return nullptr;
    ++post_punctuation_calls;
    post_punctuation_input = string->value;
    tidy_string = {string->value, false, false};
    return reinterpret_cast<sfh::ObjcId>(&tidy_string);
}

void set_string(sfh::ObjcId receiver, sfh::Selector, sfh::ObjcId value) {
    auto* destination = find_string(receiver);
    const auto* source = find_string(value);
    if (!destination || !destination->mutable_value || !source) return;
    ++setter_calls;
    destination->value = source->value;
}

void sentinel_set_string(sfh::ObjcId, sfh::Selector, sfh::ObjcId) {}

sfh::ObjcClass fake_get_class(const char* name) {
    const std::string_view value{name ? name : ""};
    if (value == "CombatTextGenerator") return combat_class();
    if (value == "TextGenContent") return content_class();
    if (value == "NSString") return string_class();
    if (value == "NSMutableString") return mutable_string_class();
    return nullptr;
}

sfh::Selector fake_selector(const char* name) {
    const std::string_view value{name ? name : ""};
    if (value == "constructOutputFrom:") return selector_at(construct_selector_value);
    if (value == "contentAt:") return selector_at(content_at_selector_value);
    if (value == "contentAtIndex:") return selector_at(content_at_index_selector_value);
    if (value == "path") return selector_at(path_selector_value);
    if (value == "UTF8String") return selector_at(utf8_selector_value);
    if (value == "stringWithUTF8String:") return selector_at(string_factory_selector_value);
    if (value == "tidyPunctuationAndCasing:") return selector_at(tidy_selector_value);
    if (value == "setString:") return selector_at(set_string_selector_value);
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (object == reinterpret_cast<sfh::ObjcId>(string_class())) return string_meta();
    const auto* string = find_string(object);
    if (string) return string->mutable_value ? mutable_string_class() : string_class();
    return find_node(object) ? content_class() : nullptr;
}

sfh::ObjcMethod fake_get_instance_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (cls == combat_class() && selector == selector_at(construct_selector_value)) return method_at(1);
    if (cls == content_class() && selector == selector_at(content_at_selector_value)) return method_at(2);
    if (cls == content_class() && selector == selector_at(content_at_index_selector_value)) return method_at(3);
    if (cls == content_class() && selector == selector_at(path_selector_value)) return method_at(4);
    if ((cls == string_class() || cls == mutable_string_class()) &&
        selector == selector_at(utf8_selector_value)) return method_at(5);
    if (cls == string_meta() && selector == selector_at(string_factory_selector_value)) return method_at(6);
    if (cls == combat_class() && selector == selector_at(tidy_selector_value)) return method_at(7);
    if (cls == mutable_string_class() && selector == selector_at(set_string_selector_value)) return method_at(8);
    return nullptr;
}

sfh::ObjcClass fake_get_superclass(sfh::ObjcClass) { return nullptr; }

const char* fake_get_encoding(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    return index < method_encodings.size() ? method_encodings[index] : nullptr;
}

sfh::Imp fake_get_implementation(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    if (index >= method_imps.size()) return nullptr;
    const auto implementation = method_imps[index];
    if (index == 1 && construct_swap_after_probe) {
        method_imps[index] = std::exchange(construct_swap_after_probe, nullptr);
    } else if (index == 4 && path_swap_after_probe) {
        method_imps[index] = std::exchange(path_swap_after_probe, nullptr);
    }
    return implementation;
}

sfh::Imp fake_set_implementation(sfh::ObjcMethod method, sfh::Imp replacement) {
    const auto index = method_index(method);
    if (index >= method_imps.size()) return nullptr;
    if (index == 1 && construct_swap_before_set) {
        method_imps[index] = std::exchange(construct_swap_before_set, nullptr);
    }
    const auto displaced = method_imps[index];
    method_imps[index] = replacement;
    return displaced;
}

sfh::Imp fake_lookup(sfh::ObjcId receiver, sfh::Selector selector) {
    if (find_node(receiver) && selector == selector_at(path_selector_value)) return method_imps[4];
    if (find_string(receiver) && selector == selector_at(utf8_selector_value)) return method_imps[5];
    if (receiver == reinterpret_cast<sfh::ObjcId>(string_class()) &&
        selector == selector_at(string_factory_selector_value)) return method_imps[6];
    if (receiver == combat_self() && selector == selector_at(tidy_selector_value)) return method_imps[7];
    const auto* string = find_string(receiver);
    if (string && string->mutable_value && selector == selector_at(set_string_selector_value)) {
        return method_imps[8];
    }
    return nullptr;
}

sfh::RuntimeApi fake_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_get_class;
    api.sel_registerName = &fake_selector;
    api.class_getInstanceMethod = &fake_get_instance_method;
    api.class_getSuperclass = &fake_get_superclass;
    api.method_getImplementation = &fake_get_implementation;
    api.method_getTypeEncoding = &fake_get_encoding;
    api.method_setImplementation = &fake_set_implementation;
    api.object_getClass = &fake_object_get_class;
    api.objc_msg_lookup = &fake_lookup;
    return api;
}

void reset_fake(std::initializer_list<Node*> active_nodes) {
    nodes.assign(active_nodes);
    original_order.clear();
    strings.clear();
    for (auto* node : nodes) {
        strings.push_back(&node->path);
        strings.push_back(&node->original);
        node->child_returns.clear();
        node->original_calls = 0;
    }
    factory_string = {};
    tidy_string = {};
    strings.push_back(&factory_string);
    strings.push_back(&tidy_string);
    method_imps = {nullptr, as_imp(&original_construct), as_imp(&content_at),
                   as_imp(&content_at_index), as_imp(&path_value), as_imp(&utf8_value),
                   as_imp(&string_with_utf8), as_imp(&tidy), as_imp(&set_string)};
    method_encodings = {nullptr, "@12@0:4@8", "@12@0:4@8", "@12@0:4i8",
                        "@8@0:4", "r*8@0:4", "@12@0:4r*8", "@12@0:4@8",
                        "v12@0:4@8"};
    tidy_calls = 0;
    setter_calls = 0;
    post_punctuation_calls = 0;
    post_punctuation_input.clear();
    attacker_construct_calls = 0;
    attacker_path_calls = 0;
    invalid_path_receiver_calls = 0;
    literal_original_calls = 0;
    construct_swap_after_probe = nullptr;
    path_swap_after_probe = nullptr;
    construct_swap_before_set = nullptr;
}

class TempDirectory {
public:
    TempDirectory() {
        std::array<wchar_t, MAX_PATH> root{};
        std::array<wchar_t, MAX_PATH> name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(root.size()), root.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(root.data(), L"dsh", 0, name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(name.data(), error));
        SFH_REQUIRE(!error);
        SFH_REQUIRE(std::filesystem::create_directory(name.data(), error));
        SFH_REQUIRE(!error);
        path_ = name.data();
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

constexpr std::string_view registry_hash =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

std::shared_ptr<const sfh::RuntimeLayouts> load_layouts(std::string_view layouts_json) {
    TempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output << "{\"schema_version\":2,\"registry_sha256\":\"" << registry_hash
           << "\",\"layouts\":[" << layouts_json << "]}";
    output.close();
    auto loaded = sfh::load_runtime_layouts(path, registry_hash, {});
    SFH_REQUIRE(loaded.ok());
    return std::make_shared<const sfh::RuntimeLayouts>(std::move(*loaded.value));
}

std::shared_ptr<const sfh::RuntimeLayouts> load_fixture_layouts(std::string_view name) {
    const auto path = sfh::test::fixtures() / "dynamic_sentence_hook" / name;
    auto loaded = sfh::load_runtime_layouts_v3(path, registry_hash, {});
    SFH_REQUIRE(loaded.ok());
    return std::make_shared<const sfh::RuntimeLayouts>(std::move(*loaded.value));
}

std::string layout(std::string_view id, std::string_view path,
                   std::string_view captures, std::string_view operations,
                   std::string_view dependencies = "") {
    return "{\"layout_id\":\"" + std::string(id) + "\",\"runtime_path\":\"" +
        std::string(path) + "\",\"source_fingerprint\":\""
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"," +
        "\"captures\":[" + std::string(captures) + "],\"operations\":[" +
        std::string(operations) + "],\"dependencies\":[" +
        std::string(dependencies) + "]}";
}

struct InstalledHook {
    explicit InstalledHook(std::shared_ptr<const sfh::RuntimeLayouts> layouts,
                           sfh::Logger* logger = nullptr, bool static_zh = true,
                           bool stage_sentinel = false, const sfh::LocaleState* locale = nullptr,
                           bool cleanup_enabled = false)
        : api(fake_api()), bridge(api), transaction(api),
          hook(api, std::move(layouts), static_zh, logger, locale, cleanup_enabled) {
        prepared = hook.prepare(bridge, gate);
        if (prepared && stage_sentinel) {
            sentinel_staged = transaction.stage(method_at(8), "v12@0:4@8",
                                                 as_imp(&sentinel_set_string),
                                                 sentinel_original) != nullptr;
        }
        staged = prepared && hook.stage(transaction);
        if (staged) gate.enable();
    }

    ~InstalledHook() {
        gate.disable();
        transaction.rollback();
        gate.wait_idle(1000);
        hook.retire_after_rollback();
    }

    sfh::RuntimeApi api;
    sfh::RuntimeBridge bridge;
    sfh::HookGate gate;
    sfh::HookTransaction transaction;
    sfh::OriginalImpSlot sentinel_original;
    sfh::DynamicSentenceHookState hook;
    bool prepared{};
    bool sentinel_staged{};
    bool staged{};
};

sfh::ObjcId invoke(Node& root) {
    return std::bit_cast<ConstructFn>(method_imps[1])(
        combat_self(), selector_at(construct_selector_value),
        reinterpret_cast<sfh::ObjcId>(&root));
}

SFH_TEST(dynamic_sentence_hook_normalizes_finalized_root_in_chinese_only_when_enabled) {
    Node root{"/root", "EnglishRoot"};
    reset_fake({&root});
    const auto layouts = load_layouts(layout(
        "root", "/root", "", "{\"kind\":\"literal\",\"text\":\"<i>刺客！</i>。\"}"));
    sfh::LocaleState locale({});
    {
        InstalledHook installed{layouts, nullptr, false, false, &locale, true};
        SFH_REQUIRE(installed.staged);
        SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&factory_string));
        SFH_REQUIRE(factory_string.value == "<i>刺客！</i>|tidy");
        SFH_REQUIRE(tidy_calls == 1);
        locale.set_mode(sfh::LocaleMode::en);
        SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&root.original));
        SFH_REQUIRE(root.original.value == "EnglishRoot" && tidy_calls == 1);
    }
    locale.set_mode(sfh::LocaleMode::zh);
    InstalledHook disabled{layouts, nullptr, false, false, &locale, false};
    SFH_REQUIRE(disabled.staged);
    SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&tidy_string));
    SFH_REQUIRE(tidy_string.value == "<i>刺客！</i>。|tidy");
}

std::size_t count_text(std::string_view text, std::string_view needle) {
    std::size_t count{};
    for (std::size_t at{}; (at = text.find(needle, at)) != std::string_view::npos;
         at += needle.size()) ++count;
    return count;
}

}

SFH_TEST(dynamic_sentence_hook_never_calls_content_path_on_literal_string) {
    Node root{"/root", "EnglishRoot"};
    reset_fake({&root});
    const auto layouts = load_layouts(layout(
        "root", "/root", "", "{\"kind\":\"literal\",\"text\":\"中文\"}"));
    InstalledHook installed{layouts};
    SFH_REQUIRE(installed.staged);
    const auto literal = reinterpret_cast<sfh::ObjcId>(&root.original);
    const auto result = std::bit_cast<ConstructFn>(method_imps[1])(
        combat_self(), selector_at(construct_selector_value), literal);
    SFH_REQUIRE(result == literal);
    SFH_REQUIRE(literal_original_calls == 1);
    SFH_REQUIRE(invalid_path_receiver_calls == 0);
    // The pathless call must not poison the next valid root's trace.
    SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&tidy_string));
    SFH_REQUIRE(tidy_calls == 1);
}

SFH_TEST(dynamic_sentence_hook_composes_nested_registered_layouts_inside_out_at_root_once) {
    Node leaf{"/root/a", "A"};
    Node nested_leaf{"/root/nested/x", "X"};
    Node nested{"/root/nested", "EnglishNested"};
    Node root{"/root", "EnglishRoot"};
    nested.children = {&nested_leaf};
    root.children = {&leaf, &nested};
    reset_fake({&root, &leaf, &nested, &nested_leaf});
    const auto nested_layout = layout(
        "nested", "/root/nested",
        "{\"slot\":1,\"runtime_path\":\"/root/nested/x\"}",
        "{\"kind\":\"slot\",\"slot\":1},{\"kind\":\"literal\",\"text\":\"内\"}");
    const auto root_layout = layout(
        "root", "/root",
        "{\"slot\":1,\"runtime_path\":\"/root/a\"},"
        "{\"slot\":2,\"runtime_path\":\"/root/nested\"}",
        "{\"kind\":\"slot\",\"slot\":2},{\"kind\":\"literal\",\"text\":\"与\"},"
        "{\"kind\":\"slot\",\"slot\":1}", "\"nested\"");
    InstalledHook installed{load_layouts(root_layout + "," + nested_layout)};
    SFH_REQUIRE(installed.prepared && installed.staged);

    const auto result = invoke(root);

    SFH_REQUIRE(result == reinterpret_cast<sfh::ObjcId>(&tidy_string));
    SFH_REQUIRE(tidy_string.value == "X内与A|tidy");
    SFH_REQUIRE(tidy_calls == 1);
    SFH_REQUIRE(root.original_calls == 1 && leaf.original_calls == 1 &&
                nested.original_calls == 1 && nested_leaf.original_calls == 1);
    SFH_REQUIRE((root.child_returns == std::vector<sfh::ObjcId>{
        reinterpret_cast<sfh::ObjcId>(&leaf.original),
        reinterpret_cast<sfh::ObjcId>(&nested.original)}));
    SFH_REQUIRE((nested.child_returns == std::vector<sfh::ObjcId>{
        reinterpret_cast<sfh::ObjcId>(&nested_leaf.original)}));
}

SFH_TEST(dynamic_sentence_hook_propagates_nested_layout_through_condition_wrapper) {
    Node nested_leaf{"/content/1/then/1", "X"};
    Node nested{"/content/1/then", "EnglishNested"};
    Node condition{"/content/1", "EnglishCondition"};
    Node root{"/content", "EnglishRoot"};
    nested.children = {&nested_leaf};
    condition.children = {&nested};
    root.children = {&condition};
    reset_fake({&root, &condition, &nested, &nested_leaf});
    const auto nested_layout = layout(
        "nested", "/content/1/then",
        "{\"slot\":1,\"runtime_path\":\"/content/1/then/1\"}",
        "{\"kind\":\"slot\",\"slot\":1},{\"kind\":\"literal\",\"text\":\" Child\"}");
    const auto root_layout = layout(
        "root", "/content",
        "{\"slot\":1,\"runtime_path\":\"/content/1\"}",
        "{\"kind\":\"slot\",\"slot\":1},{\"kind\":\"literal\",\"text\":\" Root\"}",
        "\"nested\"");
    InstalledHook installed{load_layouts(root_layout + "," + nested_layout)};
    SFH_REQUIRE(installed.prepared && installed.staged);

    const auto result = invoke(root);

    SFH_REQUIRE(result == reinterpret_cast<sfh::ObjcId>(&tidy_string));
    SFH_REQUIRE(tidy_string.value == "X Child Root|tidy");
    SFH_REQUIRE(tidy_calls == 1);
    SFH_REQUIRE(root.original_calls == 1 && condition.original_calls == 1 &&
                nested.original_calls == 1 && nested_leaf.original_calls == 1);
    SFH_REQUIRE((original_order == std::vector<Node*>{
        &root, &condition, &nested, &nested_leaf}));
    SFH_REQUIRE((root.child_returns == std::vector<sfh::ObjcId>{
        reinterpret_cast<sfh::ObjcId>(&condition.original)}));
    SFH_REQUIRE((condition.child_returns == std::vector<sfh::ObjcId>{
        reinterpret_cast<sfh::ObjcId>(&nested.original)}));
    SFH_REQUIRE((nested.child_returns == std::vector<sfh::ObjcId>{
        reinterpret_cast<sfh::ObjcId>(&nested_leaf.original)}));
}

SFH_TEST(dynamic_sentence_hook_sightmaster_tutorial_fixture_hands_composed_result_to_later_punctuation_once) {
    // This is one observed FightScenes route; it is not a claim about other FightScenes.
    constexpr std::string_view root_path =
        "s1-fight-sightmaster-tutorial/situationContent/monsterLeads/plays/playerLines/"
        "strong/0/0/0/then";
    Node equal_to_his{std::string(root_path) + "/1", "的攻击与他不相上下"};
    Node clash{std::string(root_path) + "/3", "一阵木屑飞溅四扬"};
    Node unharmed{std::string(root_path) + "/5", "这一轮你们谁也都没受伤"};
    Node root{std::string(root_path),
              "Your own attack is equal to his, and you meet in a clash of splinters! "
              "Neither of you is harmed."};
    root.children = {&equal_to_his, &clash, &unharmed};
    reset_fake({&root, &equal_to_his, &clash, &unharmed});
    InstalledHook installed{load_fixture_layouts("sightmaster-tutorial-strong-then.json")};
    SFH_REQUIRE(installed.prepared && installed.staged);

    // The punctuation hook stages after the dynamic hook and sees only the composed root text.
    method_imps[7] = as_imp(&post_punctuation_transform);
    const auto result = invoke(root);

    constexpr std::string_view expected =
        "你的攻击与他不相上下，双方武器轰然交击一阵木屑飞溅四扬！这一轮你们谁也都没受伤。";
    SFH_REQUIRE(result == reinterpret_cast<sfh::ObjcId>(&tidy_string));
    SFH_REQUIRE(post_punctuation_calls == 1);
    SFH_REQUIRE(post_punctuation_input == expected);
    SFH_REQUIRE(tidy_string.value == expected);
    SFH_REQUIRE(tidy_calls == 0);
    SFH_REQUIRE(root.original_calls == 1 && equal_to_his.original_calls == 1 &&
                clash.original_calls == 1 && unharmed.original_calls == 1);
}

SFH_TEST(dynamic_sentence_hook_commits_success_to_mutable_root_without_changing_identity) {
    Node leaf{"/root/a", "A"};
    Node root{"/root", "EnglishRoot", true};
    root.children = {&leaf};
    reset_fake({&root, &leaf});
    const auto root_layout = layout(
        "root", "/root", "{\"slot\":1,\"runtime_path\":\"/root/a\"}",
        "{\"kind\":\"slot\",\"slot\":1},{\"kind\":\"literal\",\"text\":\"中\"}");
    InstalledHook installed{load_layouts(root_layout)};

    const auto result = invoke(root);

    SFH_REQUIRE(result == reinterpret_cast<sfh::ObjcId>(&root.original));
    SFH_REQUIRE(root.original.value == "A中|tidy");
    SFH_REQUIRE(setter_calls == 1);
    SFH_REQUIRE(tidy_calls == 1);
}

SFH_TEST(dynamic_sentence_hook_never_promotes_a_grandchild_to_a_direct_capture) {
    Node grandchild{"/root/nested/x", "X"};
    Node nested{"/root/nested", "Nested"};
    Node root{"/root", "EnglishRoot"};
    nested.children = {&grandchild};
    root.children = {&nested};
    reset_fake({&root, &nested, &grandchild});
    const auto root_layout = layout(
        "root", "/root",
        "{\"slot\":1,\"runtime_path\":\"/root/nested/x\"}",
        "{\"kind\":\"slot\",\"slot\":1}");
    InstalledHook installed{load_layouts(root_layout)};

    const auto result = invoke(root);

    SFH_REQUIRE(result == reinterpret_cast<sfh::ObjcId>(&root.original));
    SFH_REQUIRE(tidy_calls == 0);
    SFH_REQUIRE(root.original_calls == 1 && nested.original_calls == 1 &&
                grandchild.original_calls == 1);
}

SFH_TEST(dynamic_sentence_hook_suppresses_recursive_translation_after_root_path_failure) {
    Node child{"/child", "EnglishChild"};
    Node root{"", "EnglishRoot"};
    root.children = {&child};
    reset_fake({&root, &child});
    const auto child_layout = layout(
        "child", "/child", "", "{\"kind\":\"literal\",\"text\":\"中文Child\"}");
    InstalledHook installed{load_layouts(child_layout)};
    SFH_REQUIRE(installed.prepared && installed.staged);

    const auto result = invoke(root);

    SFH_REQUIRE(result == reinterpret_cast<sfh::ObjcId>(&root.original));
    SFH_REQUIRE(root.original_calls == 1 && child.original_calls == 1);
    SFH_REQUIRE((root.child_returns == std::vector<sfh::ObjcId>{
        reinterpret_cast<sfh::ObjcId>(&child.original)}));
    SFH_REQUIRE(tidy_calls == 0);
}

SFH_TEST(dynamic_sentence_hook_fails_root_atomically_and_logs_each_reason_once) {
    Node leaf{"/root/a", "A"};
    Node root{"/root", "EnglishRoot"};
    reset_fake({&root, &leaf});
    const auto root_layout = layout(
        "root", "/root", "{\"slot\":1,\"runtime_path\":\"/root/a\"}",
        "{\"kind\":\"slot\",\"slot\":1}");
    TempDirectory temp;
    const auto log_path = temp.path() / L"hook.log";
    sfh::Logger logger;
    logger.set_min_level(sfh::LogSeverity::info);
    SFH_REQUIRE(logger.open(log_path.c_str()));
    {
        InstalledHook installed{load_layouts(root_layout), &logger};
        SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&root.original));
        SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&root.original));
        root.children = {&leaf};
        leaf.original.invalid_utf8 = true;
        SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&root.original));
        SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&root.original));
        SFH_REQUIRE(tidy_calls == 0);
        SFH_REQUIRE(root.original.value == "EnglishRoot");
    }
    logger.close();
    std::ifstream input(log_path, std::ios::binary);
    const std::string log{std::istreambuf_iterator<char>{input}, {}};
    SFH_REQUIRE(count_text(log, "dynamic sentence layouts loaded count=1") == 1);
    SFH_REQUIRE(count_text(log, "reason=missing_capture") == 1);
    SFH_REQUIRE(count_text(log, "reason=invalid_utf8") == 1);
}

SFH_TEST(dynamic_sentence_hook_requires_static_zh_and_exact_probe_abi_then_rolls_back) {
    Node root{"/root", "EnglishRoot"};
    reset_fake({&root});
    const auto layouts = load_layouts(layout(
        "root", "/root", "", "{\"kind\":\"literal\",\"text\":\"中文\"}"));
    {
        InstalledHook disabled{layouts, nullptr, false};
        SFH_REQUIRE(!disabled.prepared && !disabled.staged);
        SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&root.original));
    }
    method_encodings[1] = "@16@0:4@8i12";
    {
        InstalledHook wrong_abi{layouts};
        SFH_REQUIRE(!wrong_abi.prepared && !wrong_abi.staged);
    }
    method_encodings[1] = "@12@0:4@8";
    {
        InstalledHook installed{layouts};
        SFH_REQUIRE(installed.prepared && installed.staged);
        SFH_REQUIRE(invoke(root) != reinterpret_cast<sfh::ObjcId>(&root.original));
    }
    SFH_REQUIRE(method_imps[1] == as_imp(&original_construct));
    SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&root.original));
}

SFH_TEST(dynamic_sentence_hook_rejects_construct_imp_displaced_after_exact_stage_check) {
    Node root{"/root", "EnglishRoot"};
    reset_fake({&root});
    const auto layouts = load_layouts(layout(
        "root", "/root", "", "{\"kind\":\"literal\",\"text\":\"中文\"}"));
    construct_swap_before_set = as_imp(&attacker_construct);

    {
        InstalledHook installed{layouts, nullptr, true, true};
        SFH_REQUIRE(installed.prepared);
        SFH_REQUIRE(installed.sentinel_staged);
        SFH_REQUIRE(!installed.staged);
        SFH_REQUIRE(method_imps[8] == as_imp(&sentinel_set_string));
        SFH_REQUIRE(method_imps[1] == as_imp(&attacker_construct));
        SFH_REQUIRE(attacker_construct_calls == 0);
        SFH_REQUIRE(invoke(root) == reinterpret_cast<sfh::ObjcId>(&root.original));
        SFH_REQUIRE(attacker_construct_calls == 1);
    }
    SFH_REQUIRE(method_imps[1] == as_imp(&attacker_construct));
}

SFH_TEST(dynamic_sentence_hook_rejects_construct_or_path_imp_changed_after_probe) {
    Node root{"/root", "EnglishRoot"};
    reset_fake({&root});
    const auto layouts = load_layouts(layout(
        "root", "/root", "", "{\"kind\":\"literal\",\"text\":\"中文\"}"));
    construct_swap_after_probe = as_imp(&attacker_construct);
    {
        InstalledHook installed{layouts};
        SFH_REQUIRE(!installed.prepared || !installed.staged);
        SFH_REQUIRE(method_imps[1] == as_imp(&attacker_construct));
        SFH_REQUIRE(attacker_construct_calls == 0);
    }

    reset_fake({&root});
    path_swap_after_probe = as_imp(&attacker_path);
    {
        InstalledHook installed{layouts};
        SFH_REQUIRE(!installed.prepared || !installed.staged);
        SFH_REQUIRE(method_imps[1] == as_imp(&original_construct));
        SFH_REQUIRE(method_imps[4] == as_imp(&attacker_path));
        SFH_REQUIRE(attacker_path_calls == 0);
    }
}
