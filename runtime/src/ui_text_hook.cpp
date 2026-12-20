#include "sfh/ui_text_hook.h"
#include "pak_route_hook.h"

#include "sfh/locale.h"
#include "sfh/utf8.h"
#include "sfh/objc_objects.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <unordered_map>

namespace sfh {
namespace {

constexpr std::string_view format_encoding = "@20@0:4@8@12*16";
constexpr std::string_view setter_encoding = "v12@0:4@8";
constexpr std::string_view button_encoding = "v16@0:4@8i12";
constexpr std::string_view tooltip_encoding = "@16@0:4@8i12";
constexpr std::string_view attr_init_encoding = "@16@0:4@8@12";
constexpr std::string_view noarg_encoding = "@8@0:4";
constexpr std::string_view obj_arg_encoding = "@12@0:4@8";
constexpr std::string_view int_arg_encoding = "@12@0:4i8";
constexpr std::string_view dialogue_encoding = "@20@0:4@8i12@16";
constexpr std::string_view dice_value_encoding = "@16@0:4i8i12";
constexpr std::size_t capture_max_length = 240;
constexpr std::size_t capture_limit = 2000;

enum Target : std::size_t {
    format,
    append_format,
    string_by_appending_format,
    label,
    button,
    alert_title,
    alert_message,
    attributed_label,
    tooltip_init,
    attr_init,
    mutable_attr_init,
    append_string,
    summary_initial,
    summary_clues,
    summary_events,
    dice_option,
    alert_button_title,
    dice_dialogue,
    dice_value,
    dice_verb,
    target_count
};

struct FormatLayout {
    std::uint8_t slots{};
    std::uint16_t object_mask{};
};

FormatLayout parse_format_layout(std::string_view fmt) noexcept {
    if constexpr (sizeof(void*) != 4 || sizeof(ObjcId) != 4) return {};
    struct Spec {
        std::uint8_t slots{};
        bool is_object{};
    };
    std::array<Spec, 16> specs{};
    std::size_t count{};
    std::uint32_t seen_pos{};
    bool has_pos{};
    bool has_seq{};
    for (std::size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] != '%') continue;
        if (++i == fmt.size()) return {};
        if (fmt[i] == '%') continue;

        std::size_t pos_index{};
        if (fmt[i] >= '1' && fmt[i] <= '9') {
            std::size_t j = i;
            while (j < fmt.size() && fmt[j] >= '0' && fmt[j] <= '9') {
                pos_index = pos_index * 10 + static_cast<std::size_t>(fmt[j] - '0');
                if (pos_index > 16) return {};
                ++j;
            }
            if (j < fmt.size() && fmt[j] == '$') {
                has_pos = true;
                i = j + 1;
            } else {
                pos_index = 0;
            }
        }
        if (pos_index == 0) has_seq = true;
        if (has_pos && has_seq) return {};

        while (i < fmt.size() && std::string_view("-+ #0'").find(fmt[i]) != std::string_view::npos) ++i;
        if (i < fmt.size() && fmt[i] == '*') {
            if (has_pos || count >= 16) return {};
            specs[count++] = {1, false};
            ++i;
        } else {
            while (i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') ++i;
        }
        if (i < fmt.size() && fmt[i] == '.') {
            ++i;
            if (i < fmt.size() && fmt[i] == '*') {
                if (has_pos || count >= 16) return {};
                specs[count++] = {1, false};
                ++i;
            } else {
                while (i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') ++i;
            }
        }
        bool long_long{};
        if (i + 1 < fmt.size() && fmt[i] == 'h' && fmt[i + 1] == 'h') {
            i += 2;
        } else if (i + 1 < fmt.size() && fmt[i] == 'l' && fmt[i + 1] == 'l') {
            long_long = true;
            i += 2;
        } else if (i < fmt.size() && (fmt[i] == 'h' || fmt[i] == 'l' || fmt[i] == 'z')) {
            ++i;
        }
        if (i >= fmt.size()) return {};

        const char conv = fmt[i];
        Spec spec{};
        if (conv == '@') {
            if (long_long) return {};
            spec = {1, true};
        } else if (std::string_view("diuoxX").find(conv) != std::string_view::npos) {
            spec = {static_cast<std::uint8_t>(long_long ? 2 : 1), false};
        } else if (std::string_view("fFeEgGaA").find(conv) != std::string_view::npos) {
            if (long_long) return {};
            spec = {2, false};
        } else if (conv == 'c' || conv == 's' || conv == 'p') {
            if (long_long) return {};
            spec = {1, false};
        } else {
            return {};
        }

        if (pos_index != 0) {
            const auto idx = pos_index - 1;
            const auto bit = std::uint32_t{1} << idx;
            if ((seen_pos & bit) &&
                (specs[idx].slots != spec.slots || specs[idx].is_object != spec.is_object)) {
                return {};
            }
            specs[idx] = spec;
            seen_pos |= bit;
            if (pos_index > count) count = pos_index;
        } else {
            if (count >= 16) return {};
            specs[count++] = spec;
        }
    }
    if (has_pos && seen_pos != ((std::uint32_t{1} << count) - 1u)) return {};
    FormatLayout layout{};
    for (std::size_t idx = 0; idx < count; ++idx) {
        if (static_cast<std::size_t>(layout.slots) + specs[idx].slots > 16) return {};
        if (specs[idx].is_object) layout.object_mask |= static_cast<std::uint16_t>(1u << layout.slots);
        layout.slots = static_cast<std::uint8_t>(layout.slots + specs[idx].slots);
    }
    return layout.object_mask ? layout : FormatLayout{};
}

FormatLayout ui_composition_layout(std::string_view text) noexcept {
    if (text == "%@ %@") return {2, 0b11u};
    if (text == " %@ " || text == " %@") return {1, 0b1u};
    return {};
}

struct TextHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view text) const noexcept {
        return std::hash<std::string_view>{}(text);
    }
};

using ReverseMap = std::unordered_map<std::string_view, const char*>;

struct Dictionary {
    struct Entry {
        Entry(std::string_view translation, FormatLayout format_layout = {})
            : text(translation), layout(format_layout) {}
        std::string text;
        FormatLayout layout{};
        mutable std::atomic<ObjcId> retained{};
    };
    std::unordered_map<std::string, Entry, TextHash, std::equal_to<>> entries;
    std::size_t max_length{};
    std::uint64_t lengths{};

    bool add(std::string_view source, std::string_view translation, ReverseMap* reverse) {
        if (source.empty() || translation.empty() || source.find('\0') != source.npos ||
            translation.find('\0') != translation.npos) return false;
        const auto [entry, inserted] = entries.try_emplace(std::string(source), translation,
                                                          reverse ? FormatLayout{} : parse_format_layout(source));
        if (!inserted) return false;
        if (reverse) reverse->try_emplace(entry->second.text, entry->first.c_str());
        max_length = (std::max)(max_length, source.size());
        lengths |= std::uint64_t{1} << (source.size() % 64);
        return true;
    }
};

std::string unescape_tsv(std::string_view field) {
    std::string text;
    text.reserve(field.size());
    for (std::size_t i = 0; i < field.size(); ++i) {
        if (field[i] != '\\') { text.push_back(field[i]); continue; }
        if (++i == field.size()) return {};
        switch (field[i]) {
        case '\\': text.push_back('\\'); break;
        case 'n': text.push_back('\n'); break;
        case 'r': text.push_back('\r'); break;
        case 't': text.push_back('\t'); break;
        default: return {};
        }
    }
    return text;
}

bool read_tsv(std::string_view text, Dictionary& exact, Dictionary& formats, ReverseMap& reverse_exact) {
    if (!valid_utf8(text)) return false;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        auto row = text.substr(0, newline);
        text.remove_prefix(newline == text.npos ? text.size() : newline + 1);
        if (row.ends_with('\r')) row.remove_suffix(1);
        if (row.empty()) continue;
        const auto tab = row.find('\t');
        if (tab == row.npos) return false;
        const auto kind = row.substr(0, tab);
        row.remove_prefix(tab + 1);
        const auto value = row.find('\t');
        if (value == row.npos || row.find('\t', value + 1) != row.npos) return false;
        const bool is_format = kind == "format";
        auto* table = kind == "exact" ? &exact : is_format ? &formats : nullptr;
        if (!table ||
            !table->add(unescape_tsv(row.substr(0, value)), unescape_tsv(row.substr(value + 1)),
                        is_format ? nullptr : &reverse_exact))
            return false;
    }
    return true;
}

struct ConstantStringEntry {
    std::atomic<ObjcId> key{};
    ObjcId result{};
    FormatLayout layout{};
};

}

struct UiTextHookState::State {
    explicit State(const RuntimeApi& runtime) noexcept : api(runtime) {}
    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    const LocaleState* locale_state{};
    HookGate* gate{};
    Dictionary exact;
    Dictionary formats;
    ReverseMap reverse_exact;
    ReverseMap dice_choices;
    std::string_view bid_prefix, bid_suffix;
    ObjcClass constant_string_class{};
    ObjcClass ns_string_class{};
    Selector init_format_sel{};
    Selector append_string_sel{};
    Selector append_copy_sel{};
    std::array<ConstantStringEntry, 256> exact_constants{};
    std::array<ConstantStringEntry, 256> format_constants{};
    std::filesystem::path capture_path;
    std::ofstream capture_output;
    std::set<std::string, std::less<>> captured;
    std::size_t capture_count{};
    std::mutex capture_mutex;
    std::array<ObjcMethod, target_count> methods{};
    std::array<OriginalImpSlot, target_count> originals;
    bool stage_started{};
    std::atomic<bool> active{};
};

namespace {

HookStateSlot<UiTextHookState::State> installed;
std::mutex install_mutex;
// Keep a retired callback state alive so a captured replacement IMP can
// forward to its original implementation after rollback.
std::atomic<std::shared_ptr<UiTextHookState::State>> retired_installed;
thread_local bool translating{};
thread_local int ui_append_depth{};

struct TranslationScope {
    TranslationScope() noexcept : previous(translating) { translating = true; }
    ~TranslationScope() { translating = previous; }
    bool previous;
};

struct UiAppendScope {
    explicit UiAppendScope(bool active) noexcept : enabled(active) {
        if (enabled) ++ui_append_depth;
    }
    ~UiAppendScope() {
        if (enabled) --ui_append_depth;
    }
    bool enabled;
};

bool can_translate(const UiTextHookState::State& state, ObjcId input,
                   const HookGate::CallToken& call) noexcept {
    return input && !translating && call.extension_enabled() &&
        state.active.load(std::memory_order_acquire) &&
        (!state.locale_state || state.locale_state->mode() != LocaleMode::en);
}

void capture_miss(UiTextHookState::State& state, std::string_view text) {
    if (text.size() < 2 || text.size() > capture_max_length || text.starts_with("***") ||
        !std::all_of(text.begin(), text.end(), [](char ch) { return ch >= ' ' && ch <= '~'; }) ||
        text.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") ==
            std::string_view::npos) {
        return;
    }
    std::lock_guard lock{state.capture_mutex};
    if (state.capture_count >= capture_limit || state.captured.contains(text)) return;
    auto& output = state.capture_output;
    if (!output.is_open()) output.open(state.capture_path, std::ios::app);
    if (output << text << '\n' && output.flush()) {
        state.captured.emplace(text);
        ++state.capture_count;
    }
}

ObjcId lookup_entry_string(const ObjcObjects& objects, const Dictionary::Entry& entry,
                           ObjcId fallback) noexcept {
    auto& cached_value = entry.retained;
    if (const auto retained = cached_value.load(std::memory_order_acquire)) return retained;
    const auto replacement = objects.string_with_utf8(entry.text.c_str());
    if (replacement) {
        if (auto retained = objects.retain(replacement)) {
            ObjcId existing{};
            if (!cached_value.compare_exchange_strong(existing, retained,
                                                       std::memory_order_acq_rel)) {
                objects.release(retained);
                retained = existing;
            }
            return retained;
        }
    }
    return replacement ? replacement : fallback;
}

ObjcId translate_exact(UiTextHookState::State& state, ObjcId input, bool allow_capture = true,
                       bool trim_spaces = false) noexcept {
    const auto& dictionary = state.exact;
    const bool capture = allow_capture && !state.capture_path.empty();
    const auto limit = capture ? (std::max)(capture_max_length, dictionary.max_length)
                               : (trim_spaces ? dictionary.max_length + 8 : dictionary.max_length);
    if (limit == 0) return input;

    ConstantStringEntry* cached{};
    if (!trim_spaces && state.constant_string_class &&
        state.api.object_getClass(input) == state.constant_string_class) {
        const auto index = (reinterpret_cast<std::uintptr_t>(input) >> 2) & 255;
        cached = &state.exact_constants[index];
        if (cached->key.load(std::memory_order_acquire) == input) {
            return cached->result ? cached->result : input;
        }
    }
    const auto remember = [&](ObjcId result) {
        if (!cached) return;
        ObjcId empty{};
        const auto writing = reinterpret_cast<ObjcId>(cached);
        if (cached->key.compare_exchange_strong(empty, writing, std::memory_order_relaxed)) {
            cached->result = result;
            cached->key.store(input, std::memory_order_release);
        }
    };
    try {
        const auto& objects = state.objects;
        const auto* chars = objects.utf8_string(input);
        if (!chars) return input;
        if (!*chars || static_cast<unsigned char>(*chars) > 0x7f) {
            remember(nullptr);
            return input;
        }
        std::size_t length = 1;
        while (length <= limit && chars[length]) ++length;
        if (length > limit) {
            remember(nullptr);
            return input;
        }

        const std::string_view text(chars, length);
        if (length <= dictionary.max_length && (dictionary.lengths >> (length % 64) & 1)) {
            if (const auto entry = dictionary.entries.find(text); entry != dictionary.entries.end()) {
                const auto result = lookup_entry_string(objects, entry->second, input);
                if (result != input && entry->second.retained.load(std::memory_order_acquire) == result)
                    remember(result);
                return result;
            }
        }
        if (trim_spaces) {
            std::size_t lead{};
            while (lead < length && text[lead] == ' ') ++lead;
            std::size_t tail = length;
            while (tail > lead && text[tail - 1] == ' ') --tail;
            if ((lead > 0 || tail < length) && tail > lead) {
                const auto core = text.substr(lead, tail - lead);
                if (core.size() <= dictionary.max_length && (dictionary.lengths >> (core.size() % 64) & 1)) {
                    if (const auto entry = dictionary.entries.find(core); entry != dictionary.entries.end()) {
                        std::string padded;
                        padded.reserve(lead + entry->second.text.size() + (length - tail));
                        padded.append(lead, ' ');
                        padded.append(entry->second.text);
                        padded.append(length - tail, ' ');
                        if (const auto replacement = objects.string_with_utf8(padded.c_str()))
                            return replacement;
                    }
                }
            }
        }
        if (capture) capture_miss(state, text);
        else remember(nullptr);
    } catch (...) {
    }
    return input;
}

struct FormatTranslation {
    ObjcId text{};
    FormatLayout layout{};
    bool matched{};
};

FormatTranslation translate_format(UiTextHookState::State& state, ObjcId input) noexcept {
    const auto& dictionary = state.formats;
    const auto limit = (std::max)(dictionary.max_length, std::size_t{5});
    if (dictionary.entries.empty() && state.exact.entries.empty()) return {input, {}, false};

    ConstantStringEntry* cached{};
    if (state.constant_string_class &&
        state.api.object_getClass(input) == state.constant_string_class) {
        const auto index = (reinterpret_cast<std::uintptr_t>(input) >> 2) & 255;
        cached = &state.format_constants[index];
        if (cached->key.load(std::memory_order_acquire) == input) {
            return cached->result
                ? FormatTranslation{cached->result, cached->layout, true}
                : FormatTranslation{input, {}, false};
        }
    }
    const auto remember = [&](ObjcId result, FormatLayout layout) {
        if (!cached) return;
        ObjcId empty{};
        const auto writing = reinterpret_cast<ObjcId>(cached);
        if (cached->key.compare_exchange_strong(empty, writing, std::memory_order_relaxed)) {
            cached->result = result;
            cached->layout = layout;
            cached->key.store(input, std::memory_order_release);
        }
    };
    try {
        const auto& objects = state.objects;
        const auto* chars = objects.utf8_string(input);
        if (!chars) return {input, {}, false};
        if (!*chars || static_cast<unsigned char>(*chars) > 0x7f) {
            remember(nullptr, {});
            return {input, {}, false};
        }
        std::size_t length = 1;
        while (length <= limit && chars[length]) ++length;
        if (length > limit) {
            remember(nullptr, {});
            return {input, {}, false};
        }

        const std::string_view text(chars, length);
        if (length <= dictionary.max_length && (dictionary.lengths >> (length % 64) & 1)) {
            if (const auto entry = dictionary.entries.find(text); entry != dictionary.entries.end()) {
                const auto result = lookup_entry_string(objects, entry->second, input);
                const auto layout = entry->second.layout;
                if (result != input && entry->second.retained.load(std::memory_order_acquire) == result)
                    remember(result, layout);
                return {result, layout, true};
            }
        }
        if (!state.exact.entries.empty()) {
            if (const auto comp = ui_composition_layout(text); comp.object_mask != 0) {
                remember(input, comp);
                return {input, comp, true};
            }
        }
        remember(nullptr, {});
    } catch (...) {
    }
    return {input, {}, false};
}

void translate_format_arguments(UiTextHookState::State& state, FormatLayout layout,
                                std::va_list arguments,
                                std::array<std::uint32_t, 16>& copy) noexcept {
    if constexpr (sizeof(void*) != 4 || sizeof(ObjcId) != 4) return;
    std::memcpy(copy.data(), arguments, static_cast<std::size_t>(layout.slots) * sizeof(std::uint32_t));
    for (std::uint8_t slot = 0; slot < layout.slots; ++slot) {
        if (((layout.object_mask >> slot) & 1u) == 0) continue;
        const auto raw = reinterpret_cast<ObjcId>(static_cast<std::uintptr_t>(copy[slot]));
        if (!raw) continue;
        const auto replacement = translate_exact(state, raw, false, false);
        if (replacement && replacement != raw) {
            copy[slot] = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(replacement));
        }
    }
}

Imp lookup_validated_imp(const UiTextHookState::State& state, ObjcId receiver, Selector selector,
                         std::string_view encoding) noexcept {
    if (!receiver || !selector || !state.api.object_getClass || !state.api.class_getInstanceMethod ||
        !state.api.method_getTypeEncoding || !state.api.objc_msg_lookup) {
        return nullptr;
    }
    const auto cls = state.api.object_getClass(receiver);
    const auto method = cls ? state.api.class_getInstanceMethod(cls, selector) : nullptr;
    return method && encoding_equals(state.api.method_getTypeEncoding(method), encoding)
        ? state.api.objc_msg_lookup(receiver, selector) : nullptr;
}

ObjcId translated(UiTextHookState::State& state, ObjcId input, const HookGate::CallToken& call,
                  bool allow_capture = true, bool trim_spaces = false) noexcept {
    if (!can_translate(state, input, call)) return input;
    const TranslationScope scope;
    return translate_exact(state, input, allow_capture, trim_spaces);
}

using FormatFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId, std::va_list);
using SetterFn = void (*)(ObjcId, Selector, ObjcId);
using ButtonFn = void (*)(ObjcId, Selector, ObjcId, std::int32_t);
using TooltipInitFn = ObjcId (*)(ObjcId, Selector, ObjcId, std::int32_t);
using AttrInitFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
using NoArgFn = ObjcId (*)(ObjcId, Selector);
using ObjArgFn = ObjcId (*)(ObjcId, Selector, ObjcId);

ObjcId format_new_string(UiTextHookState::State& state, ObjcId format_text,
                         std::va_list arguments, bool translate_it,
                         bool& matched_ui_format) noexcept {
    matched_ui_format = false;
    if (!format_text || !state.ns_string_class || !state.init_format_sel) return nullptr;
    ObjcId effective_fmt = format_text;
    std::array<std::uint32_t, 16> arg_copy{};
    std::va_list effective_args = arguments;
    if (translate_it) {
        const TranslationScope scope;
        const auto result = translate_format(state, format_text);
        effective_fmt = result.text;
        matched_ui_format = result.matched;
        if (result.layout.object_mask != 0 && arguments) {
            translate_format_arguments(state, result.layout, arguments, arg_copy);
            effective_args = reinterpret_cast<std::va_list>(arg_copy.data());
        }
    }
    const TranslationScope scope;
    const auto placeholder = state.objects.alloc(state.ns_string_class);
    if (!placeholder) return nullptr;
    const auto init_imp = lookup_validated_imp(state, placeholder, state.init_format_sel, format_encoding);
    return init_imp
        ? std::bit_cast<FormatFn>(init_imp)(placeholder, state.init_format_sel, effective_fmt,
                                            nullptr, effective_args)
        : nullptr;
}

ObjcId format_hook(ObjcId self, Selector command, ObjcId text, ObjcId locale,
                   std::va_list arguments) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return nullptr;
    if (!active_state) {
        const auto original = std::bit_cast<FormatFn>(state->originals[format].wait());
        return original ? original(self, command, text, locale, arguments) : nullptr;
    }
    const auto call = state->gate->enter();
    const auto original = std::bit_cast<FormatFn>(state->originals[format].wait());
    if (!original) return nullptr;
    if (!can_translate(*state, text, call)) {
        return original(self, command, text, locale, arguments);
    }
    ObjcId effective_fmt = text;
    std::array<std::uint32_t, 16> arg_copy{};
    std::va_list effective_args = arguments;
    {
        const TranslationScope scope;
        const auto result = translate_format(*state, text);
        effective_fmt = result.text;
        if (result.layout.object_mask != 0 && arguments) {
            translate_format_arguments(*state, result.layout, arguments, arg_copy);
            effective_args = reinterpret_cast<std::va_list>(arg_copy.data());
        }
    }
    return original(self, command, effective_fmt, locale, effective_args);
}

void append_format_hook(ObjcId self, Selector, ObjcId text, ...) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state || !self || !text) return;
    std::va_list arguments;
    va_start(arguments, text);
    if (!active_state) {
        bool ignored{};
        if (const auto formatted = format_new_string(*state, text, arguments, false, ignored)) {
            const TranslationScope scope;
            if (const auto imp = lookup_validated_imp(*state, self, state->append_string_sel, setter_encoding)) {
                std::bit_cast<SetterFn>(imp)(self, state->append_string_sel, formatted);
            }
            state->objects.release(formatted);
        }
        va_end(arguments);
        return;
    }
    const auto call = state->gate->enter();
    const bool translate_it = can_translate(*state, text, call);
    bool ignored{};
    if (const auto formatted = format_new_string(*state, text, arguments, translate_it, ignored)) {
        const TranslationScope scope;
        if (const auto imp = lookup_validated_imp(*state, self, state->append_string_sel, setter_encoding)) {
            std::bit_cast<SetterFn>(imp)(self, state->append_string_sel, formatted);
        }
        state->objects.release(formatted);
    }
    va_end(arguments);
}

ObjcId string_by_appending_format_hook(ObjcId self, Selector, ObjcId text, ...) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state || !self || !text) return nullptr;
    std::va_list arguments;
    va_start(arguments, text);
    if (!active_state) {
        bool ignored{};
        const auto formatted = format_new_string(*state, text, arguments, false, ignored);
        va_end(arguments);
        if (!formatted) return nullptr;
        const TranslationScope scope;
        const auto imp = lookup_validated_imp(*state, self, state->append_copy_sel, obj_arg_encoding);
        const auto result = imp ? std::bit_cast<ObjArgFn>(imp)(self, state->append_copy_sel, formatted) : nullptr;
        state->objects.release(formatted);
        return result;
    }
    const auto call = state->gate->enter();
    const bool translate_it = can_translate(*state, text, call);
    bool matched{};
    const auto formatted = format_new_string(*state, text, arguments, translate_it, matched);
    va_end(arguments);
    if (!formatted) return nullptr;
    ObjcId receiver = self;
    if (translate_it && matched) {
        const TranslationScope scope;
        receiver = translate_exact(*state, self, false, false);
    }
    const TranslationScope scope;
    const auto imp = lookup_validated_imp(*state, receiver, state->append_copy_sel, obj_arg_encoding);
    const auto result = imp ? std::bit_cast<ObjArgFn>(imp)(receiver, state->append_copy_sel, formatted) : nullptr;
    state->objects.release(formatted);
    return result;
}

ObjcId dice_option_key(const UiTextHookState::State& state, ObjcId option) noexcept {
    const auto* chars = state.objects.utf8_string(option);
    if (!chars) return option;
    const std::string_view text = chars;
    for (const auto* word : {"Bid", "Call", "Reveal", "Roll", "Continue"}) {
        if (text.find(word) != text.npos) return option;
    }
    const char* key{};
    if (const auto found = state.dice_choices.find(text); found != state.dice_choices.end()) {
        key = found->second;
    } else if ((!state.bid_prefix.empty() || !state.bid_suffix.empty()) &&
               text.starts_with(state.bid_prefix) && text.ends_with(state.bid_suffix)) {
        key = "Bid";
    }
    if (key) {
        if (const auto result = state.objects.string_with_utf8(key)) return result;
    }
    return option;
}

template <Target target>
void setter_hook(ObjcId self, Selector command, ObjcId text) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return;
    if (!active_state) {
        const auto original = std::bit_cast<SetterFn>(state->originals[target].wait());
        if (original) original(self, command, text);
        return;
    }
    const auto call = state->gate->enter();
    if (const auto original = std::bit_cast<SetterFn>(state->originals[target].wait())) {
        if constexpr (target == dice_option) {
            if (can_translate(*state, text, call)) text = dice_option_key(*state, text);
        } else {
            text = translated(*state, text, call);
        }
        original(self, command, text);
    }
}

template <Target target, typename... Extra>
ObjcId indexed_text_hook(ObjcId self, Selector command, std::int32_t value, Extra... extra) noexcept {
    using Fn = ObjcId (*)(ObjcId, Selector, std::int32_t, Extra...);
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return nullptr;
    const auto original = std::bit_cast<Fn>(state->originals[target].wait());
    if (!original) return nullptr;
    if (!active_state) return original(self, command, value, extra...);
    const auto call = state->gate->enter();
    const auto& objects = state->objects;
    if constexpr (target == alert_button_title) {
        const auto title = original(self, command, value);
        if (!can_translate(*state, title, call)) return title;
        if (const auto* chars = objects.utf8_string(title)) {
            const auto found = state->reverse_exact.find(chars);
            if (found != state->reverse_exact.end()) {
                if (const auto key = objects.string_with_utf8(found->second)) return key;
            }
        }
        return title;
    } else {
        if (can_translate(*state, self, call)) {
            if constexpr (target == dice_verb) {
                return objects.string_with_utf8("");
            } else {
                constexpr const char* faces[]{"一点", "二点", "三点", "四点"};
                if (value >= 1 && value <= 4) return objects.string_with_utf8(faces[value - 1]);
            }
        }
        return original(self, command, value, extra...);
    }
}

constexpr std::u32string_view sentence_marks = U".,!?;。，！？；…";

std::u32string dice_lines(std::u32string_view text) {
    constexpr std::u32string_view boundaries = U" \t\n\r　:：、—-()（）[]【】”’\"《》";
    std::u32string lines;
    char32_t close{};
    std::size_t start{};
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (close) {
            if (text[i] != close) continue;
            if (close == U'\'' && i > start && i + 1 < text.size() &&
                text[i - 1] >= U'a' && text[i - 1] <= U'z' &&
                text[i + 1] >= U'a' && text[i + 1] <= U'z') continue;
            lines.append(text.substr(start, i - start));
            close = 0;
            continue;
        }
        if (text[i] == U'“') close = U'”';
        else if (text[i] == U'‘') close = U'’';
        else if (text[i] == U'\'' && (i == 0 || boundaries.find(text[i - 1]) != text.npos ||
                                     sentence_marks.find(text[i - 1]) != text.npos)) close = U'\'';
        if (close) start = i + 1;
    }
    return lines;
}

std::string compose_dice_text(std::u32string_view text, bool dialogue, std::u32string_view bid) {
    const auto close = dialogue ? text.npos : text.find_last_of(U"”’'");
    std::u32string out = dialogue ? dice_lines(text) : std::u32string(text.substr(0, close));
    if (!dialogue && close == text.npos) {
        out += U'“';
    } else if (!out.empty()) {
        if (out.back() == U'，' || out.back() == U',') out.back() = U'。';
        else if (!bid.empty() && sentence_marks.find(out.back()) == text.npos) out += U'。';
    }
    if (!bid.empty()) {
        out += bid;
        if (sentence_marks.find(bid.back()) == text.npos) out += U'。';
    }
    if (!dialogue) {
        if (close == text.npos) out += U'”';
        else out += text.substr(close);
    }
    std::string result;
    for (const auto point : out) append_utf8(point, result);
    return result;
}

ObjcId dice_dialogue_hook(ObjcId self, Selector command, ObjcId text, std::int32_t dialogue, ObjcId appending) noexcept {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, std::int32_t, ObjcId);
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return nullptr;
    const auto original = std::bit_cast<Fn>(state->originals[dice_dialogue].wait());
    if (!original) return nullptr;
    const auto forward = [&] { return original(self, command, text, dialogue, appending); };
    if (!active_state) return forward();
    const auto call = state->gate->enter();
    if (!can_translate(*state, text, call)) return forward();
    const auto& objects = state->objects;
    const auto* chars = objects.utf8_string(text);
    if (!chars) return forward();
    const std::string_view input = chars;
    if (std::all_of(input.begin(), input.end(), [](unsigned char ch) { return ch < 0x80; })) return forward();
    const auto* extra = appending ? objects.utf8_string(appending) : nullptr;
    if (!dialogue && (!extra || !*extra)) return text;
    try {
        std::vector<std::uint32_t> points;
        std::wstring error;
        if (!decode_utf8(input, points, false, error)) return text;
        const std::u32string source(points.begin(), points.end());
        if (!decode_utf8(extra ? extra : "", points, false, error)) return text;
        const std::u32string bid(points.begin(), points.end());
        const auto result = compose_dice_text(source, dialogue != 0, bid);
        return objects.string_with_utf8(result.c_str());
    } catch (...) {
        return text;
    }
}

void attributed_setter_hook(ObjcId self, Selector command, ObjcId attr) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return;
    const auto original = std::bit_cast<SetterFn>(state->originals[attributed_label].wait());
    if (!original) return;
    if (!active_state) {
        original(self, command, attr);
        return;
    }
    const auto call = state->gate->enter();
    if (!can_translate(*state, attr, call)) {
        original(self, command, attr);
        return;
    }

    const TranslationScope scope;
    const auto& objects = state->objects;
    if (const auto plain = objects.attributed_string_text(attr)) {
        const auto replacement = translate_exact(*state, plain);
        if (replacement && replacement != plain) {
            if (const auto length = objects.string_length(plain); length > 0) {
                if (const auto copy = objects.mutable_copy(attr)) {
                    if (objects.replace_characters_in_range(copy, 0, length, replacement)) {
                        original(self, command, copy);
                        objects.release(copy);
                        return;
                    }
                    objects.release(copy);
                }
            }
        }
    }
    original(self, command, attr);
}

void button_hook(ObjcId self, Selector command, ObjcId text, std::int32_t control_state) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return;
    if (!active_state) {
        const auto original = std::bit_cast<ButtonFn>(state->originals[button].wait());
        if (original) original(self, command, text, control_state);
        return;
    }
    const auto call = state->gate->enter();
    if (const auto original = std::bit_cast<ButtonFn>(state->originals[button].wait())) {
        original(self, command, translated(*state, text, call, true, true), control_state);
    }
}

ObjcId tooltip_init_hook(ObjcId self, Selector command, ObjcId text, std::int32_t has_widget) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return nullptr;
    if (!active_state) {
        const auto original = std::bit_cast<TooltipInitFn>(state->originals[tooltip_init].wait());
        return original ? original(self, command, text, has_widget) : nullptr;
    }
    const auto call = state->gate->enter();
    const auto original = std::bit_cast<TooltipInitFn>(state->originals[tooltip_init].wait());
    return original ? original(self, command, translated(*state, text, call), has_widget) : nullptr;
}

template <Target target>
ObjcId attr_init_hook(ObjcId self, Selector command, ObjcId text, ObjcId attributes) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return nullptr;
    if (!active_state) {
        const auto original = std::bit_cast<AttrInitFn>(state->originals[target].wait());
        return original ? original(self, command, text, attributes) : nullptr;
    }
    const auto call = state->gate->enter();
    const auto original = std::bit_cast<AttrInitFn>(state->originals[target].wait());
    return original ? original(self, command, translated(*state, text, call, false, false), attributes)
                    : nullptr;
}

void append_string_hook(ObjcId self, Selector command, ObjcId text) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return;
    if (!active_state) {
        const auto original = std::bit_cast<SetterFn>(state->originals[append_string].wait());
        if (original) original(self, command, text);
        return;
    }
    const auto call = state->gate->enter();
    if (const auto original = std::bit_cast<SetterFn>(state->originals[append_string].wait())) {
        const auto value = ui_append_depth > 0 ? translated(*state, text, call, false, false) : text;
        original(self, command, value);
    }
}

template <Target target>
ObjcId scoped_noarg_hook(ObjcId self, Selector command) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return nullptr;
    if (!active_state) {
        const auto original = std::bit_cast<NoArgFn>(state->originals[target].wait());
        return original ? original(self, command) : nullptr;
    }
    const auto call = state->gate->enter();
    const auto original = std::bit_cast<NoArgFn>(state->originals[target].wait());
    if (!original) return nullptr;
    const UiAppendScope scope(call.extension_enabled());
    return original(self, command);
}

ObjcId scoped_events_hook(ObjcId self, Selector command, ObjcId arg) noexcept {
    const auto active_state = installed.acquire();
    const auto retired = active_state ? nullptr : retired_installed.load(std::memory_order_acquire);
    auto* const state = active_state ? active_state.get() : retired.get();
    if (!state) return nullptr;
    if (!active_state) {
        const auto original = std::bit_cast<ObjArgFn>(state->originals[summary_events].wait());
        return original ? original(self, command, arg) : nullptr;
    }
    const auto call = state->gate->enter();
    const auto original = std::bit_cast<ObjArgFn>(state->originals[summary_events].wait());
    if (!original) return nullptr;
    const UiAppendScope scope(call.extension_enabled());
    return original(self, command, arg);
}

}

std::shared_ptr<const LocalePak> ui_locale_pak(const std::filesystem::path& directory);

UiTextHookState::UiTextHookState(const RuntimeApi& api, const std::filesystem::path& dll_directory,
                                 bool capture, const LocaleState* locale_state) {
    Dictionary exact;
    Dictionary formats;
    const auto pak = ui_locale_pak(dll_directory);
    const auto packed = read_locale_pak_metadata(pak, "ui-strings.tsv");
    std::string loose;
    std::string_view text;
    if (!packed.bytes.empty()) {
        text = {reinterpret_cast<const char*>(packed.bytes.data()), packed.bytes.size()};
    } else if (!pak) {
        std::ifstream input(dll_directory / L"localization/ui-strings.tsv", std::ios::binary | std::ios::ate);
        const auto length = input.tellg();
        if (length > 0 && length <= 16 * 1024 * 1024) {
            loose.resize(static_cast<std::size_t>(length));
            if (input.seekg(0) && input.read(loose.data(), length)) text = loose;
        }
    }
    ReverseMap reverse_exact;
    if (!read_tsv(text, exact, formats, reverse_exact)) {
        reverse_exact.clear();
        exact = {};
        formats = {};
    }
    if (!capture && exact.entries.empty() && formats.entries.empty()) return;
    state_ = std::make_shared<State>(api);
    state_->locale_state = locale_state;
    state_->exact = std::move(exact);
    state_->formats = std::move(formats);
    state_->reverse_exact = std::move(reverse_exact);
    for (const auto* key : {"Roll dice", "Roll dice again", "Call!", "Reveal dice", "Continue"}) {
        const auto entry = state_->exact.entries.find(key);
        if (entry != state_->exact.entries.end()) state_->dice_choices.try_emplace(entry->second.text, key);
    }
    const auto bid = state_->formats.entries.find("Bid %@");
    if (bid != state_->formats.entries.end()) {
        const std::string_view pattern = bid->second.text;
        if (const auto slot = pattern.find("%@"); slot != pattern.npos) {
            state_->bid_prefix = pattern.substr(0, slot);
            state_->bid_suffix = pattern.substr(slot + 2);
        }
    }
    if (capture) {
        state_->capture_path = dll_directory / L"ui-untranslated.txt";
        std::ifstream previous(state_->capture_path);
        std::string line;
        while (state_->capture_count < capture_limit && std::getline(previous, line)) {
            state_->captured.insert(std::move(line));
            ++state_->capture_count;
        }
    }
}

bool UiTextHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    std::lock_guard lock{install_mutex};
    if (!state_ || state_->gate || !state_->api.method_getTypeEncoding) return false;
    const auto find = [&](const char* owner, const char* name, std::string_view encoding) {
        const auto method = bridge.instance_method(owner, bridge.selector(name));
        return method && encoding_equals(state_->api.method_getTypeEncoding(method), encoding)
            ? method : nullptr;
    };
    if (!state_->formats.entries.empty() || !state_->exact.entries.empty()) {
        state_->methods[dice_option] = find("DiceGameViewController", "diceGameViewDidChooseOption:", setter_encoding);
        state_->methods[alert_button_title] = find("AP_AlertView", "buttonTitleAtIndex:", int_arg_encoding);
        state_->methods[dice_dialogue] = find("DiceGame", "processDiceDialogue:creatingDialogue:appending:", dialogue_encoding);
        state_->methods[dice_value] = find("DiceGame", "diceValueString:asPlural:", dice_value_encoding);
        state_->methods[dice_verb] = find("DiceGame", "areOrIs:", int_arg_encoding);
        const auto initializer = bridge.selector("initWithFormat:locale:arguments:");
        auto method = bridge.instance_method("GSPlaceholderString", initializer);
        if (!method) method = bridge.instance_method("NSString", initializer);
        if (method && encoding_equals(state_->api.method_getTypeEncoding(method), format_encoding)) {
            state_->methods[format] = method;
            state_->init_format_sel = initializer;
            state_->ns_string_class = state_->api.objc_getClass ? state_->api.objc_getClass("NSString") : nullptr;
            const auto alloc_method = bridge.class_method("NSString", bridge.selector("alloc"));
            const bool can_alloc = state_->ns_string_class && alloc_method &&
                encoding_equals(state_->api.method_getTypeEncoding(alloc_method), noarg_encoding);
            if (can_alloc) {
                if (find("GSMutableString", "appendString:", setter_encoding)) {
                    state_->append_string_sel = bridge.selector("appendString:");
                    state_->methods[append_format] = find("GSMutableString", "appendFormat:", setter_encoding);
                }
                if (find("NSString", "stringByAppendingString:", obj_arg_encoding)) {
                    state_->append_copy_sel = bridge.selector("stringByAppendingString:");
                    state_->methods[string_by_appending_format] =
                        find("NSString", "stringByAppendingFormat:", obj_arg_encoding);
                }
            }
        }
    }
    if (!state_->exact.entries.empty() || !state_->capture_path.empty()) {
        state_->methods[label] = find("AP_Label", "setText:", setter_encoding);
        state_->methods[attributed_label] = find("AP_Label", "setAttributedText:", setter_encoding);
        state_->methods[button] = find("AP_Button", "setTitle:forState:", button_encoding);
        state_->methods[alert_title] = find("AP_AlertView", "setTitle:", setter_encoding);
        state_->methods[alert_message] = find("AP_AlertView", "setMessage:", setter_encoding);
        state_->methods[tooltip_init] = find("TooltipView", "initWithString:hasDownWidget:", tooltip_encoding);
    }
    if (!state_->exact.entries.empty()) {
        state_->methods[attr_init] = find("GSAttributedString", "initWithString:attributes:", attr_init_encoding);
        const auto mut_attr = find("GSMutableAttributedString", "initWithString:attributes:", attr_init_encoding);
        if (mut_attr != state_->methods[attr_init]) state_->methods[mutable_attr_init] = mut_attr;

        const auto init_summary = find("AdventureSheet", "initialSummaryText", noarg_encoding);
        const auto clues_summary = find("SorceryStoryViewController", "processCluesAndGenerateString", noarg_encoding);
        const auto event_summary = find("CloudSpellEntryViewController", "generateEventSummaryFrom:", obj_arg_encoding);
        if (init_summary || clues_summary || event_summary) {
            if (const auto append_m = find("NSMutableString", "appendString:", setter_encoding)) {
                state_->methods[append_string] = append_m;
                state_->methods[summary_initial] = init_summary;
                state_->methods[summary_clues] = clues_summary;
                state_->methods[summary_events] = event_summary;
            }
        }
    }
    if (std::none_of(state_->methods.begin(), state_->methods.end(),
                     [](ObjcMethod method) { return method != nullptr; })) return false;
    state_->gate = &gate;
    if (!installed.install(state_)) {
        state_->gate = nullptr;
        return false;
    }
    if (state_->api.object_getClass && state_->api.objc_getClass) {
        state_->constant_string_class = state_->api.objc_getClass("NXConstantString");
    }
    return true;
}

bool UiTextHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_ || !state_->gate || state_->stage_started) return false;
    state_->stage_started = true;
    const auto checkpoint = transaction.checkpoint();
    const std::array encodings{
        format_encoding, setter_encoding, obj_arg_encoding,
        setter_encoding, button_encoding, setter_encoding, setter_encoding, setter_encoding,
        tooltip_encoding, attr_init_encoding, attr_init_encoding,
        setter_encoding, noarg_encoding, noarg_encoding, obj_arg_encoding,
        setter_encoding, int_arg_encoding, dialogue_encoding, dice_value_encoding, int_arg_encoding};
    const std::array replacements{
        std::bit_cast<Imp>(&format_hook),
        std::bit_cast<Imp>(&append_format_hook),
        std::bit_cast<Imp>(&string_by_appending_format_hook),
        std::bit_cast<Imp>(&setter_hook<label>),
        std::bit_cast<Imp>(&button_hook),
        std::bit_cast<Imp>(&setter_hook<alert_title>),
        std::bit_cast<Imp>(&setter_hook<alert_message>),
        std::bit_cast<Imp>(&attributed_setter_hook),
        std::bit_cast<Imp>(&tooltip_init_hook),
        std::bit_cast<Imp>(&attr_init_hook<attr_init>),
        std::bit_cast<Imp>(&attr_init_hook<mutable_attr_init>),
        std::bit_cast<Imp>(&append_string_hook),
        std::bit_cast<Imp>(&scoped_noarg_hook<summary_initial>),
        std::bit_cast<Imp>(&scoped_noarg_hook<summary_clues>),
        std::bit_cast<Imp>(&scoped_events_hook),
        std::bit_cast<Imp>(&setter_hook<dice_option>),
        std::bit_cast<Imp>(&indexed_text_hook<alert_button_title>),
        std::bit_cast<Imp>(&dice_dialogue_hook),
        std::bit_cast<Imp>(&indexed_text_hook<dice_value, std::int32_t>),
        std::bit_cast<Imp>(&indexed_text_hook<dice_verb>)};
    for (std::size_t index = 0; index != target_count; ++index) {
        if (state_->methods[index] &&
            !transaction.stage(state_->methods[index], encodings[index], replacements[index],
                               state_->originals[index])) {
            transaction.rollback_to(checkpoint);
            return false;
        }
    }
    state_->active.store(true, std::memory_order_release);
    return true;
}

void UiTextHookState::retire_after_rollback() noexcept {
    std::lock_guard lock{install_mutex};
    if (!state_) return;
    state_->active.store(false, std::memory_order_release);
    if (installed.holds(state_.get())) {
        retired_installed.store(state_, std::memory_order_release);
        installed.clear(state_.get());
        state_->reverse_exact.clear();
        state_->dice_choices.clear();
        state_->bid_prefix = state_->bid_suffix = {};
        for (auto* dictionary : {&state_->exact, &state_->formats}) {
            for (auto& [source, entry] : dictionary->entries) {
                if (const auto retained = entry.retained.exchange(nullptr, std::memory_order_acq_rel))
                    state_->objects.release(retained);
            }
        }
        state_->capture_output.close();
    }
}
}
