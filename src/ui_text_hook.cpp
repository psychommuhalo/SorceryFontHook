#include "sfh/ui_text_hook.h"
#include "pak_route_hook.h"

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

enum Target : std::size_t {
    format, label, button, alert_title, alert_message, attributed_label, target_count
};

struct TextHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view text) const noexcept {
        return std::hash<std::string_view>{}(text);
    }
};

struct Dictionary {
    struct Entry {
        explicit Entry(std::string_view translation) : text(translation) {}
        std::string text;
        mutable std::atomic<ObjcId> retained{};
    };
    std::unordered_map<std::string, Entry, TextHash, std::equal_to<>> entries;
    std::size_t max_length{};
    std::uint64_t lengths{};

    bool load(const native_json::JsonValue* table) {
        using Kind = native_json::JsonValue::Kind;
        if (!table || table->kind != Kind::object) return false;
        entries.reserve(table->object_value.size());
        for (const auto& [source, value] : table->object_value) {
            if (source.empty() || source.find('\0') != std::string::npos ||
                value.kind != Kind::string || value.string_value.empty() ||
                value.string_value.find('\0') != std::string::npos) {
                return false;
            }
            entries.try_emplace(source, value.string_value);
            max_length = (std::max)(max_length, source.size());
            lengths |= std::uint64_t{1} << (source.size() % 64);
        }
        return true;
    }
};

struct ConstantStringEntry {
    std::atomic<ObjcId> key{};
    ObjcId result{};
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
    ObjcClass constant_string_class{};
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

struct TranslationScope {
    TranslationScope() noexcept { translating = true; }
    ~TranslationScope() { translating = false; }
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

ObjcId translate_string(UiTextHookState::State& state, ObjcId input, bool is_format) noexcept {
    const auto& dictionary = is_format ? state.formats : state.exact;
    const bool capture = !is_format && !state.capture_path.empty();
    const auto limit = capture ? (std::max)(capture_max_length, dictionary.max_length)
                               : dictionary.max_length;
    if (limit == 0) return input;

    ConstantStringEntry* cached{};
    if (state.constant_string_class &&
        state.api.object_getClass(input) == state.constant_string_class) {
        const auto index = (reinterpret_cast<std::uintptr_t>(input) >> 2) & 255;
        cached = &(is_format ? state.format_constants : state.exact_constants)[index];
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
                auto& cached_value = entry->second.retained;
                if (const auto retained = cached_value.load(std::memory_order_acquire)) {
                    remember(retained);
                    return retained;
                }
                const auto replacement = objects.string_with_utf8(entry->second.text.c_str());
                if (replacement) {
                    if (auto retained = objects.retain(replacement)) {
                        ObjcId existing{};
                        if (!cached_value.compare_exchange_strong(existing, retained,
                                                                   std::memory_order_acq_rel)) {
                            objects.release(retained);
                            retained = existing;
                        }
                        remember(retained);
                        return retained;
                    }
                }
                return replacement ? replacement : input;
            }
        }
        if (capture) capture_miss(state, text);
        else remember(nullptr);
    } catch (...) {
    }
    return input;
}

ObjcId translated(UiTextHookState::State& state, ObjcId input, bool is_format,
                  const HookGate::CallToken& call) noexcept {
    if (!can_translate(state, input, call)) return input;
    const TranslationScope scope;
    return translate_string(state, input, is_format);
}

using FormatFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId, std::va_list);
using SetterFn = void (*)(ObjcId, Selector, ObjcId);
using ButtonFn = void (*)(ObjcId, Selector, ObjcId, std::int32_t);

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
    return original ? original(self, command, translated(*state, text, true, call), locale,
                               arguments) : nullptr;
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
        original(self, command, translated(*state, text, false, call));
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
        const auto replacement = translate_string(*state, plain, false);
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
        original(self, command, translated(*state, text, false, call), control_state);
    }
}

}

UiTextHookState::UiTextHookState(const RuntimeApi& api, const std::filesystem::path& dll_directory,
                                 bool capture, const LocaleState* locale_state) {
    Dictionary exact;
    Dictionary formats;
    const auto localization = dll_directory / L"localization";
    const auto pak = open_locale_pak(localization / L"locale.sfhpak");
    const auto dictionary = read_locale_pak_metadata(pak, "ui-strings.json");
    std::string loose_text;
    std::string_view text;
    if (!dictionary.bytes.empty()) {
        text = {reinterpret_cast<const char*>(dictionary.bytes.data()), dictionary.bytes.size()};
    } else if (!pak) {
        std::ifstream input(localization / L"ui-strings.json", std::ios::binary | std::ios::ate);
        if (const auto length = input.tellg(); length > 0) {
            loose_text.resize(static_cast<std::size_t>(length));
            input.seekg(0);
            if (input.read(loose_text.data(), length)) text = loose_text;
        }
    }
    if (!text.empty()) {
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
    state_ = std::make_shared<State>(api);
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
    std::lock_guard lock{install_mutex};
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
        state_->methods[attributed_label] = find("AP_Label", "setAttributedText:", setter_encoding);
        state_->methods[button] = find("AP_Button", "setTitle:forState:", button_encoding);
        state_->methods[alert_title] = find("AP_AlertView", "setTitle:", setter_encoding);
        state_->methods[alert_message] = find("AP_AlertView", "setMessage:", setter_encoding);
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
        format_encoding, setter_encoding, button_encoding, setter_encoding, setter_encoding,
        setter_encoding};
    const std::array replacements{
        std::bit_cast<Imp>(&format_hook), std::bit_cast<Imp>(&setter_hook<label>),
        std::bit_cast<Imp>(&button_hook), std::bit_cast<Imp>(&setter_hook<alert_title>),
        std::bit_cast<Imp>(&setter_hook<alert_message>), std::bit_cast<Imp>(&attributed_setter_hook)};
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
