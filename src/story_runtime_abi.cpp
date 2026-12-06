#include "sfh/story_runtime_abi.h"

#include <array>

namespace sfh {

Imp direct_method_imp(const RuntimeApi& api, ObjcClass owner, Selector selector,
                      std::string_view encoding) noexcept {
    if (!owner || !selector || !api.class_getInstanceMethod || !api.class_getSuperclass ||
        !api.method_getTypeEncoding || !api.method_getImplementation) return nullptr;
    const auto method = api.class_getInstanceMethod(owner, selector);
    if (!method || !encoding_equals(api.method_getTypeEncoding(method), encoding)) return nullptr;
    std::array<ObjcClass, 64> visited{};
    std::size_t count{};
    for (auto parent = api.class_getSuperclass(owner); parent; parent = api.class_getSuperclass(parent)) {
        if (parent == owner || count == visited.size()) return nullptr;
        for (std::size_t index{}; index < count; ++index) if (visited[index] == parent) return nullptr;
        visited[count++] = parent;
        if (api.class_getInstanceMethod(parent, selector) == method) return nullptr;
    }
    return api.method_getImplementation(method);
}

DynamicSentenceMethods inspect_dynamic_sentence_runtime(const RuntimeApi& api) noexcept {
    if (!api.objc_getClass || !api.sel_registerName) return {};
    const auto combat = api.objc_getClass("CombatTextGenerator");
    const auto content = api.objc_getClass("TextGenContent");
    if (!combat || !content) return {};
    const auto construct = direct_method_imp(api, combat, api.sel_registerName("constructOutputFrom:"), "@12@0:4@8");
    if (!construct) return {};
    return {construct, direct_method_imp(api, content, api.sel_registerName("path"), "@8@0:4"),
            direct_method_imp(api, content, api.sel_registerName("contentAtIndex:"), "@12@0:4i8") &&
            direct_method_imp(api, content, api.sel_registerName("contentAt:"), "@12@0:4@8")};
}

StoryBranchMethods inspect_story_branch_runtime(const RuntimeApi& api) noexcept {
    if (!api.objc_getClass || !api.sel_registerName) return {};
    const auto evaluate = api.sel_registerName("evaluateInChunk:");
    const auto target = [&](const char* owner, Selector selector) {
        return direct_method_imp(api, api.objc_getClass(owner), selector, "v12@0:4@8");
    };
    return {target("INKArrayContentElement", evaluate), target("INKLiteralValueContentElement", evaluate),
            target("INKConditionContentElement", evaluate), target("INKDivertContentElement", evaluate),
            target("INKStoryChunk", api.sel_registerName("appendString:"))};
}

}
