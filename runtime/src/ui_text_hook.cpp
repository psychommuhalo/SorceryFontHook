#include "sfh/ui_text_hook.h"
#include "dice_hook.h"
#include "pak_route_hook.h"

#include "sfh/hook_slot.h"
#include "sfh/locale.h"
#include "sfh/utf8.h"
#include "sfh/objc_objects.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfh {
namespace {

constexpr std::string_view format_encoding = "@20@0:4@8@12*16";
constexpr std::string_view setter_encoding = "v12@0:4@8";
constexpr std::string_view button_encoding = "v16@0:4@8i12";
constexpr std::string_view tooltip_encoding = "@16@0:4@8i12";
constexpr std::string_view attr_init_encoding = "@16@0:4@8@12";
constexpr std::string_view noarg_encoding = "@8@0:4";
constexpr std::string_view obj_arg_encoding = "@12@0:4@8";
constexpr std::string_view markup_encoding = "@24@0:4@8@12@16I20";
constexpr std::string_view preface_encoding = "@28@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24";
constexpr std::string_view void_encoding = "v8@0:4";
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
    markup,
    alert_show,
    rewind_title,
    inventory_init,
    spellbook,
    preface_init,
    web_resource,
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
                if (pos_index > 16) break;
                ++j;
            }
            if (j < fmt.size() && fmt[j] == '$') {
                if (pos_index > 16) return {};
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
    FormatLayout result;
    const bool padded = text.starts_with(' ');
    while (!text.empty()) {
        if (text.front() == ' ') {
            text.remove_prefix(1);
        } else if (text.starts_with("%@") && result.slots < 16) {
            result.object_mask |= static_cast<std::uint16_t>(1u << result.slots++);
            text.remove_prefix(2);
        } else {
            return {};
        }
    }
    return result.slots >= 2 || padded ? result : FormatLayout{};
}

struct TextHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view text) const noexcept {
        return std::hash<std::string_view>{}(text);
    }
};

struct BilingualPair {
    ObjcId english{};
    ObjcId chinese{};
    ObjcId for_mode(LocaleMode mode) const noexcept { return mode == LocaleMode::en ? english : chinese; }
};

class UiProvenance {
public:
    void remember(std::string_view english, std::string_view chinese) {
        if (english.empty() || chinese.empty() || english == chinese) return;
        std::lock_guard lock{mutex_};
        const auto left = index_[0].find(english);
        const auto right = index_[1].find(chinese);
        if (left != index_[0].end() && right != index_[1].end() && left->second == right->second) return;
        std::array<std::string, 2> text{std::string{english}, std::string{chinese}};
        const auto index = next_++ % slots_.size();
        auto& slot = slots_[index];
        for (std::size_t side = 0; side < index_.size(); ++side) {
            auto& entries = index_[side];
            const auto old = entries.find(slot[side]);
            if (old != entries.end() && old->second == index) entries.erase(old);
        }
        slot = std::move(text);
        for (std::size_t side = 0; side < index_.size(); ++side) {
            auto& entries = index_[side];
            entries.erase(slot[side]);
            entries.emplace(slot[side], index);
        }
    }

    bool counterpart(std::string_view input, std::string& other, bool& input_is_english) {
        std::lock_guard lock{mutex_};
        if (const auto english = index_[0].find(input); english != index_[0].end()) {
            other = slots_[english->second][1];
            input_is_english = true;
        } else if (const auto chinese = index_[1].find(input); chinese != index_[1].end()) {
            other = slots_[chinese->second][0];
            input_is_english = false;
        } else {
            return false;
        }
        return true;
    }

private:
    static constexpr std::size_t capacity = 512;
    std::mutex mutex_;
    std::array<std::array<std::string, 2>, capacity> slots_{};
    std::array<std::unordered_map<std::string_view, std::size_t>, 2> index_{};
    std::size_t next_{};
};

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

    bool add(std::string_view source, std::string_view translation, DiceHookState::Text* dice_text) {
        if (source.empty() || translation.empty() || source.find('\0') != source.npos ||
            translation.find('\0') != translation.npos) return false;
        const auto [entry, inserted] = entries.try_emplace(std::string(source), translation,
                                                          dice_text ? FormatLayout{} : parse_format_layout(source));
        if (!inserted) return false;
        if (dice_text) dice_text->add_exact(entry->first.c_str(), entry->second.text);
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

bool read_tsv(std::string_view text, Dictionary& exact, Dictionary& reverse, Dictionary& formats,
              Dictionary& reverse_formats,
              DiceHookState::Text& dice_text) {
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
        const auto source = unescape_tsv(row.substr(0, value));
        const auto translation = unescape_tsv(row.substr(value + 1));
        if (!table || !table->add(source, translation, is_format ? nullptr : &dice_text)) return false;
        (is_format ? reverse_formats : reverse).add(translation, source, nullptr);
    }
    return true;
}

struct ConstantStringEntry {
    std::atomic<ObjcId> key{};
    ObjcId result{};
    FormatLayout layout{};
};

struct AppendFormatter {
    explicit AppendFormatter(const RuntimeApi& runtime) noexcept : api(runtime) {}
    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    ObjcClass ns_string_class{};
    Selector init_format_sel{};
    Selector append_string_sel{};
    Selector append_copy_sel{};
};

struct LiveText {
    explicit LiveText(const ObjcObjects& runtime) noexcept : objects(runtime) {}
    ~LiveText() {
        objects.release(english);
        objects.release(chinese);
    }

    const ObjcObjects& objects;
    ObjcId english{};
    ObjcId chinese{};
    Selector command{};
    Target target{};
    std::int32_t control_state{};
};

}

struct UiTextHookState::State {
    explicit State(const RuntimeApi& runtime) noexcept : api(runtime) {}
    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    const LocaleState* locale_state{};
    HookGate* gate{};
    Dictionary exact;
    Dictionary reverse;
    Dictionary formats;
    Dictionary reverse_formats;
    UiProvenance provenance;
    std::optional<DiceHookState> dice;
    ObjcClass constant_string_class{};
    std::shared_ptr<AppendFormatter> formatter;
    std::array<ConstantStringEntry, 256> exact_constants{};
    std::array<ConstantStringEntry, 256> format_constants{};
    std::filesystem::path capture_path;
    std::ofstream capture_output;
    std::set<std::string, std::less<>> captured;
    std::size_t capture_count{};
    std::mutex capture_mutex;
    std::array<ObjcMethod, target_count> methods{};
    std::array<OriginalImpSlot, target_count> originals;
    std::mutex live_mutex;
    std::unordered_map<ObjcId, std::vector<std::shared_ptr<LiveText>>> live;
    bool listening{};
    bool track_labels{};
    bool track_buttons{};
    std::array<bool, target_count> track{};
    std::array<ObjcClass, 3> story_parents{};
    ObjcClass dictionary_class{};
    ObjcIvar alert_header{};
    ObjcIvar alert_body{};
    ObjcIvar tooltip_label{};
    ObjcIvar rewind_label{};
    ObjcIvar inventory_content{};
    ObjcIvar inventory_view{};
    ObjcIvar inventory_buttons{};
    ObjcIvar inventory_category_view{};
    ObjcIvar inventory_category_names{};
    ObjcIvar inventory_category_data{};
    ObjcIvar spellbook_contents{};
    ObjcIvar spell_description_view{};
    ObjcIvar spell_description_label{};
    ObjcIvar spell_description_enabled{};
    ObjcIvar preface_body{};
    ObjcIvar preface_label{};
    bool stage_started{};
    std::atomic<bool> active{};
};

namespace {

HookStateSlot<UiTextHookState::State> installed;
std::array<HookSlot, target_count> fallbacks;
LocaleDeallocHook label_cleanup;
LocaleDeallocHook button_cleanup;
LocaleDeallocHook alert_cleanup;
LocaleDeallocHook tooltip_cleanup;
LocaleDeallocHook rewind_cleanup;
LocaleDeallocHook inventory_cleanup;
LocaleDeallocHook spellbook_cleanup;
LocaleDeallocHook preface_cleanup;
LocaleDeallocHook web_cleanup;
// A retired variadic callback still needs the runtime selectors to forward its va_list.
std::atomic<std::shared_ptr<const AppendFormatter>> formatter_fallback;
std::mutex install_mutex;
thread_local bool translating{};
thread_local int ui_append_depth{};
thread_local unsigned markup_depth{};
thread_local ObjcId format_locale{};

struct FormatLocaleScope {
    explicit FormatLocaleScope(ObjcId locale) noexcept : previous(format_locale) { format_locale = locale; }
    ~FormatLocaleScope() { format_locale = previous; }
    ObjcId previous;
};

struct ViewForwardScope {
    explicit ViewForwardScope(ObjcId view) noexcept : view(view), previous(current) { current = this; }
    ~ViewForwardScope() { current = previous; }
    static bool contains(ObjcId view) noexcept {
        for (auto* scope = current; scope; scope = scope->previous) {
            if (scope->view == view) return true;
        }
        return false;
    }
    ObjcId view;
    const ViewForwardScope* previous;
    static thread_local const ViewForwardScope* current;
};
thread_local const ViewForwardScope* ViewForwardScope::current{};

struct UiAppendScope {
    explicit UiAppendScope(bool active) noexcept : enabled(active) {
        if (enabled) ++ui_append_depth;
    }
    ~UiAppendScope() {
        if (enabled) --ui_append_depth;
    }
    bool enabled;
};

bool can_localize(const UiTextHookState::State& state, ObjcId input,
                  const HookGate::CallToken& call) noexcept {
    return input && !translating && call.extension_enabled() && state.active.load(std::memory_order_acquire);
}

LocaleMode current_mode(const UiTextHookState::State& state) noexcept {
    return state.locale_state ? state.locale_state->mode() : LocaleMode::zh;
}

bool can_translate(const UiTextHookState::State& state, ObjcId input,
                   const HookGate::CallToken& call) noexcept {
    return can_localize(state, input, call) && current_mode(state) == LocaleMode::zh;
}

template <Target target, typename Fn>
Fn ui_original(const HookStateSlot<UiTextHookState::State>::Read& state) noexcept {
    return typed_imp<Fn>(state && state->methods[target]
        ? state->originals[target].wait() : fallbacks[target].load());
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
        if (!*chars) {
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
    BilingualPair pair{};
    FormatLayout layout{};
    bool matched{};
};

FormatTranslation translate_format(UiTextHookState::State& state, ObjcId input) noexcept {
    const auto& dictionary = state.formats;
    const auto limit = (std::max)(dictionary.max_length, std::size_t{64});
    const FormatTranslation unchanged{{input, input}, {}, false};

    ConstantStringEntry* cached{};
    if (state.constant_string_class &&
        state.api.object_getClass(input) == state.constant_string_class) {
        const auto index = (reinterpret_cast<std::uintptr_t>(input) >> 2) & 255;
        cached = &state.format_constants[index];
        if (cached->key.load(std::memory_order_acquire) == input) {
            return cached->result
                ? FormatTranslation{{input, cached->result}, cached->layout, true}
                : unchanged;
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
        if (!chars) return unchanged;
        if (!*chars) {
            remember(nullptr, {});
            return unchanged;
        }
        std::size_t length = 1;
        const auto max_length = (std::max)(limit, state.reverse_formats.max_length);
        while (length <= max_length && chars[length]) ++length;
        if (length > max_length) {
            remember(nullptr, {});
            return unchanged;
        }

        const std::string_view text(chars, length);
        if (length <= dictionary.max_length && (dictionary.lengths >> (length % 64) & 1)) {
            if (const auto entry = dictionary.entries.find(text); entry != dictionary.entries.end()) {
                const auto result = lookup_entry_string(objects, entry->second, input);
                const auto layout = entry->second.layout;
                if (result != input && entry->second.retained.load(std::memory_order_acquire) == result)
                    remember(result, layout);
                return {{input, result}, layout, true};
            }
        }
        if (const auto entry = state.reverse_formats.entries.find(text); entry != state.reverse_formats.entries.end()) {
            const auto english = lookup_entry_string(objects, entry->second, input);
            return {{english, input}, entry->second.layout, true};
        }
        if (const auto comp = ui_composition_layout(text); comp.object_mask != 0) {
            remember(input, comp);
            return {{input, input}, comp, true};
        }
        remember(nullptr, {});
    } catch (...) {
    }
    return unchanged;
}

BilingualPair resolve_bilingual_pair(UiTextHookState::State& state, ObjcId input,
                                     bool capture = false, bool trim_spaces = false) noexcept {
    if (!input) return {};
    if (const auto chinese = translate_exact(state, input, false, trim_spaces); chinese != input)
        return {input, chinese};
    try {
        const auto chars = state.objects.utf8_string(input);
        if (!chars) return {input, input};
        const std::string_view text{chars};
        if (const auto entry = state.reverse.entries.find(text); entry != state.reverse.entries.end())
            return {lookup_entry_string(state.objects, entry->second, input), input};
        std::string other;
        bool input_is_english{};
        if (state.provenance.counterpart(text, other, input_is_english)) {
            if (const auto replacement = state.objects.string_with_utf8(other.c_str()))
                return input_is_english ? BilingualPair{input, replacement} : BilingualPair{replacement, input};
        }
        if (trim_spaces) {
            const auto first = text.find_first_not_of(' ');
            if (first != text.npos) {
                const auto end = text.find_last_not_of(' ') + 1;
                if (first || end != text.size()) {
                    const auto entry = state.reverse.entries.find(text.substr(first, end - first));
                    if (entry != state.reverse.entries.end()) {
                        other = std::string(first, ' ') + entry->second.text + std::string(text.size() - end, ' ');
                        if (const auto english = state.objects.string_with_utf8(other.c_str())) return {english, input};
                    }
                }
            }
        }
        if (capture && !state.capture_path.empty()) capture_miss(state, text);
    } catch (...) {
    }
    return {input, input};
}

void remember_objects(UiTextHookState::State& state, ObjcId english, ObjcId chinese) noexcept {
    if (!english || !chinese || english == chinese) return;
    try {
        const auto left = state.objects.utf8_string(english);
        const auto right = state.objects.utf8_string(chinese);
        if (left && right) state.provenance.remember(left, right);
    } catch (...) {
    }
}

void translate_format_arguments(UiTextHookState::State& state, FormatLayout layout,
                                LocaleMode mode, std::va_list arguments,
                                std::array<std::uint32_t, 16>& copy) noexcept {
    if constexpr (sizeof(void*) != 4 || sizeof(ObjcId) != 4) return;
    std::memcpy(copy.data(), arguments, static_cast<std::size_t>(layout.slots) * sizeof(std::uint32_t));
    for (std::uint8_t slot = 0; slot < layout.slots; ++slot) {
        if (((layout.object_mask >> slot) & 1u) == 0) continue;
        const auto raw = reinterpret_cast<ObjcId>(static_cast<std::uintptr_t>(copy[slot]));
        if (!raw) continue;
        const auto replacement = resolve_bilingual_pair(state, raw).for_mode(mode);
        if (replacement && replacement != raw) {
            copy[slot] = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(replacement));
        }
    }
}

Imp lookup_validated_imp(const RuntimeApi& api, ObjcId receiver, Selector selector,
                         std::string_view encoding) noexcept {
    if (!receiver || !selector || !api.object_getClass || !api.class_getInstanceMethod ||
        !api.method_getTypeEncoding || !api.objc_msg_lookup) {
        return nullptr;
    }
    const auto cls = api.object_getClass(receiver);
    const auto method = cls ? api.class_getInstanceMethod(cls, selector) : nullptr;
    return method && encoding_equals(api.method_getTypeEncoding(method), encoding)
        ? api.objc_msg_lookup(receiver, selector) : nullptr;
}

ObjcId translated(UiTextHookState::State& state, ObjcId input, const HookGate::CallToken& call,
                  bool allow_capture = true, bool trim_spaces = false) noexcept {
    if (!can_localize(state, input, call)) return input;
    const ReentrancyGuard scope{translating};
    const auto mode = current_mode(state);
    return resolve_bilingual_pair(state, input, allow_capture && mode == LocaleMode::zh, trim_spaces).for_mode(mode);
}

using FormatFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId, std::va_list);
using SetterFn = void (*)(ObjcId, Selector, ObjcId);
using ButtonFn = void (*)(ObjcId, Selector, ObjcId, std::int32_t);
using TooltipInitFn = ObjcId (*)(ObjcId, Selector, ObjcId, std::int32_t);
using AttrInitFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
using NoArgFn = ObjcId (*)(ObjcId, Selector);
using ObjArgFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using ViewFn = void (*)(ObjcId, Selector);
struct ViewFrame { float x, y, width, height; };
using PrefaceFn = ObjcId (*)(ObjcId, Selector, ViewFrame, ObjcId);

template <typename Result = void, typename... Args>
Result send(const RuntimeApi& api, ObjcId receiver, const char* name, std::string_view abi,
            Args... args) noexcept {
    const auto command = receiver && api.sel_registerName ? api.sel_registerName(name) : nullptr;
    const auto imp = lookup_validated_imp(api, receiver, command, abi);
    if (imp) return typed_imp<Result (*)(ObjcId, Selector, Args...)>(imp)(receiver, command, args...);
    if constexpr (!std::is_void_v<Result>) return {};
}

ObjcId ivar_value(const UiTextHookState::State& state, ObjcId view, ObjcIvar ivar) noexcept {
    return view && ivar ? state.api.object_getIvar(view, ivar) : nullptr;
}

bool replace_ivar(UiTextHookState::State& state, ObjcId owner, ObjcIvar ivar, ObjcId value) noexcept {
    if (!owner || !ivar) return false;
    const auto old = ivar_value(state, owner, ivar);
    if (old == value) return true;
    const auto owned = state.objects.retain(value);
    if (value && !owned) return false;
    auto* storage = reinterpret_cast<std::byte*>(owner) + state.api.ivar_getOffset(ivar);
    std::memcpy(storage, &owned, sizeof(owned));
    state.objects.release(old);
    return true;
}

bool has_class(const UiTextHookState::State& state, ObjcId view, ObjcClass owner) noexcept {
    if (!view || !owner || !state.api.object_getClass) return false;
    for (auto cls = state.api.object_getClass(view); cls;
         cls = state.api.class_getSuperclass ? state.api.class_getSuperclass(cls) : nullptr)
        if (cls == owner) return true;
    return false;
}

bool story_label(const UiTextHookState::State& state, ObjcId view) noexcept {
    if (std::ranges::none_of(state.story_parents, [](ObjcClass cls) { return cls != nullptr; })) return false;
    const auto parent = send<ObjcId>(state.api, view, "superview", noarg_encoding);
    return parent && std::ranges::any_of(state.story_parents, [&](ObjcClass cls) { return has_class(state, parent, cls); });
}

// A label has one text source. A button has a separate title for each control state.
void remember_text(UiTextHookState::State& state, ObjcId view, Target target, Selector command,
                   ObjcId english, ObjcId chinese, std::int32_t control_state = 0) noexcept {
    std::shared_ptr<LiveText> previous;
    try {
        std::shared_ptr<LiveText> next;
        if ((english && chinese && (english != chinese || target == inventory_init || target == preface_init ||
                                    target == web_resource)) ||
            target == spellbook) {
            next = std::make_shared<LiveText>(state.objects);
            next->english = state.objects.retain(english);
            next->chinese = state.objects.retain(chinese);
            next->target = target;
            next->command = command;
            next->control_state = control_state;
            if (target != spellbook && (!next->english || !next->chinese)) next.reset();
        }
        std::lock_guard lock{state.live_mutex};
        if (const auto found = state.live.find(view); found != state.live.end()) {
            auto& entries = found->second;
            const auto entry = std::ranges::find_if(entries, [&](const auto& item) {
                const bool is_label = target == label || target == attributed_label;
                return item->control_state == control_state &&
                    (item->target == target || (is_label && (item->target == label || item->target == attributed_label)));
            });
            if (entry != entries.end()) {
                previous = std::exchange(*entry, std::move(next));
                if (!*entry) entries.erase(entry);
                if (entries.empty()) state.live.erase(found);
                return;
            }
        }
        if (next) state.live[view].push_back(std::move(next));
    } catch (...) {
    }
}

void forget_view(UiTextHookState::State& state, ObjcId view) noexcept {
    std::vector<std::shared_ptr<LiveText>> removed;
    {
        std::lock_guard lock{state.live_mutex};
        if (const auto entry = state.live.find(view); entry != state.live.end()) {
            removed = std::move(entry->second);
            state.live.erase(entry);
        }
    }
}

template <LocaleDeallocHook& cleanup>
void view_dealloc(ObjcId self, Selector command) noexcept {
    {
        const auto state = installed.acquire();
        if (state) forget_view(*state, self);
    }
    cleanup.forward(self, command);
}

void apply_label(UiTextHookState::State& state, ObjcId label_view, ObjcId value) noexcept {
    const ViewForwardScope forward{label_view};
    send(state.api, label_view, "setText:", setter_encoding, value);
    relayout_localized_view(state.api, label_view);
}

ViewFrame view_frame(const RuntimeApi& api, ObjcId view) noexcept {
    ViewFrame result{};
    const auto command = view && api.sel_registerName ? api.sel_registerName("frame") : nullptr;
    const auto imp = lookup_validated_imp(api, view, command, "{CGRect={CGPoint=ff}{CGSize=ff}}8@0:4");
    // The game's x86 CGRect getters take a hidden result pointer before self.
    if (imp) typed_imp<void (*)(ViewFrame*, ObjcId, Selector)>(imp)(&result, view, command);
    return result;
}

void refresh_tooltip(UiTextHookState::State& state, ObjcId view, ObjcId value) noexcept {
    const auto label_view = ivar_value(state, view, state.tooltip_label);
    if (!label_view) return;
    const auto previous = view_frame(state.api, label_view);
    apply_label(state, label_view, value);
    send(state.api, label_view, "sizeToFit", void_encoding);
    const auto next = view_frame(state.api, label_view);
    auto frame = view_frame(state.api, view);
    if (previous.width > 0 && previous.height > 0 && next.width > 0 && next.height > 0 &&
        frame.width > 0 && frame.height > 0) {
        const auto width = next.width - previous.width;
        const auto height = next.height - previous.height;
        frame.x -= width * 0.5f;
        frame.y -= height * 0.5f;
        frame.width += width;
        frame.height += height;
        send(state.api, view, "setFrame:", "v24@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8", frame);
        send(state.api, label_view, "setFrame:", "v24@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8", next);
    }
}

ObjcId dictionary_value(const UiTextHookState::State& state, ObjcId dictionary, ObjcId key) noexcept {
    return key ? send<ObjcId>(state.api, dictionary, "objectForKeyedSubscript:", obj_arg_encoding, key) : nullptr;
}

ObjcId resource_dictionary(const UiTextHookState::State& state, ObjcId filename, ObjcId type = nullptr) noexcept {
    return filename ? send<ObjcId>(state.api, reinterpret_cast<ObjcId>(state.dictionary_class),
                                  "dictionaryWithResource:ofType:", attr_init_encoding, filename, type) : nullptr;
}

void refresh_inventory(UiTextHookState::State& state, ObjcId view, ObjcId resource) noexcept {
    const auto content = resource_dictionary(state, resource);
    const auto categories = dictionary_value(state, content, state.objects.string_with_utf8("categories"));
    if (!categories) return;
    const auto previous_categories = ivar_value(state, view, state.inventory_content);
    const auto previous_category = ivar_value(state, view, state.inventory_category_data);
    const auto keys = previous_category ? send<ObjcId>(state.api, previous_categories, "allKeysForObject:",
                                                     obj_arg_encoding, previous_category) : nullptr;
    const auto category_name = send<ObjcId>(state.api, keys, "firstObject", noarg_encoding);
    const auto category = dictionary_value(state, categories, category_name);
    if (!replace_ivar(state, view, state.inventory_content, categories)) return;
    if (category) replace_ivar(state, view, state.inventory_category_data, category);

    const auto inventory = ivar_value(state, view, state.inventory_view);
    const auto buttons = ivar_value(state, inventory, state.inventory_buttons);
    const auto names = ivar_value(state, view, state.inventory_category_names);
    if (buttons && names) {
        for (auto count = send<std::uint32_t>(state.api, buttons, "count", "I8@0:4"); count; --count) {
            const auto item = send<ObjcId>(state.api, buttons, "objectAtIndex:", "@12@0:4I8", count - 1);
            send(state.api, item, "removeFromSuperview", void_encoding);
        }
        send(state.api, buttons, "removeAllObjects", void_encoding);
        send(state.api, names, "removeAllObjects", void_encoding);
        send(state.api, view, "addInventoryCategoryButtons", void_encoding);
    }
    if (category && ivar_value(state, view, state.inventory_category_view))
        send(state.api, view, "createOrRefreshCategoryView", void_encoding);
}

void refresh_spellbook(UiTextHookState::State& state, ObjcId view, Selector command) noexcept {
    if (!replace_ivar(state, view, state.spellbook_contents, nullptr)) return;
    const auto panel = ivar_value(state, view, state.spell_description_view);
    const auto description_label = ivar_value(state, panel, state.spell_description_label);
    if (!description_label || !send<std::int32_t>(state.api, view, "spellComplete", "i8@0:4")) return;
    if (state.spell_description_enabled) {
        std::int32_t enabled{};
        std::memcpy(&enabled, reinterpret_cast<const std::byte*>(view) +
                    state.api.ivar_getOffset(state.spell_description_enabled), sizeof(enabled));
        if (!enabled) return;
    }
    const auto contents = typed_imp<NoArgFn>(state.originals[spellbook].wait())(view, command);
    const auto spell = send<ObjcId>(state.api, view, "currentSpellName", noarg_encoding);
    const auto row = dictionary_value(state, contents, spell);
    const auto description = dictionary_value(state, row, state.objects.string_with_utf8("summary"));
    if (description) {
        forget_view(state, description_label);
        apply_label(state, description_label, description);
        send(state.api, view, "layoutDescriptionLabel", void_encoding);
    }
}

void refresh_preface(UiTextHookState::State& state, ObjcId view, const LiveText& entry, LocaleMode mode) noexcept {
    ObjcId value = mode == LocaleMode::zh ? entry.chinese : entry.english;
    if (entry.english == entry.chinese && state.dictionary_class) {
        const auto book = resource_dictionary(state, state.objects.string_with_utf8("spellBook.json"));
        const auto pages = dictionary_value(state, book, state.objects.string_with_utf8("pages"));
        const auto name = state.objects.string_with_utf8("name");
        const auto count = send<std::uint32_t>(state.api, pages, "count", "I8@0:4");
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto page = send<ObjcId>(state.api, pages, "objectAtIndex:", "@12@0:4I8", i);
            const auto page_name = state.objects.utf8_string(dictionary_value(state, page, name));
            if (!page_name || std::string_view{page_name} != "preface") continue;
            if (const auto body = dictionary_value(state, page, state.objects.string_with_utf8("bodyText"))) {
                const auto old = state.objects.utf8_string(value);
                const auto next = state.objects.utf8_string(body);
                if (old && next && std::string_view{old} != next) {
                    const auto english = mode == LocaleMode::en ? body : value;
                    const auto chinese = mode == LocaleMode::zh ? body : value;
                    remember_text(state, view, preface_init, entry.command, english, chinese);
                    remember_objects(state, english, chinese);
                }
                value = body;
            }
            break;
        }
    }
    if (!replace_ivar(state, view, state.preface_body, value)) return;
    const auto body = ivar_value(state, view, state.preface_label);
    const ViewForwardScope forward{body};
    const ReentrancyGuard scope{translating};
    send(state.api, view, "refreshText", void_encoding);
    relayout_localized_view(state.api, body);
}

void refresh_live_text(UiTextHookState::State& state, ObjcId view, const LiveText& entry, LocaleMode mode) noexcept {
    const auto value = mode == LocaleMode::zh ? entry.chinese : entry.english;
    switch (entry.target) {
    case inventory_init:
        return refresh_inventory(state, view, value);
    case spellbook:
        return refresh_spellbook(state, view, entry.command);
    case preface_init:
        refresh_preface(state, view, entry, mode);
        break;
    case tooltip_init:
        refresh_tooltip(state, view, value);
        break;
    case rewind_title: {
        const auto title_label = ivar_value(state, view, state.rewind_label);
        const ViewForwardScope forward{title_label};
        typed_imp<SetterFn>(state.originals[rewind_title].wait())(view, entry.command, value);
        send(state.api, title_label, "sizeToFit", void_encoding);
        send(state.api, view, "layoutTitle", void_encoding);
        break;
    }
    case alert_title:
    case alert_message:
        if (!entry.command) {
            const auto ivar = entry.target == alert_title ? state.alert_header : state.alert_body;
            apply_label(state, ivar_value(state, view, ivar), value);
            break;
        }
        [[fallthrough]];
    default:
        typed_imp<SetterFn>(state.originals[entry.target].wait())(view, entry.command, value);
        break;
    case button:
        typed_imp<ButtonFn>(state.originals[button].wait())(view, entry.command, value, entry.control_state);
        break;
    }
    relayout_localized_view(state.api, view);
}

void refresh_views(void* context, LocaleMode mode) noexcept {
    auto& state = *static_cast<UiTextHookState::State*>(context);
    const auto call = state.gate->enter();
    if (!call.extension_enabled() || !state.active.load(std::memory_order_acquire)) return;

    // Snapshot text ownership only. A previous setter may have destroyed or changed a later view.
    try {
        std::vector<std::pair<ObjcId, std::shared_ptr<LiveText>>> work;
        {
            std::lock_guard lock{state.live_mutex};
            work.reserve(state.live.size());
            for (const auto& [view, entries] : state.live) {
                for (const auto& entry : entries) work.emplace_back(view, entry);
            }
        }
        for (const auto& [view, entry] : work) {
            ObjcId retained_view{};
            {
                std::lock_guard lock{state.live_mutex};
                const auto current = state.live.find(view);
                if (current != state.live.end() && std::ranges::find(current->second, entry) != current->second.end())
                    retained_view = state.objects.retain(view);
            }
            if (!retained_view) continue;
            {
                const ViewForwardScope forward{view};
                if ((entry->target == label || entry->target == attributed_label) && story_label(state, view)) {
                    forget_view(state, view);
                } else {
                    refresh_live_text(state, view, *entry, mode);
                }
            }
            state.objects.release(retained_view);
        }
    } catch (...) {
    }
}

bool can_track(const UiTextHookState::State& state, bool protected_view, ObjcId view,
               const HookGate::CallToken& call) noexcept {
    return view && protected_view && !translating && !ViewForwardScope::contains(view) &&
        call.extension_enabled() && state.active.load(std::memory_order_acquire);
}

ObjcId translated_attributed(UiTextHookState::State& state, ObjcId attr, LocaleMode mode, bool track,
                             bool& input_is_english) noexcept {
    const auto& objects = state.objects;
    const auto plain = objects.attributed_string_text(attr);
    if (!plain) return nullptr;
    const auto pair = resolve_bilingual_pair(state, plain, mode == LocaleMode::zh);
    input_is_english = pair.english == plain;
    const auto replacement = input_is_english ? pair.chinese : pair.english;
    if (replacement == plain || (!track && pair.for_mode(mode) == plain)) return nullptr;
    const auto length = objects.string_length(plain);
    if (!length) return nullptr;
    const auto copy = objects.mutable_copy(attr);
    if (!copy || objects.replace_characters_in_range(copy, 0, length, replacement)) return copy;
    objects.release(copy);
    return nullptr;
}

bool is_zero_stamina_loss_format(const UiTextHookState::State& state, ObjcId english_format,
                                 FormatLayout layout, ObjcId first_arg) noexcept {
    if (layout.slots != 2 || layout.object_mask != 0x3u || !english_format || !first_arg) return false;
    const auto* fmt = state.objects.utf8_string(english_format);
    if (!fmt || std::string_view{fmt} != "<br><i>%@ stamina lost. %@</i>") return false;
    const auto* arg0 = state.objects.utf8_string(first_arg);
    if (!arg0) return false;
    const std::string_view value{arg0};
    return value == "No" || value == "否";
}

ObjcId render_format(FormatFn initializer, ObjcId placeholder, Selector command, ObjcId text, ObjcId locale,
                     std::va_list arguments, UiTextHookState::State* state, FormatLayout layout,
                     LocaleMode mode, ObjcId english_format = nullptr) noexcept {
    std::array<std::uint32_t, 16> arg_copy{};
    if (state && layout.object_mask && arguments) {
        translate_format_arguments(*state, layout, mode, arguments, arg_copy);
        if (mode == LocaleMode::zh &&
            is_zero_stamina_loss_format(*state, english_format, layout,
                                         reinterpret_cast<ObjcId>(static_cast<std::uintptr_t>(arg_copy[0])))) {
            const auto zh_zero = state->objects.string_with_utf8("<br><i>%@未损失体力。%@</i>");
            const auto empty = state->objects.string_with_utf8("");
            if (zh_zero && empty) {
                text = zh_zero;
                arg_copy[0] = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(empty));
            }
        }
        return initializer(placeholder, command, text, locale, reinterpret_cast<std::va_list>(arg_copy.data()));
    }
    std::va_list copy;
    va_copy(copy, arguments);
    const auto result = initializer(placeholder, command, text, locale, copy);
    va_end(copy);
    return result;
}

ObjcId format_new_string(const AppendFormatter& formatter, ObjcId text, std::va_list arguments,
                         UiTextHookState::State* state, FormatLayout layout, LocaleMode mode,
                         ObjcId english_format = nullptr) noexcept {
    if (!text || !formatter.ns_string_class || !formatter.init_format_sel) return nullptr;
    const auto placeholder = formatter.objects.alloc(formatter.ns_string_class);
    if (!placeholder) return nullptr;
    const auto init_imp = lookup_validated_imp(formatter.api, placeholder, formatter.init_format_sel, format_encoding);
    if (!init_imp) {
        formatter.objects.release(placeholder);
        return nullptr;
    }
    return render_format(typed_imp<FormatFn>(init_imp), placeholder, formatter.init_format_sel,
                         text, format_locale, arguments, state, layout, mode, english_format);
}

LocaleMode other_mode(LocaleMode mode) noexcept {
    return mode == LocaleMode::en ? LocaleMode::zh : LocaleMode::en;
}

ObjcId format_hook(ObjcId self, Selector command, ObjcId text, ObjcId locale,
                   std::va_list arguments) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<format, FormatFn>(state);
    if (!original) return nullptr;
    const FormatLocaleScope locale_scope{locale};
    if (!state || !state->methods[format]) return original(self, command, text, locale, arguments);
    const auto call = state->gate->enter();
    if (!can_localize(*state, text, call)) {
        return original(self, command, text, locale, arguments);
    }
    FormatTranslation translation;
    {
        const ReentrancyGuard scope{translating};
        translation = translate_format(*state, text);
    }
    if (!translation.matched) return original(self, command, text, locale, arguments);
    const auto mode = current_mode(*state);
    const auto other = other_mode(mode);
    const ReentrancyGuard scope{translating};
    const auto alternate = format_new_string(*state->formatter, translation.pair.for_mode(other), arguments,
                                             state.get(), translation.layout, other, translation.pair.english);
    const auto result = render_format(original, self, command, translation.pair.for_mode(mode), locale,
                                      arguments, state.get(), translation.layout, mode, translation.pair.english);
    if (mode == LocaleMode::en) remember_objects(*state, result, alternate);
    else remember_objects(*state, alternate, result);
    state->objects.release(alternate);
    return result;
}

struct AppendText {
    BilingualPair prefix{};
    ObjcId selected{};
    ObjcId alternate{};
    LocaleMode mode{LocaleMode::zh};
};

AppendText format_append_text(const AppendFormatter& formatter, UiTextHookState::State* state,
                             ObjcId receiver, ObjcId text, std::va_list arguments) noexcept {
    const ReentrancyGuard scope{translating};
    AppendText result{{receiver, receiver}};
    const auto translation = state ? translate_format(*state, text) : FormatTranslation{{text, text}, {}, false};
    if (state && translation.matched) {
        result.mode = current_mode(*state);
        result.prefix = resolve_bilingual_pair(*state, receiver);
        const auto other = other_mode(result.mode);
        result.alternate = format_new_string(formatter, translation.pair.for_mode(other), arguments,
                                             state, translation.layout, other, translation.pair.english);
    }
    result.selected = format_new_string(formatter, translation.pair.for_mode(result.mode), arguments,
                                         state, translation.layout, result.mode, translation.pair.english);
    return result;
}

std::string concatenate(const ObjcObjects& objects, ObjcId prefix, ObjcId suffix) noexcept {
    try {
        const auto left = objects.utf8_string(prefix);
        const auto right = objects.utf8_string(suffix);
        if (left && right) return std::string(left) + right;
    } catch (...) {
    }
    return {};
}

void remember_append(UiTextHookState::State& state, LocaleMode mode,
                     std::string_view selected, std::string_view alternate) noexcept {
    try {
        if (mode == LocaleMode::en) state.provenance.remember(selected, alternate);
        else state.provenance.remember(alternate, selected);
    } catch (...) {
    }
}

void append_format_hook(ObjcId self, Selector, ObjcId text, ...) noexcept {
    const auto state = installed.acquire();
    const bool active = state && state->methods[append_format];
    const auto formatter = active ? state->formatter : formatter_fallback.load(std::memory_order_acquire);
    if (!formatter || !self || !text) return;
    const auto call = active ? std::optional{state->gate->enter()} : std::nullopt;
    auto* const localizing = call && can_localize(*state, text, *call) ? state.get() : nullptr;
    std::va_list arguments;
    va_start(arguments, text);
    const auto formatted = format_append_text(*formatter, localizing, self, text, arguments);
    va_end(arguments);
    if (formatted.selected) {
        const ReentrancyGuard scope{translating};
        const auto alternate = formatted.alternate
            ? concatenate(formatter->objects, formatted.prefix.for_mode(other_mode(formatted.mode)), formatted.alternate)
            : std::string{};
        if (const auto imp = lookup_validated_imp(formatter->api, self, formatter->append_string_sel, setter_encoding)) {
            const auto prefix = formatted.prefix.for_mode(formatted.mode);
            if (prefix != self) formatter->objects.set_string(self, prefix);
            typed_imp<SetterFn>(imp)(self, formatter->append_string_sel, formatted.selected);
            if (localizing && !alternate.empty()) {
                if (const auto selected = formatter->objects.utf8_string(self))
                    remember_append(*localizing, formatted.mode, selected, alternate);
            }
        }
    }
    formatter->objects.release(formatted.selected);
    formatter->objects.release(formatted.alternate);
}

ObjcId string_by_appending_format_hook(ObjcId self, Selector, ObjcId text, ...) noexcept {
    const auto state = installed.acquire();
    const bool active = state && state->methods[string_by_appending_format];
    const auto formatter = active ? state->formatter : formatter_fallback.load(std::memory_order_acquire);
    if (!formatter || !self || !text) return nullptr;
    const auto call = active ? std::optional{state->gate->enter()} : std::nullopt;
    auto* const localizing = call && can_localize(*state, text, *call) ? state.get() : nullptr;
    std::va_list arguments;
    va_start(arguments, text);
    const auto formatted = format_append_text(*formatter, localizing, self, text, arguments);
    va_end(arguments);
    const ReentrancyGuard scope{translating};
    const auto alternate = formatted.alternate
        ? concatenate(formatter->objects, formatted.prefix.for_mode(other_mode(formatted.mode)), formatted.alternate)
        : std::string{};
    const auto receiver = formatted.prefix.for_mode(formatted.mode);
    const auto imp = lookup_validated_imp(formatter->api, receiver, formatter->append_copy_sel, obj_arg_encoding);
    const auto result = imp && formatted.selected
        ? typed_imp<ObjArgFn>(imp)(receiver, formatter->append_copy_sel, formatted.selected) : nullptr;
    if (localizing && !alternate.empty()) {
        if (const auto selected = formatter->objects.utf8_string(result))
            remember_append(*localizing, formatted.mode, selected, alternate);
    }
    formatter->objects.release(formatted.selected);
    formatter->objects.release(formatted.alternate);
    return result;
}

template <Target target>
void setter_hook(ObjcId self, Selector command, ObjcId text) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<target, SetterFn>(state);
    if (!original) return;
    if (!state || !state->methods[target]) return original(self, command, text);
    const auto call = state->gate->enter();
    if (ViewForwardScope::contains(self)) return original(self, command, text);
    if constexpr (target == label) {
        if (call.extension_enabled() && story_label(*state, self)) {
            forget_view(*state, self);
            const ViewForwardScope forward{self};
            const ReentrancyGuard scope{translating};
            return original(self, command, text);
        }
    }
    const auto track = target == label ? state->track_labels : state->track[target];
    if (can_track(*state, track, self, call)) {
        const ViewForwardScope forward{self};
        const auto mode = current_mode(*state);
        BilingualPair pair;
        {
            const ReentrancyGuard scope{translating};
            pair = resolve_bilingual_pair(*state, text, mode == LocaleMode::zh);
            remember_text(*state, self, target, command, pair.english, pair.chinese);
        }
        original(self, command, pair.for_mode(mode));
        if constexpr (target == rewind_title) forget_view(*state, ivar_value(*state, self, state->rewind_label));
        return;
    }
    original(self, command, translated(*state, text, call));
}

void attributed_setter_hook(ObjcId self, Selector command, ObjcId attr) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<attributed_label, SetterFn>(state);
    if (!original) return;
    if (!state || !state->methods[attributed_label]) return original(self, command, attr);
    const auto call = state->gate->enter();
    if (ViewForwardScope::contains(self)) return original(self, command, attr);
    if (call.extension_enabled() && story_label(*state, self)) {
        forget_view(*state, self);
        const ViewForwardScope forward{self};
        const ReentrancyGuard scope{translating};
        return original(self, command, attr);
    }
    const bool track = can_track(*state, state->track_labels, self, call);
    if (!track && !can_localize(*state, attr, call)) return original(self, command, attr);
    const auto mode = current_mode(*state);
    const ViewForwardScope forward{self};
    const ReentrancyGuard scope{translating};
    bool input_is_english{};
    const auto copy = attr ? translated_attributed(*state, attr, mode, track, input_is_english) : nullptr;
    const auto pair = input_is_english ? BilingualPair{attr, copy} : BilingualPair{copy, attr};
    if (track) remember_text(*state, self, attributed_label, command, pair.english, pair.chinese);
    const auto selected = pair.for_mode(mode);
    original(self, command, selected ? selected : attr);
    state->objects.release(copy);
}

void button_hook(ObjcId self, Selector command, ObjcId text, std::int32_t control_state) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<button, ButtonFn>(state);
    if (!original) return;
    if (!state || !state->methods[button]) return original(self, command, text, control_state);
    const auto call = state->gate->enter();
    if (ViewForwardScope::contains(self)) return original(self, command, text, control_state);
    if (can_track(*state, state->track_buttons, self, call)) {
        const auto mode = current_mode(*state);
        const ViewForwardScope forward{self};
        BilingualPair pair;
        {
            const ReentrancyGuard scope{translating};
            pair = resolve_bilingual_pair(*state, text, mode == LocaleMode::zh, true);
            remember_text(*state, self, button, command, pair.english, pair.chinese, control_state);
        }
        return original(self, command, pair.for_mode(mode), control_state);
    }
    original(self, command, translated(*state, text, call, true, true), control_state);
}

ObjcId tooltip_init_hook(ObjcId self, Selector command, ObjcId text, std::int32_t has_widget) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<tooltip_init, TooltipInitFn>(state);
    if (!original) return nullptr;
    if (!state || !state->methods[tooltip_init]) return original(self, command, text, has_widget);
    const auto call = state->gate->enter();
    if (!can_localize(*state, text, call)) return original(self, command, text, has_widget);
    const auto mode = current_mode(*state);
    const auto pair = resolve_bilingual_pair(*state, text, mode == LocaleMode::zh);
    const auto view = original(self, command, pair.for_mode(mode), has_widget);
    if (view && state->track[tooltip_init]) {
        remember_text(*state, view, tooltip_init, command, pair.english, pair.chinese);
        forget_view(*state, ivar_value(*state, view, state->tooltip_label));
    }
    return view;
}

template <Target target>
ObjcId attr_init_hook(ObjcId self, Selector command, ObjcId text, ObjcId attributes) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<target, AttrInitFn>(state);
    if (!original) return nullptr;
    if (!state || !state->methods[target] || markup_depth) return original(self, command, text, attributes);
    const auto call = state->gate->enter();
    return original(self, command, translated(*state, text, call, false, false), attributes);
}

ObjcId markup_hook(ObjcId self, Selector command, ObjcId text, ObjcId font,
                  ObjcId styles, std::uint32_t options) noexcept {
    using MarkupFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId, ObjcId, std::uint32_t);
    const auto state = installed.acquire();
    const auto original = ui_original<markup, MarkupFn>(state);
    if (!original) return nullptr;
    struct Scope {
        Scope() { ++markup_depth; }
        ~Scope() { --markup_depth; }
    } scope;
    return original(self, command, text, font, styles, options);
}

void alert_show_hook(ObjcId self, Selector command) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<alert_show, ViewFn>(state);
    if (!original) return;
    if (state && state->methods[alert_show]) {
        const auto call = state->gate->enter();
        if (can_track(*state, state->track[alert_show], self, call)) {
            const auto mode = current_mode(*state);
            for (const auto target : {alert_title, alert_message}) {
                if (state->methods[target]) continue;
                const auto ivar = target == alert_title ? state->alert_header : state->alert_body;
                const auto child = ivar_value(*state, self, ivar);
                const auto text = send<ObjcId>(state->api, child, "text", noarg_encoding);
                const auto pair = resolve_bilingual_pair(*state, text);
                remember_text(*state, self, target, nullptr, pair.english, pair.chinese);
                forget_view(*state, child);
                if (pair.for_mode(mode) != text) apply_label(*state, child, pair.for_mode(mode));
            }
            relayout_localized_view(state->api, self);
        }
    }
    original(self, command);
}

ObjcId inventory_init_hook(ObjcId self, Selector command, ObjcId filename) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<inventory_init, ObjArgFn>(state);
    if (!original) return nullptr;
    if (!state || !state->methods[inventory_init]) return original(self, command, filename);
    const auto call = state->gate->enter();
    const auto view = original(self, command, filename);
    if (can_track(*state, state->track[inventory_init], view, call))
        remember_text(*state, view, inventory_init, command, filename, filename);
    return view;
}

ObjcId spellbook_hook(ObjcId self, Selector command) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<spellbook, NoArgFn>(state);
    if (!original) return nullptr;
    if (!state || !state->methods[spellbook]) return original(self, command);
    const auto call = state->gate->enter();
    if (can_track(*state, state->track[spellbook], self, call))
        remember_text(*state, self, spellbook, command, nullptr, nullptr);
    return original(self, command);
}

ObjcId preface_init_hook(ObjcId self, Selector command, ViewFrame frame, ObjcId body) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<preface_init, PrefaceFn>(state);
    if (!original) return nullptr;
    if (!state || !state->methods[preface_init]) return original(self, command, frame, body);
    const auto call = state->gate->enter();
    if (!can_localize(*state, body, call)) return original(self, command, frame, body);
    const auto pair = resolve_bilingual_pair(*state, body);
    const auto view = original(self, command, frame, pair.for_mode(current_mode(*state)));
    if (view && state->track[preface_init]) {
        remember_text(*state, view, preface_init, command, pair.english, pair.chinese);
        forget_view(*state, ivar_value(*state, view, state->preface_label));
    }
    return view;
}

void web_resource_hook(ObjcId self, Selector command, ObjcId resource) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<web_resource, SetterFn>(state);
    if (!original) return;
    if (!state || !state->methods[web_resource]) return original(self, command, resource);
    const auto call = state->gate->enter();
    if (can_track(*state, state->track[web_resource], self, call)) {
        const auto chars = state->objects.utf8_string(resource);
        std::string_view name = chars ? chars : "";
        const auto slash = name.find_last_of("/\\");
        if (slash != name.npos) name.remove_prefix(slash + 1);
        const auto credits = name == "credits" || name == "credits.html" ? resource : nullptr;
        remember_text(*state, self, web_resource, command, credits, credits);
    }
    original(self, command, resource);
}

void append_string_hook(ObjcId self, Selector command, ObjcId text) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<append_string, SetterFn>(state);
    if (!original) return;
    if (!state || !state->methods[append_string] || !ui_append_depth || translating)
        return original(self, command, text);
    const auto call = state->gate->enter();
    original(self, command, self ? translated(*state, text, call, false, false) : text);
}

template <Target target>
ObjcId scoped_noarg_hook(ObjcId self, Selector command) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<target, NoArgFn>(state);
    if (!original) return nullptr;
    if (!state || !state->methods[target]) return original(self, command);
    const auto call = state->gate->enter();
    const UiAppendScope scope{can_translate(*state, self, call)};
    return original(self, command);
}

ObjcId scoped_events_hook(ObjcId self, Selector command, ObjcId arg) noexcept {
    const auto state = installed.acquire();
    const auto original = ui_original<summary_events, ObjArgFn>(state);
    if (!original) return nullptr;
    if (!state || !state->methods[summary_events]) return original(self, command, arg);
    const auto call = state->gate->enter();
    const UiAppendScope scope{can_translate(*state, self, call)};
    return original(self, command, arg);
}

}

ObjcId localized_ui_title(ObjcId title, LocaleMode mode) noexcept {
    if (!title) return title;
    const auto state = installed.acquire();
    if (!state || !state->active.load(std::memory_order_acquire)) return title;
    const auto call = state->gate->enter();
    if (!call.extension_enabled()) return title;
    const ReentrancyGuard scope{translating};
    return resolve_bilingual_pair(*state, title).for_mode(mode);
}

void remember_ui_pair(std::string_view english, std::string_view chinese) noexcept {
    const auto state = installed.acquire();
    if (!state || !state->active.load(std::memory_order_acquire)) return;
    const auto call = state->gate->enter();
    if (!call.extension_enabled()) return;
    try {
        state->provenance.remember(english, chinese);
    } catch (...) {
    }
}

void relayout_localized_view(const RuntimeApi& api, ObjcId view) noexcept {
    if (!api.sel_registerName) return;
    const auto send = [&](const char* name) {
        const auto selector = api.sel_registerName(name);
        const auto imp = lookup_validated_imp(api, view, selector, "v8@0:4");
        if (imp) typed_imp<ViewFn>(imp)(view, selector);
        return imp != nullptr;
    };
    send("setNeedsTextLayout");
    send("setNeedsLayout");
    if (!send("layoutIfNeeded")) send("layoutSubviews");
}

void refresh_spirit_name_label(const RuntimeApi& api, ObjcId view, ObjcId name) noexcept {
    if (!view || !api.sel_registerName) return;
    const ViewForwardScope forward{view};
    const auto command = api.sel_registerName("setText:");
    const auto setter = lookup_validated_imp(api, view, command, setter_encoding);
    if (!setter) return;
    {
        const auto state = installed.acquire();
        if (state) forget_view(*state, view);
    }
    typed_imp<SetterFn>(setter)(view, command, name);
    relayout_localized_view(api, view);
}

UiTextHookState::UiTextHookState(const RuntimeApi& api, const std::filesystem::path& dll_directory,
                                 bool capture, const LocaleState* locale_state) {
    Dictionary exact;
    Dictionary reverse;
    Dictionary formats;
    Dictionary reverse_formats;
    const auto pak = open_locale_pak(dll_directory / L"localization/locale.sfhpak");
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
    DiceHookState::Text dice_text;
    if (!read_tsv(text, exact, reverse, formats, reverse_formats, dice_text)) {
        dice_text = {};
        exact = {};
        reverse = {};
        formats = {};
        reverse_formats = {};
    }
    if (!capture && exact.entries.empty() && formats.entries.empty()) return;
    state_ = std::make_shared<State>(api);
    state_->locale_state = locale_state;
    state_->exact = std::move(exact);
    state_->reverse = std::move(reverse);
    state_->formats = std::move(formats);
    state_->reverse_formats = std::move(reverse_formats);
    if (!state_->exact.entries.empty() || !state_->formats.entries.empty()) {
        const auto bid = state_->formats.entries.find("Bid %@");
        if (bid != state_->formats.entries.end()) dice_text.bid_pattern = bid->second.text;
        state_->dice.emplace(api, locale_state, std::move(dice_text));
        state_->formatter = std::make_shared<AppendFormatter>(api);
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

UiTextHookState::~UiTextHookState() noexcept {
    retire_after_rollback();
}

bool UiTextHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    std::lock_guard lock{install_mutex};
    if (!state_ || state_->gate || !state_->api.method_getTypeEncoding) return false;
    const auto find = [&](const char* owner, const char* name, std::string_view encoding) {
        const auto method = bridge.instance_method(owner, bridge.selector(name));
        return method && encoding_equals(state_->api.method_getTypeEncoding(method), encoding)
            ? method : nullptr;
    };
    const auto find_class = [&](const char* owner, const char* name, std::string_view encoding) {
        const auto method = bridge.class_method(owner, bridge.selector(name));
        return method && encoding_equals(state_->api.method_getTypeEncoding(method), encoding) ? method : nullptr;
    };
    const auto cls = [&](const char* name) { return state_->api.objc_getClass ? state_->api.objc_getClass(name) : nullptr; };
    const auto object_ivar = [&](const char* owner, const char* name) -> ObjcIvar {
        if (!state_->api.object_getIvar || !state_->api.ivar_getTypeEncoding) return nullptr;
        const auto ivar = bridge.validated_ivar(cls(owner), name);
        const auto type = ivar ? state_->api.ivar_getTypeEncoding(ivar) : nullptr;
        return type && *type == '@' ? ivar : nullptr;
    };
    if (!state_->formats.entries.empty() || !state_->exact.entries.empty()) {
        const auto initializer = bridge.selector("initWithFormat:locale:arguments:");
        auto method = bridge.instance_method("GSPlaceholderString", initializer);
        if (!method) method = bridge.instance_method("NSString", initializer);
        if (method && encoding_equals(state_->api.method_getTypeEncoding(method), format_encoding)) {
            auto& formatter = *state_->formatter;
            state_->methods[format] = method;
            formatter.init_format_sel = initializer;
            formatter.ns_string_class = state_->api.objc_getClass ? state_->api.objc_getClass("NSString") : nullptr;
            const auto alloc_method = bridge.class_method("NSString", bridge.selector("alloc"));
            const bool can_alloc = formatter.ns_string_class && alloc_method &&
                encoding_equals(state_->api.method_getTypeEncoding(alloc_method), noarg_encoding);
            if (can_alloc) {
                if (find("GSMutableString", "appendString:", setter_encoding)) {
                    formatter.append_string_sel = bridge.selector("appendString:");
                    state_->methods[append_format] = find("GSMutableString", "appendFormat:", setter_encoding);
                }
                if (find("NSString", "stringByAppendingString:", obj_arg_encoding)) {
                    formatter.append_copy_sel = bridge.selector("stringByAppendingString:");
                    state_->methods[string_by_appending_format] =
                        find("NSString", "stringByAppendingFormat:", obj_arg_encoding);
                }
            }
        }
    }
    if (state_->formatter || !state_->capture_path.empty()) {
        state_->methods[label] = find("AP_Label", "setText:", setter_encoding);
        state_->methods[attributed_label] = find("AP_Label", "setAttributedText:", setter_encoding);
        state_->methods[button] = find("AP_Button", "setTitle:forState:", button_encoding);
        state_->methods[alert_title] = find("AP_AlertView", "setTitle:", setter_encoding);
        state_->methods[alert_message] = find("AP_AlertView", "setMessage:", setter_encoding);
        state_->methods[tooltip_init] = find("TooltipView", "initWithString:hasDownWidget:", tooltip_encoding);
        state_->methods[rewind_title] = find("TimeWidgetRewindButton", "setTitle:", setter_encoding);
    }
    if (!state_->exact.entries.empty()) {
        state_->methods[attr_init] = find("GSAttributedString", "initWithString:attributes:", attr_init_encoding);
        const auto mut_attr = find("GSMutableAttributedString", "initWithString:attributes:", attr_init_encoding);
        if (mut_attr != state_->methods[attr_init]) state_->methods[mutable_attr_init] = mut_attr;
        state_->methods[markup] = find_class("INKMarkupParser", "attributedStringFromMarkedUpString:withFont:customStyles:options:",
                                            markup_encoding);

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
    state_->story_parents = {cls("ChunkView"), cls("SimpleChunkView"), cls("SimpleOptionButton")};
    if (state_->locale_state) {
        state_->alert_header = object_ivar("AP_AlertView", "_header");
        state_->alert_body = object_ivar("AP_AlertView", "_body");
        if (state_->alert_header || state_->alert_body)
            state_->methods[alert_show] = find("AP_AlertView", "show", void_encoding);
        state_->tooltip_label = object_ivar("TooltipView", "_textLabel");
        state_->rewind_label = object_ivar("TimeWidgetRewindButton", "_titleLabel");
        state_->inventory_content = object_ivar("InventoryViewController", "_inventoryContent");
        state_->inventory_view = object_ivar("InventoryViewController", "_inventoryView");
        state_->inventory_buttons = object_ivar("InventoryView", "_inventoryButtons");
        state_->inventory_category_view = object_ivar("InventoryViewController", "_categoryView");
        state_->inventory_category_names = object_ivar("InventoryViewController", "_categoryNames");
        state_->inventory_category_data = object_ivar("InventoryViewController", "_currentCategoryData");
        if (find_class("NSDictionary", "dictionaryWithResource:ofType:", attr_init_encoding))
            state_->dictionary_class = cls("NSDictionary");
        if (state_->inventory_content && state_->dictionary_class) {
            state_->methods[inventory_init] = find("InventoryViewController", "initWithJsonIndexFilename:", obj_arg_encoding);
        }
        state_->spellbook_contents = object_ivar("SpellcastingViewController", "_spellbookContents");
        state_->spell_description_view = object_ivar("SpellcastingViewController", "_spellDescriptionView");
        state_->spell_description_label = object_ivar("SpellDescriptionView", "_descriptionLabel");
        if (state_->api.ivar_getTypeEncoding) {
            const auto flag = bridge.validated_ivar(cls("SpellcastingViewController"), "_provideSpellDescriptions");
            if (flag && encoding_equals(state_->api.ivar_getTypeEncoding(flag), "i")) state_->spell_description_enabled = flag;
        }
        if (state_->spellbook_contents)
            state_->methods[spellbook] = find("SpellcastingViewController", "spellbookContents", noarg_encoding);
        state_->preface_body = object_ivar("SpellBookPrefacePageView", "_bodyText");
        state_->preface_label = object_ivar("SpellBookPrefacePageView", "_bodyTextLabel");
        if (state_->preface_body && state_->preface_label)
            state_->methods[preface_init] = find("SpellBookPrefacePageView", "initWithFrame:bodyText:", preface_encoding);
        state_->methods[web_resource] = find("AP_WebView", "loadHtmlResource:", setter_encoding);
    }
    state_->gate = &gate;
    if (!installed.install(state_)) {
        state_->gate = nullptr;
        return false;
    }
    const bool dice_ready = state_->dice && state_->dice->prepare(bridge, gate);
    if (!dice_ready && std::ranges::none_of(state_->methods, [](ObjcMethod method) { return method != nullptr; })) {
        installed.clear(state_.get());
        state_->gate = nullptr;
        return false;
    }
    if (state_->api.object_getClass && state_->api.objc_getClass) {
        state_->constant_string_class = state_->api.objc_getClass("NXConstantString");
    }
    if (state_->locale_state && (state_->methods[label] || state_->methods[attributed_label] || state_->methods[button] ||
        state_->methods[alert_title] || state_->methods[alert_message] || state_->methods[alert_show] ||
        state_->methods[tooltip_init] || state_->methods[rewind_title] || state_->methods[inventory_init] ||
        state_->methods[spellbook] || state_->methods[preface_init] || state_->methods[web_resource])) {
        state_->listening = state_->locale_state->register_refresh_listener(state_.get(), &refresh_views);
        if (!state_->listening) {
            if (state_->dice) state_->dice->retire_after_rollback();
            installed.clear(state_.get());
            state_->gate = nullptr;
            return false;
        }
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
        markup_encoding, void_encoding, setter_encoding, obj_arg_encoding, noarg_encoding, preface_encoding,
        setter_encoding};
    const std::array replacements{
        callback_imp(&format_hook), callback_imp(&append_format_hook),
        callback_imp(&string_by_appending_format_hook), callback_imp(&setter_hook<label>),
        callback_imp(&button_hook), callback_imp(&setter_hook<alert_title>),
        callback_imp(&setter_hook<alert_message>), callback_imp(&attributed_setter_hook),
        callback_imp(&tooltip_init_hook), callback_imp(&attr_init_hook<attr_init>),
        callback_imp(&attr_init_hook<mutable_attr_init>), callback_imp(&append_string_hook),
        callback_imp(&scoped_noarg_hook<summary_initial>), callback_imp(&scoped_noarg_hook<summary_clues>),
        callback_imp(&scoped_events_hook), callback_imp(&markup_hook), callback_imp(&alert_show_hook),
        callback_imp(&setter_hook<rewind_title>), callback_imp(&inventory_init_hook), callback_imp(&spellbook_hook),
        callback_imp(&preface_init_hook), callback_imp(&web_resource_hook)};
    for (std::size_t index = 0; index != target_count; ++index) {
        if (const auto method = state_->methods[index]) {
            const auto original = transaction.stage(method, encodings[index], replacements[index],
                                                    state_->originals[index]);
            if (!original) {
                transaction.rollback_to(checkpoint);
                return false;
            }
            fallbacks[index].store(original);
            if (index == append_format || index == string_by_appending_format)
                formatter_fallback.store(state_->formatter, std::memory_order_release);
        }
    }
    if (state_->dice && !state_->dice->stage(transaction)) {
        transaction.rollback_to(checkpoint);
        return false;
    }
    const auto& api = state_->api;
    if (state_->listening && api.objc_getClass) {
        bool restored = true;
        const auto protect = [&](const char* name, LocaleDeallocHook& cleanup, Imp callback) {
            const auto before = transaction.checkpoint();
            const bool hooked = cleanup.stage(api, transaction, api.objc_getClass(name), callback);
            if (!hooked && !transaction.rollback_to(before)) restored = false;
            return hooked;
        };
        if (state_->methods[label] || state_->methods[attributed_label]) {
            state_->track_labels = protect("AP_Label", label_cleanup, callback_imp(&view_dealloc<label_cleanup>));
        }
        if (state_->methods[button]) {
            state_->track_buttons = protect("AP_Button", button_cleanup, callback_imp(&view_dealloc<button_cleanup>));
        }
        if (state_->methods[alert_title] || state_->methods[alert_message] || state_->methods[alert_show]) {
            const bool tracked = protect("AP_AlertView", alert_cleanup, callback_imp(&view_dealloc<alert_cleanup>));
            state_->track[alert_show] = state_->track[alert_title] = state_->track[alert_message] = tracked;
        }
        if (state_->methods[tooltip_init] && state_->tooltip_label)
            state_->track[tooltip_init] = protect("TooltipView", tooltip_cleanup, callback_imp(&view_dealloc<tooltip_cleanup>));
        if (state_->methods[rewind_title])
            state_->track[rewind_title] = protect("TimeWidgetRewindButton", rewind_cleanup, callback_imp(&view_dealloc<rewind_cleanup>));
        if (state_->methods[inventory_init])
            state_->track[inventory_init] = protect("InventoryViewController", inventory_cleanup, callback_imp(&view_dealloc<inventory_cleanup>));
        if (state_->methods[spellbook])
            state_->track[spellbook] = protect("SpellcastingViewController", spellbook_cleanup, callback_imp(&view_dealloc<spellbook_cleanup>));
        if (state_->methods[preface_init])
            state_->track[preface_init] = protect("SpellBookPrefacePageView", preface_cleanup, callback_imp(&view_dealloc<preface_cleanup>));
        if (state_->methods[web_resource])
            state_->track[web_resource] = protect("AP_WebView", web_cleanup, callback_imp(&view_dealloc<web_cleanup>));
        if (!restored) {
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
    if (std::exchange(state_->listening, false))
        state_->locale_state->unregister_refresh_listener(state_.get());
    if (installed.holds(state_.get())) {
        if (state_->dice) state_->dice->retire_after_rollback();
        installed.clear(state_.get());
        state_->live.clear();
        for (auto* dictionary : {&state_->exact, &state_->reverse, &state_->formats, &state_->reverse_formats}) {
            for (auto& [source, entry] : dictionary->entries) {
                if (const auto retained = entry.retained.exchange(nullptr, std::memory_order_acq_rel))
                    state_->objects.release(retained);
            }
        }
        state_->capture_output.close();
    }
}
}
