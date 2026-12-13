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

class CompiledPunctuationRules {
public:
    explicit CompiledPunctuationRules(PunctuationRules rules);
    const PunctuationRules& rules() const noexcept;
    bool matches_only_punctuation() const noexcept;
    bool repair(std::string_view input, std::string& output, bool validated = false) const;
    bool repair(std::string_view input, std::string& output, bool validated,
                bool* invalid_utf8) const;

private:
    friend bool repair_chinese_interword_append_utf8(
        std::string_view, std::size_t, struct InterwordAppendCursor&, std::string&,
        const CompiledPunctuationRules&);
    struct State;
    std::shared_ptr<const State> state_;
};

struct InterwordAppendCursor {
    std::size_t size{};
    std::size_t suffix{};
    std::size_t scan{};
    bool markup_seen{};
    bool in_tag{};
    bool has_cjk_context{};
    char quote{};
};

// The caller supplies an append boundary into the same backing string.
// Discard the cursor whenever the backing string is replaced or mutated separately.
bool repair_chinese_interword_append_utf8(
    std::string_view input, std::size_t boundary, InterwordAppendCursor& cursor,
    std::string& output, const PunctuationRules& rules);
bool repair_chinese_interword_append_utf8(
    std::string_view input, std::size_t boundary, InterwordAppendCursor& cursor,
    std::string& output, const CompiledPunctuationRules& rules);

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
