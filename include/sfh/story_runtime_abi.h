#pragma once

#include "sfh/runtime_bridge.h"

namespace sfh {

Imp direct_method_imp(const RuntimeApi& api, ObjcClass owner, Selector selector,
                      std::string_view encoding) noexcept;

struct DynamicSentenceMethods {
    Imp construct_output{};
    Imp path{};
    bool direct_children{};
};

struct StoryBranchMethods {
    Imp array{};
    Imp literal{};
    Imp condition{};
    Imp divert{};
    Imp append{};

    bool complete() const noexcept { return array && literal && condition && divert && append; }
};

DynamicSentenceMethods inspect_dynamic_sentence_runtime(const RuntimeApi& api) noexcept;
StoryBranchMethods inspect_story_branch_runtime(const RuntimeApi& api) noexcept;

}
