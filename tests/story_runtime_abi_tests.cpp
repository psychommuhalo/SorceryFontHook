#include "sfh/story_runtime_abi.h"
#include "test_framework.h"

#include <cstdint>
#include <cstring>

namespace {
using namespace sfh;

ObjcClass class_at(std::uintptr_t value) {
    return reinterpret_cast<ObjcClass>(value);
}

ObjcMethod method_at(std::uintptr_t value) {
    return reinterpret_cast<ObjcMethod>(value);
}

Selector selector_at(std::uintptr_t value) {
    return reinterpret_cast<Selector>(value);
}

constexpr std::uintptr_t combat_class_value = 1;
constexpr std::uintptr_t text_gen_class_value = 2;
constexpr std::uintptr_t text_gen_meta_value = 3;
constexpr std::uintptr_t construct_selector_value = 11;
constexpr std::uintptr_t path_selector_value = 12;
constexpr std::uintptr_t content_at_index_selector_value = 13;
constexpr std::uintptr_t content_at_selector_value = 14;
constexpr std::uintptr_t factory_selector_value = 15;
constexpr std::uintptr_t construct_method_value = 21;
constexpr std::uintptr_t path_method_value = 22;
constexpr std::uintptr_t content_at_index_method_value = 23;
constexpr std::uintptr_t content_at_method_value = 24;
constexpr std::uintptr_t factory_method_value = 25;
constexpr std::uintptr_t story_chunk_class_value = 31;
constexpr std::uintptr_t literal_value_class_value = 32;
constexpr std::uintptr_t condition_class_value = 33;
constexpr std::uintptr_t divert_class_value = 34;
constexpr std::uintptr_t array_content_class_value = 35;
constexpr std::uintptr_t story_superclass_value = 36;
constexpr std::uintptr_t append_string_selector_value = 41;
constexpr std::uintptr_t evaluate_in_chunk_selector_value = 42;
constexpr std::uintptr_t append_string_method_value = 51;
constexpr std::uintptr_t literal_value_method_value = 52;
constexpr std::uintptr_t condition_method_value = 53;
constexpr std::uintptr_t divert_method_value = 54;
constexpr std::uintptr_t array_content_method_value = 55;

enum class StoryContract : std::size_t {
    append_string,
    literal_value,
    condition,
    divert,
    array_content,
    count,
};

constexpr auto no_story_contract = static_cast<std::size_t>(StoryContract::count);

bool expose_construct = true;
bool expose_path = true;
bool expose_content_at_index = true;
bool expose_content_at = true;
bool expose_factory = true;
bool wrong_construct_encoding = false;
bool wrong_content_at_implementation = false;
std::size_t missing_story_class = no_story_contract;
std::size_t missing_story_method = no_story_contract;
std::size_t inherited_story_method = no_story_contract;
std::size_t wrong_story_encoding = no_story_contract;
std::size_t wrong_story_implementation = no_story_contract;

ObjcId construct_output_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId path_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId content_at_index_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId content_at_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId unexpected_content_at_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId factory_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId append_string_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId literal_value_evaluate_in_chunk_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId condition_evaluate_in_chunk_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId divert_evaluate_in_chunk_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId array_content_evaluate_in_chunk_imp(ObjcId, Selector, ...) {
    return nullptr;
}

ObjcId unexpected_story_imp(ObjcId, Selector, ...) {
    return nullptr;
}

std::size_t story_contract_for_class(std::uintptr_t cls) {
    switch (cls) {
    case story_chunk_class_value:
        return static_cast<std::size_t>(StoryContract::append_string);
    case literal_value_class_value:
        return static_cast<std::size_t>(StoryContract::literal_value);
    case condition_class_value:
        return static_cast<std::size_t>(StoryContract::condition);
    case divert_class_value:
        return static_cast<std::size_t>(StoryContract::divert);
    case array_content_class_value:
        return static_cast<std::size_t>(StoryContract::array_content);
    default:
        return no_story_contract;
    }
}

std::size_t story_contract_for_method(ObjcMethod method) {
    const auto value = reinterpret_cast<std::uintptr_t>(method);
    return value >= append_string_method_value && value <= array_content_method_value
        ? value - append_string_method_value
        : no_story_contract;
}

ObjcClass fake_get_class(const char* name) {
    if (std::strcmp(name, "CombatTextGenerator") == 0) return class_at(combat_class_value);
    if (std::strcmp(name, "TextGenContent") == 0) return class_at(text_gen_class_value);
    std::uintptr_t story_class{};
    if (std::strcmp(name, "INKStoryChunk") == 0) story_class = story_chunk_class_value;
    if (std::strcmp(name, "INKLiteralValueContentElement") == 0) {
        story_class = literal_value_class_value;
    }
    if (std::strcmp(name, "INKConditionContentElement") == 0) story_class = condition_class_value;
    if (std::strcmp(name, "INKDivertContentElement") == 0) story_class = divert_class_value;
    if (std::strcmp(name, "INKArrayContentElement") == 0) story_class = array_content_class_value;
    if (story_class && missing_story_class != story_contract_for_class(story_class)) {
        return class_at(story_class);
    }
    return nullptr;
}

ObjcClass fake_object_get_class(ObjcId object) {
    return object == reinterpret_cast<ObjcId>(class_at(text_gen_class_value))
        ? class_at(text_gen_meta_value)
        : nullptr;
}

Selector fake_selector(const char* name) {
    if (std::strcmp(name, "constructOutputFrom:") == 0) return selector_at(construct_selector_value);
    if (std::strcmp(name, "path") == 0) return selector_at(path_selector_value);
    if (std::strcmp(name, "contentAtIndex:") == 0) return selector_at(content_at_index_selector_value);
    if (std::strcmp(name, "contentAt:") == 0) return selector_at(content_at_selector_value);
    if (std::strcmp(name, "contentIn:atPath:cycleCounts:") == 0) return selector_at(factory_selector_value);
    if (std::strcmp(name, "appendString:") == 0) return selector_at(append_string_selector_value);
    if (std::strcmp(name, "evaluateInChunk:") == 0) {
        return selector_at(evaluate_in_chunk_selector_value);
    }
    return nullptr;
}

ObjcMethod fake_instance_method(ObjcClass cls, Selector selector) {
    const auto story_contract =
        story_contract_for_class(reinterpret_cast<std::uintptr_t>(cls));
    if (story_contract != no_story_contract && missing_story_method == story_contract) {
        return nullptr;
    }
    if (cls == class_at(combat_class_value) && selector == selector_at(construct_selector_value)) {
        return expose_construct ? method_at(construct_method_value) : nullptr;
    }
    if (cls == class_at(text_gen_class_value) && selector == selector_at(path_selector_value)) {
        return expose_path ? method_at(path_method_value) : nullptr;
    }
    if (cls == class_at(text_gen_class_value) && selector == selector_at(content_at_index_selector_value)) {
        return expose_content_at_index ? method_at(content_at_index_method_value) : nullptr;
    }
    if (cls == class_at(text_gen_class_value) && selector == selector_at(content_at_selector_value)) {
        return expose_content_at ? method_at(content_at_method_value) : nullptr;
    }
    if (cls == class_at(text_gen_meta_value) && selector == selector_at(factory_selector_value)) {
        return expose_factory ? method_at(factory_method_value) : nullptr;
    }
    if (cls == class_at(story_chunk_class_value) &&
        selector == selector_at(append_string_selector_value)) {
        return method_at(append_string_method_value);
    }
    if (cls == class_at(literal_value_class_value) &&
        selector == selector_at(evaluate_in_chunk_selector_value)) {
        return method_at(literal_value_method_value);
    }
    if (cls == class_at(condition_class_value) &&
        selector == selector_at(evaluate_in_chunk_selector_value)) {
        return method_at(condition_method_value);
    }
    if (cls == class_at(divert_class_value) &&
        selector == selector_at(evaluate_in_chunk_selector_value)) {
        return method_at(divert_method_value);
    }
    if (cls == class_at(array_content_class_value) &&
        selector == selector_at(evaluate_in_chunk_selector_value)) {
        return method_at(array_content_method_value);
    }
    if (cls == class_at(story_superclass_value) &&
        inherited_story_method != no_story_contract) {
        const auto expected_selector = inherited_story_method ==
                static_cast<std::size_t>(StoryContract::append_string)
            ? selector_at(append_string_selector_value)
            : selector_at(evaluate_in_chunk_selector_value);
        return selector == expected_selector
            ? method_at(append_string_method_value + inherited_story_method)
            : nullptr;
    }
    return nullptr;
}

ObjcClass fake_get_superclass(ObjcClass cls) {
    const auto contract = story_contract_for_class(reinterpret_cast<std::uintptr_t>(cls));
    return contract != no_story_contract && inherited_story_method == contract
        ? class_at(story_superclass_value)
        : nullptr;
}

const char* fake_encoding(ObjcMethod method) {
    if (method == method_at(construct_method_value)) {
        return wrong_construct_encoding ? "@16@0:4@8i12" : "@12@0:4@8";
    }
    if (method == method_at(path_method_value)) return "@8@0:4";
    if (method == method_at(content_at_index_method_value)) return "@12@0:4i8";
    if (method == method_at(content_at_method_value)) return "@12@0:4@8";
    if (method == method_at(factory_method_value)) return "@20@0:4@8@12@16";
    const auto story_contract = story_contract_for_method(method);
    if (story_contract != no_story_contract) {
        return wrong_story_encoding == story_contract ? "@16@0:4@8i12" : "v12@0:4@8";
    }
    return nullptr;
}

Imp fake_implementation(ObjcMethod method) {
    if (method == method_at(construct_method_value)) return &construct_output_imp;
    if (method == method_at(path_method_value)) return &path_imp;
    if (method == method_at(content_at_index_method_value)) return &content_at_index_imp;
    if (method == method_at(content_at_method_value)) {
        return wrong_content_at_implementation ? &unexpected_content_at_imp : &content_at_imp;
    }
    if (method == method_at(factory_method_value)) return &factory_imp;
    const auto story_contract = story_contract_for_method(method);
    if (wrong_story_implementation == story_contract) return &unexpected_story_imp;
    if (method == method_at(append_string_method_value)) return &append_string_imp;
    if (method == method_at(literal_value_method_value)) return &literal_value_evaluate_in_chunk_imp;
    if (method == method_at(condition_method_value)) return &condition_evaluate_in_chunk_imp;
    if (method == method_at(divert_method_value)) return &divert_evaluate_in_chunk_imp;
    if (method == method_at(array_content_method_value)) return &array_content_evaluate_in_chunk_imp;
    return nullptr;
}

RuntimeApi fake_runtime() {
    RuntimeApi api{};
    api.objc_getClass = &fake_get_class;
    api.sel_registerName = &fake_selector;
    api.class_getInstanceMethod = &fake_instance_method;
    api.class_getSuperclass = &fake_get_superclass;
    api.method_getImplementation = &fake_implementation;
    api.method_getTypeEncoding = &fake_encoding;
    api.object_getClass = &fake_object_get_class;
    return api;
}

bool story_contract_valid(const StoryBranchMethods& result, std::size_t contract) {
    switch (static_cast<StoryContract>(contract)) {
    case StoryContract::append_string:
        return result.append;
    case StoryContract::literal_value:
        return result.literal;
    case StoryContract::condition:
        return result.condition;
    case StoryContract::divert:
        return result.divert;
    case StoryContract::array_content:
        return result.array;
    case StoryContract::count:
        return false;
    }
    return false;
}

void reset_metadata() {
    expose_construct = true;
    expose_path = true;
    expose_content_at_index = true;
    expose_content_at = true;
    expose_factory = true;
    wrong_construct_encoding = false;
    wrong_content_at_implementation = false;
    missing_story_class = no_story_contract;
    missing_story_method = no_story_contract;
    inherited_story_method = no_story_contract;
    wrong_story_encoding = no_story_contract;
    wrong_story_implementation = no_story_contract;
}

}

SFH_TEST(dynamic_sentence_abi_locks_recursive_construct_output_boundary) {
    reset_metadata();
    const auto result = inspect_dynamic_sentence_runtime(fake_runtime());

    SFH_REQUIRE(result.construct_output);
    SFH_REQUIRE(result.direct_children);
    SFH_REQUIRE(result.path);
}

SFH_TEST(dynamic_sentence_abi_uses_live_implementation_not_expected_rva) {
    reset_metadata();
    const auto result = inspect_dynamic_sentence_runtime(fake_runtime());
    SFH_REQUIRE(result.construct_output);
    SFH_REQUIRE(result.construct_output == &construct_output_imp);
    SFH_REQUIRE(result.path == &path_imp);
}

SFH_TEST(dynamic_sentence_abi_does_not_mistake_text_gen_factory_for_evaluation) {
    reset_metadata();
    expose_construct = false;
    const auto result = inspect_dynamic_sentence_runtime(fake_runtime());

    SFH_REQUIRE(!result.construct_output);
    SFH_REQUIRE(!result.direct_children);
    SFH_REQUIRE(!result.path);
}

SFH_TEST(dynamic_sentence_abi_requires_child_accessors_and_stable_path) {
    reset_metadata();
    expose_path = false;
    expose_content_at = false;
    const auto result = inspect_dynamic_sentence_runtime(fake_runtime());

    SFH_REQUIRE(result.construct_output);
    SFH_REQUIRE(!result.direct_children);
    SFH_REQUIRE(!result.path);
}

SFH_TEST(dynamic_sentence_abi_rejects_wrong_target_abi) {
    reset_metadata();
    wrong_construct_encoding = true;
    const auto result = inspect_dynamic_sentence_runtime(fake_runtime());

    SFH_REQUIRE(!result.construct_output);
    SFH_REQUIRE(!result.direct_children);
    SFH_REQUIRE(!result.path);
}

SFH_TEST(dynamic_sentence_abi_accepts_moved_accessor_implementation) {
    reset_metadata();
    wrong_content_at_implementation = true;
    const auto result = inspect_dynamic_sentence_runtime(fake_runtime());

    SFH_REQUIRE(result.construct_output);
    SFH_REQUIRE(result.direct_children);
    SFH_REQUIRE(result.path);
}

SFH_TEST(story_branch_abi_enables_only_for_the_five_method_contracts) {
    reset_metadata();
    const auto result = inspect_story_branch_runtime(fake_runtime());

    SFH_REQUIRE(result.complete());
    SFH_REQUIRE(result.append);
    SFH_REQUIRE(result.literal);
    SFH_REQUIRE(result.condition);
    SFH_REQUIRE(result.divert);
    SFH_REQUIRE(result.array);
    SFH_REQUIRE(result.append == &append_string_imp);
    SFH_REQUIRE(result.literal ==
                &literal_value_evaluate_in_chunk_imp);
    SFH_REQUIRE(result.condition ==
                &condition_evaluate_in_chunk_imp);
    SFH_REQUIRE(result.divert ==
                &divert_evaluate_in_chunk_imp);
    SFH_REQUIRE(result.array ==
                &array_content_evaluate_in_chunk_imp);
}

SFH_TEST(story_branch_abi_uses_live_implementations_not_expected_rva) {
    reset_metadata();
    const auto result = inspect_story_branch_runtime(fake_runtime());
    SFH_REQUIRE(result.complete());
    SFH_REQUIRE(result.append == &append_string_imp);
}

SFH_TEST(story_branch_abi_independently_rejects_every_invalid_structural_contract) {
    for (std::size_t contract = 0; contract != no_story_contract; ++contract) {
        reset_metadata();
        missing_story_class = contract;
        auto result = inspect_story_branch_runtime(fake_runtime());
        SFH_REQUIRE(!result.complete());
        SFH_REQUIRE(!story_contract_valid(result, contract));

        reset_metadata();
        missing_story_method = contract;
        result = inspect_story_branch_runtime(fake_runtime());
        SFH_REQUIRE(!result.complete());
        SFH_REQUIRE(!story_contract_valid(result, contract));

        reset_metadata();
        inherited_story_method = contract;
        result = inspect_story_branch_runtime(fake_runtime());
        SFH_REQUIRE(!result.complete());
        SFH_REQUIRE(!story_contract_valid(result, contract));

        reset_metadata();
        wrong_story_encoding = contract;
        result = inspect_story_branch_runtime(fake_runtime());
        SFH_REQUIRE(!result.complete());
        SFH_REQUIRE(!story_contract_valid(result, contract));

    }
}

SFH_TEST(story_branch_abi_accepts_moved_live_implementation) {
    reset_metadata();
    wrong_story_implementation = static_cast<std::size_t>(StoryContract::condition);
    const auto result = inspect_story_branch_runtime(fake_runtime());
    SFH_REQUIRE(result.complete());
    SFH_REQUIRE(result.condition == &unexpected_story_imp);
}

SFH_TEST(story_branch_abi_fails_closed_without_superclass_introspection) {
    reset_metadata();
    auto api = fake_runtime();
    api.class_getSuperclass = nullptr;

    const auto result = inspect_story_branch_runtime(api);
    SFH_REQUIRE(!result.complete());
}
