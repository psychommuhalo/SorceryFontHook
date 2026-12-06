#include "sfh/ui_text_hook.h"

#include "sfh/locale.h"
#include "sfh/native_json.h"
#include "sfh/objc_objects.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdarg>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <unordered_map>

namespace sfh {
namespace {

constexpr std::string_view format_encoding = "@20@0:4@8@12*16";
constexpr std::string_view setter_encoding = "v12@0:4@8";
constexpr std::string_view button_encoding = "v16@0:4@8i12";
constexpr std::size_t capture_max_length = 240;
constexpr std::size_t capture_limit = 2000;

enum Target : std::size_t { format, label, button, alert_title, alert_message, target_count };

struct TextHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view text) const noexcept {
        return std::hash<std::string_view>{}(text);
    }
};

struct Dictionary {
    std::unordered_map<std::string, std::string, TextHash, std::equal_to<>> entries;
    std::size_t max_length{};

    bool load(const native_json::JsonValue* table) {
        using Kind = native_json::JsonValue::Kind;
        if (!table || table->kind != Kind::object) return false;
        for (const auto& [source, value] : table->object_value) {
            if (source.empty() || source.find('\0') != std::string::npos ||
                value.kind != Kind::string || value.string_value.empty() ||
                value.string_value.find('\0') != std::string::npos) {
                return false;
            }
            entries.emplace(source, value.string_value);
            max_length = (std::max)(max_length, source.size());
        }
        return true;
    }
};

}

struct UiTextHookState::State {
    RuntimeApi api;
    const LocaleState* locale_state{};
    HookGate* gate{};
    Dictionary exact;
    Dictionary formats;
    std::filesystem::path capture_path;
    std::set<std::string, std::less<>> captured;
    std::size_t capture_count{};
    std::mutex capture_mutex;
    std::array<ObjcMethod, target_count> methods{};
    std::array<OriginalImpSlot, target_count> originals;
    bool stage_started{};
    std::atomic<bool> active{};
};

namespace {

std::atomic<std::shared_ptr<UiTextHookState::State>> installed;
// Keep a retired callback state alive so a captured replacement IMP can
// forward to its original implementation after rollback.
std::atomic<std::shared_ptr<UiTextHookState::State>> retired_installed;
thread_local bool translating{};

void capture_miss(UiTextHookState::State& state, std::string_view text) {
    if (text.size() < 2 || text.size() > capture_max_length || text.starts_with("***") ||
        !std::all_of(text.begin(), text.end(), [](char ch) { return ch >= ' ' && ch <= '~'; }) ||
        text.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") ==
            std::string_view::npos) {
        return;
    }
    std::lock_guard lock{state.capture_mutex};
    if (state.capture_count >= capture_limit || state.captured.contains(text)) return;
    std::ofstream output(state.capture_path, std::ios::app);
    if (output << text << '\n' && output.flush()) {
        state.captured.emplace(text);
        ++state.capture_count;
    }
}

ObjcId translated(UiTextHookState::State& state, ObjcId input, bool is_format,
                  const HookGate::CallToken& call) noexcept {
    if (!call.extension_enabled() || !state.active.load(std::memory_order_acquire) ||
        translating || !input || (state.locale_state && state.locale_state->mode() == LocaleMode::en)) {
        return input;
    }
    const auto& dictionary = is_format ? state.formats : state.exact;
    const bool capture = !is_format && !state.capture_path.empty();
    const auto limit = capture ? (std::max)(capture_max_length, dictionary.max_length)
                               : dictionary.max_length;
    if (limit == 0) return input;

    struct TranslationScope {
        TranslationScope() noexcept { translating = true; }
        ~TranslationScope() { translating = false; }
    } scope;
    try {
        const ObjcObjects objects(state.api);
        const auto* chars = objects.utf8_string(input);
        if (!chars || !*chars || static_cast<unsigned char>(*chars) > 0x7f) return input;
        std::size_t length = 1;
        while (length <= limit && chars[length]) ++length;
        if (length > limit) return input;

        const std::string_view text(chars, length);
        if (length <= dictionary.max_length) {
            if (const auto entry = dictionary.entries.find(text); entry != dictionary.entries.end()) {
                const auto replacement = objects.string_with_utf8(entry->second.c_str());
                return replacement ? replacement : input;
            }
        }
        if (capture) capture_miss(state, text);
    } catch (...) {
    }
    return input;
}

using FormatFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId, std::va_list);
using SetterFn = void (*)(ObjcId, Selector, ObjcId);
using ButtonFn = void (*)(ObjcId, Selector, ObjcId, std::int32_t);

ObjcId format_hook(ObjcId self, Selector command, ObjcId text, ObjcId locale,
                   std::va_list arguments) noexcept {
    const auto active_state = installed.load(std::memory_order_acquire);
    const auto state = active_state
        ? active_state : retired_installed.load(std::memory_order_acquire);
    if (!state) return nullptr;
    if (!active_state) {
        const auto original = std::bit_cast<FormatFn>(state->originals[format].wait());
        return original ? original(self, command, text, locale, arguments) : nullptr;
    }
    const auto call = state->gate->enter();
    const auto original = std::bit_cast<FormatFn>(state->originals[format].wait());
    return original ? original(self, command, translated(*state, text, true, call), locale,
                               arguments) : nullptr;
}

template <Target target>
void setter_hook(ObjcId self, Selector command, ObjcId text) noexcept {
    const auto active_state = installed.load(std::memory_order_acquire);
    const auto state = active_state
        ? active_state : retired_installed.load(std::memory_order_acquire);
    if (!state) return;
    if (!active_state) {
        const auto original = std::bit_cast<SetterFn>(state->originals[target].wait());
        if (original) original(self, command, text);
        return;
    }
    const auto call = state->gate->enter();
    if (const auto original = std::bit_cast<SetterFn>(state->originals[target].wait())) {
        original(self, command, translated(*state, text, false, call));
    }
}

void button_hook(ObjcId self, Selector command, ObjcId text, std::int32_t control_state) noexcept {
    const auto active_state = installed.load(std::memory_order_acquire);
    const auto state = active_state
        ? active_state : retired_installed.load(std::memory_order_acquire);
    if (!state) return;
    if (!active_state) {
        const auto original = std::bit_cast<ButtonFn>(state->originals[button].wait());
        if (original) original(self, command, text, control_state);
        return;
    }
    const auto call = state->gate->enter();
    if (const auto original = std::bit_cast<ButtonFn>(state->originals[button].wait())) {
        original(self, command, translated(*state, text, false, call), control_state);
    }
}

}

UiTextHookState::UiTextHookState(const RuntimeApi& api, const std::filesystem::path& dll_directory,
                                 bool capture, const LocaleState* locale_state) {
    Dictionary exact;
    Dictionary formats;
    std::ifstream input(dll_directory / L"localization" / L"ui-strings.json", std::ios::binary);
    if (input) {
        const std::string text{std::istreambuf_iterator<char>{input}, {}};
        std::wstring error;
        const auto json = native_json::parse_json(text, error);
        const auto* schema = json ? json->member("schema") : nullptr;
        if (!schema || schema->kind != native_json::JsonValue::Kind::string ||
            schema->string_value != "sorcery-ui-strings/v1" ||
            !exact.load(json->member("exact")) || !formats.load(json->member("format"))) {
            exact = {};
            formats = {};
        }
    }
    if (!capture && exact.entries.empty() && formats.entries.empty()) return;
    state_ = std::make_shared<State>();
    state_->api = api;
    state_->locale_state = locale_state;
    state_->exact = std::move(exact);
    state_->formats = std::move(formats);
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
    if (!state_ || state_->gate || !state_->api.method_getTypeEncoding) return false;
    const auto find = [&](const char* owner, const char* name, std::string_view encoding) {
        const auto method = bridge.instance_method(owner, bridge.selector(name));
        return method && encoding_equals(state_->api.method_getTypeEncoding(method), encoding)
            ? method : nullptr;
    };
    if (!state_->formats.entries.empty()) {
        const auto initializer = bridge.selector("initWithFormat:locale:arguments:");
        auto method = bridge.instance_method("GSPlaceholderString", initializer);
        if (!method) method = bridge.instance_method("NSString", initializer);
        if (method && encoding_equals(state_->api.method_getTypeEncoding(method), format_encoding)) {
            state_->methods[format] = method;
        }
    }
    if (!state_->exact.entries.empty() || !state_->capture_path.empty()) {
        state_->methods[label] = find("AP_Label", "setText:", setter_encoding);
        state_->methods[button] = find("AP_Button", "setTitle:forState:", button_encoding);
        state_->methods[alert_title] = find("AP_AlertView", "setTitle:", setter_encoding);
        state_->methods[alert_message] = find("AP_AlertView", "setMessage:", setter_encoding);
    }
    if (std::none_of(state_->methods.begin(), state_->methods.end(),
                     [](ObjcMethod method) { return method != nullptr; })) return false;
    state_->gate = &gate;
    std::shared_ptr<State> empty;
    if (!installed.compare_exchange_strong(empty, state_, std::memory_order_acq_rel)) {
        state_->gate = nullptr;
        return false;
    }
    return true;
}

bool UiTextHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_ || !state_->gate || state_->stage_started) return false;
    state_->stage_started = true;
    const auto checkpoint = transaction.checkpoint();
    const std::array encodings{
        format_encoding, setter_encoding, button_encoding, setter_encoding, setter_encoding};
    const std::array replacements{
        std::bit_cast<Imp>(&format_hook), std::bit_cast<Imp>(&setter_hook<label>),
        std::bit_cast<Imp>(&button_hook), std::bit_cast<Imp>(&setter_hook<alert_title>),
        std::bit_cast<Imp>(&setter_hook<alert_message>)};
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
    if (!state_) return;
    state_->active.store(false, std::memory_order_release);
    auto expected = state_;
    if (installed.load(std::memory_order_acquire) == state_) {
        retired_installed.store(state_, std::memory_order_release);
        installed.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    }
}
}
