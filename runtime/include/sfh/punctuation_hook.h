#pragma once

#include "sfh/hook_control.h"
#include "sfh/config.h"
#include "sfh/locale.h"
#include "sfh/log.h"
#include "sfh/utf8.h"

#include <memory>
#include <string>
#include <string_view>

namespace sfh {

// Assigns output only when the input needs a repair.
bool repair_chinese_boundaries_utf8(
    std::string_view input, std::string& output, const PunctuationRules& rules,
    bool apply_punctuation_rules = true);

class CompiledPunctuationRules {
public:
    explicit CompiledPunctuationRules(PunctuationRules rules);
    const PunctuationRules& rules() const noexcept;
    bool repair(std::string_view input, std::string& output, bool validated = false) const {
        return repair(input, output, validated, nullptr);
    }
    bool repair(std::string_view input, std::string& output, bool validated, bool* invalid_utf8) const;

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
    bool in_tag{};
    bool has_cjk_context{};
    char quote{};

    static bool starts_tag(char value) noexcept {
        return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') || value == '/';
    }

    bool closes_tag(char value) noexcept {
        if (quote) {
            if (value == quote) quote = 0;
        } else if (value == '\'' || value == '"') {
            quote = value;
        } else {
            return value == '>';
        }
        return false;
    }

    // Resume at a pending '<' or inside a quoted attribute split across appends.
    bool advance(std::string_view input, std::size_t boundary, unsigned context, bool track_cjk) noexcept {
        if (boundary > input.size()) {
            *this = {};
            return false;
        }
        const bool continuing = boundary == size;
        if (!continuing) {
            *this = {};
            const auto prefix = input.substr(0, boundary);
            if (prefix.find('<') == input.npos) {
                scan = suffix = interword_seam(prefix, context);
                for (auto end = scan; track_cjk && end && !has_cjk_context;)
                    has_cjk_context = cjk_context(bmp_at(prefix, --end));
            }
        }
        const auto added = input.substr(continuing ? boundary : suffix);
        if (!valid_utf8(added) || added.find('\0') != added.npos) {
            *this = {};
            return false;
        }
        size = input.size();
        for (; scan < size; ++scan) {
            const char value = input[scan];
            if (in_tag) {
                if (closes_tag(value)) in_tag = false;
            } else if (value == '<') {
                if (scan + 1 == size) break;
                in_tag = starts_tag(input[scan + 1]);
            } else if (track_cjk && !has_cjk_context) {
                has_cjk_context = cjk_context(bmp_at(input, scan));
            }
        }
        return !in_tag;
    }

    static bool cjk_context(std::uint32_t value) noexcept {
        return (value >= 0x2e80 && value <= 0x9fff) || (value >= 0xf900 && value <= 0xfaff) ||
            (value >= 0xff00 && value <= 0xffef);
    }

    static std::uint32_t bmp_at(std::string_view input, std::size_t start) noexcept {
        const auto lead = static_cast<unsigned char>(input[start]);
        if (lead < 0x80) return lead;
        if (lead < 0xc2 || lead >= 0xf0 || input.size() - start < (lead < 0xe0 ? 2u : 3u)) return 0;
        const auto second = static_cast<unsigned char>(input[start + 1]) & 0x3f;
        if (lead < 0xe0) return ((lead & 0x1f) << 6) | second;
        const auto third = static_cast<unsigned char>(input[start + 2]) & 0x3f;
        return ((lead & 0xf) << 12) | (second << 6) | third;
    }

    static constexpr std::u32string_view marks = U",、，.。!！?？:：;；”—’";

    static bool punctuation(std::uint32_t value) noexcept {
        return value == 0x2026 || marks.find(value) != marks.npos;
    }

    static bool punctuation_space(std::uint32_t value) noexcept {
        return value == ' ' || value == '\t' || value == 0x3000 || value == 0x00a0;
    }

    static bool inline_tag(std::string_view tag) noexcept {
        tag.remove_prefix(tag.starts_with("</") ? 2 : 1);
        const auto name = tag.substr(0, tag.find_first_of(" \t\r\n/>"));
        return name == "i" || name == "b" || name == "u" || name == "em" ||
            name == "strong" || name == "font" || name == "span" || name == "color";
    }

    static std::size_t interword_seam(std::string_view input, unsigned context) noexcept {
        std::size_t end = input.size();
        // Preserve a character of context plus the entire trailing run of marks and
        // style tags. Custom rules can consume up to eight visible codepoints.
        while (end != 0) {
            auto start = end - 1;
            if (input[start] == '>') {
                const auto open = input.rfind('<', start);
                if (open != input.npos && open + 1 < start &&
                    starts_tag(input[open + 1]) && inline_tag(input.substr(open, end - open))) {
                    end = open;
                    continue;
                }
                return end;
            }
            while (start != 0 && (static_cast<unsigned char>(input[start]) & 0xc0) == 0x80) --start;
            const auto value = bmp_at(input, start);
            end = start;
            if (!punctuation_space(value) && !punctuation(value) && --context == 0) return start;
        }
        return 0;
    }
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

    PunctuationHookState(const RuntimeApi& api, bool combat_cleanup_enabled, const LocaleState* locale_state,
                         Logger* logger = nullptr, PunctuationRules rules = {}) noexcept;
    PunctuationHookState(const RuntimeApi& api, bool combat_cleanup_enabled, bool static_zh,
                         Logger* logger = nullptr, PunctuationRules rules = {}) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}
