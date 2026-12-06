#pragma once

#include "sfh/hook_control.h"
#include "sfh/config.h"
#include "sfh/locale.h"
#include "sfh/log.h"
#include "sfh/runtime_bridge.h"

#include <memory>
#include <string>
#include <string_view>

namespace sfh {

// Pure chain boundary shared by the combat result hook and the single
// INKStoryChunk append owner. Invoke it once on the final composed UTF-8
// result, never on individual slots. `input` is never changed; `output` is
// assigned only when this returns true, so false is an exact pass-through.
// Reapplying a successful replacement is idempotent: it returns false until
// new malformed boundaries are introduced. Set apply_punctuation_rules false
// only for the later CJK interword-space pass owned by the append hook.
bool repair_chinese_boundaries_utf8(
    std::string_view input, std::string& output, const PunctuationRules& rules,
    bool apply_punctuation_rules = true);

class PunctuationHookState {
public:
    struct State;

    PunctuationHookState(const RuntimeApi& api, bool enabled, const LocaleState* locale_state,
                         Logger* logger = nullptr, PunctuationRules rules = {}) noexcept;
    PunctuationHookState(const RuntimeApi& api, bool enabled, bool static_zh,
                         Logger* logger = nullptr, PunctuationRules rules = {}) noexcept;
    // The combat pronoun method is optional and shares the punctuation transaction.
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}
