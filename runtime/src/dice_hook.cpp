#include "dice_hook.h"

#include "sfh/hook_slot.h"
#include "sfh/locale.h"
#include "sfh/objc_objects.h"
#include "sfh/ui_text_hook.h"
#include "sfh/utf8.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <tuple>
#include <utility>

namespace sfh {
namespace {

enum Target : std::size_t { option, alert_title, dialogue, value, verb, game, info_box, bubble, target_count };

constexpr std::array<std::string_view, target_count> encodings{
    "v12@0:4@8", "@12@0:4i8", "@20@0:4@8i12@16", "@16@0:4i8i12", "@12@0:4i8",
    "@20@0:4@8@12@16", "@12@0:4@8", "@20@0:4@8@12@16"};

constexpr std::array<const char*, target_count> owners{
    "DiceGameViewController", "AP_AlertView", "DiceGame", "DiceGame", "DiceGame",
    "DiceGame", "DiceInfoBox", "DiceDialogueView"};

constexpr std::array<const char*, target_count> selectors{
    "diceGameViewDidChooseOption:", "buttonTitleAtIndex:",
    "processDiceDialogue:creatingDialogue:appending:", "diceValueString:asPlural:", "areOrIs:",
    "initWithState:story:parameters:", "initWithText:", "initWithText:bid:thinkingText:"};

HookStateSlot<DiceHookState::State> installed;
std::array<HookSlot, target_count> fallbacks;
std::array<LocaleDeallocHook, target_count - game> cleanup;

}

struct DiceHookState::State {
    State(const RuntimeApi& runtime, const LocaleState* locale, Text entries)
        : api(runtime), locale_state(locale), text(std::move(entries)) {
        if (const auto slot = text.bid_pattern.find("%@"); slot != text.bid_pattern.npos) {
            bid_prefix = text.bid_pattern.substr(0, slot);
            bid_suffix = text.bid_pattern.substr(slot + 2);
        }
    }

    bool enabled(ObjcId input, const HookGate::CallToken& call) const noexcept {
        return input && call.extension_enabled() && active.load(std::memory_order_acquire);
    }

    bool can_translate(ObjcId receiver, const HookGate::CallToken& call) noexcept {
        if (!enabled(receiver, call)) return false;
        // Until a reload succeeds, use the language of this game's opponent data.
        std::lock_guard lock{live_mutex};
        if (const auto entry = live.find(receiver); entry != live.end())
            return entry->second.language == LocaleMode::zh;
        return !locale_state || locale_state->mode() == LocaleMode::zh;
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    const LocaleState* locale_state;
    const Text text;
    std::string_view bid_prefix, bid_suffix;
    HookGate* gate{};
    std::array<ObjcMethod, target_count> methods{};
    std::array<OriginalImpSlot, target_count> originals;
    std::atomic<bool> active{};
    struct Live {
        Target kind;
        std::string opponent;
        LocaleMode language;
    };
    std::mutex live_mutex;
    std::unordered_map<ObjcId, Live> live;
    bool listening{};
};

namespace {

template <Target target, typename Fn>
Fn original_imp(DiceHookState::State* state) noexcept {
    return typed_imp<Fn>(state && state->methods[target]
        ? state->originals[target].wait() : fallbacks[target].load());
}

template<class Result = ObjcId, class... Args>
Result send(const RuntimeApi& api, ObjcId object, const char* name, Args... args) {
    const auto sel = api.sel_registerName(name);
    const auto cls = object && sel ? api.object_getClass(object) : nullptr;
    const auto method = cls ? api.class_getInstanceMethod(cls, sel) : nullptr;
    const auto imp = method ? api.method_getImplementation(method) : nullptr;
    if (!imp) return Result();
    return typed_imp<Result (*)(ObjcId, Selector, Args...)>(imp)(object, sel, args...);
}

template<Target kind, class... Args>
ObjcId dice_init(ObjcId self, Selector command, ObjcId input, Args... args) noexcept {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, Args...);
    const auto state = installed.acquire();
    const auto original = original_imp<kind, Fn>(state.get());
    if (!original) return nullptr;
    if (!state || !state->methods[kind]) return original(self, command, input, args...);
    const auto call = state->gate->enter();
    const auto result = original(self, command, input, args...);
    if (!state->enabled(result, call)) return result;
    try {
        DiceHookState::State::Live entry{kind, {}, state->locale_state->mode()};
        if constexpr (kind == game) {
            const auto parameters = std::get<1>(std::tie(args...));
            const auto key = state->objects.string_with_utf8("opponent");
            const auto name = key ? send(state->api, parameters, "objectForKeyedSubscript:", key) : nullptr;
            const auto chars = state->objects.utf8_string(name);
            if (!chars || !*chars) return result;
            entry.opponent = chars;
        }
        std::lock_guard lock{state->live_mutex};
        state->live.insert_or_assign(result, std::move(entry));
    } catch (...) {}
    return result;
}

template<Target kind>
void dice_dealloc(ObjcId self, Selector command) noexcept {
    if (const auto state = installed.acquire()) {
        std::lock_guard lock{state->live_mutex};
        state->live.erase(self);
    }
    cleanup[kind - game].forward(self, command);
}

void reload_opponent(DiceHookState::State& state, ObjcId game_object,
                     const DiceHookState::State::Live& entry, LocaleMode mode) {
    if (entry.language == mode || state.locale_state->mode() != mode) return;
    const auto generation = state.locale_state->generation();
    const auto& api = state.api;
    const auto& objects = state.objects;
    const auto dictionary = reinterpret_cast<ObjcId>(api.objc_getClass("NSDictionary"));
    const auto name = objects.string_with_utf8(entry.opponent.c_str());
    const auto type = objects.string_with_utf8("minjson");
    if (!name || !type) return;
    const auto next = send(api, dictionary, "dictionaryWithResource:ofType:", name, type);
    const auto old = send(api, game_object, "opponentData");
    if (!next || generation != state.locale_state->generation() || state.locale_state->mode() != mode) return;
    const auto remember = [&](ObjcId before, ObjcId after) {
        const auto left = objects.utf8_string(before);
        const auto right = objects.utf8_string(after);
        if (!left || !right) return;
        if (mode == LocaleMode::zh) remember_ui_pair(left, right);
        else remember_ui_pair(right, left);
    };
    const auto name_key = objects.string_with_utf8("name");
    const auto words_key = objects.string_with_utf8("thinkingWords");
    if (old && name_key && words_key) {
        remember(send(api, old, "objectForKey:", name_key), send(api, next, "objectForKey:", name_key));
        const auto before = send(api, old, "objectForKey:", words_key);
        const auto after = send(api, next, "objectForKey:", words_key);
        const auto count = (std::min)(send<unsigned>(api, before, "count"), send<unsigned>(api, after, "count"));
        for (unsigned i = 0; i < count; ++i)
            remember(send(api, before, "objectAtIndex:", i), send(api, after, "objectAtIndex:", i));
    }
    send<void>(api, game_object, "setOpponentData:", next);
    std::lock_guard lock{state.live_mutex};
    if (const auto found = state.live.find(game_object); found != state.live.end()) found->second.language = mode;
}

void refresh_dice(void* context, LocaleMode mode) noexcept {
    auto& state = *static_cast<DiceHookState::State*>(context);
    const auto call = state.gate->enter();
    if (!call.extension_enabled() || !state.active.load(std::memory_order_acquire)) return;
    try {
        decltype(state.live) live;
        {
            std::lock_guard lock{state.live_mutex};
            live = state.live;
        }
        // Register the new opponent words before refreshing any visible dice labels.
        for (const auto kind : {game, info_box, bubble}) {
            for (const auto& [view, entry] : live) {
                if (entry.kind != kind) continue;
                {
                    std::lock_guard lock{state.live_mutex};
                    if (!state.live.contains(view) || !state.objects.retain(view)) continue;
                }
                try {
                    if (kind == game) {
                        reload_opponent(state, view, entry, mode);
                    } else {
                        const auto current = send(state.api, view, "text");
                        const auto next = localized_ui_title(current, mode);
                        if (next && current != next) send<void>(state.api, view, "setText:", next);
                        send<void>(state.api, view, "sizeToFit");
                        relayout_localized_view(state.api, view);
                    }
                } catch (...) {}
                state.objects.release(view);
            }
        }
    } catch (...) {}
}

ObjcId option_key(const DiceHookState::State& state, ObjcId input) noexcept {
    const auto* chars = state.objects.utf8_string(input);
    if (!chars) return input;
    const std::string_view text = chars;
    for (const auto* word : {"Bid", "Call", "Reveal", "Roll", "Continue"}) {
        if (text.find(word) != text.npos) return input;
    }
    const char* key{};
    if (const auto found = state.text.choices.find(text); found != state.text.choices.end()) {
        key = found->second;
    } else if ((!state.bid_prefix.empty() || !state.bid_suffix.empty()) &&
               text.size() >= state.bid_prefix.size() + state.bid_suffix.size() &&
               text.starts_with(state.bid_prefix) && text.ends_with(state.bid_suffix)) {
        key = "Bid";
    }
    if (key) {
        if (const auto result = state.objects.string_with_utf8(key)) return result;
    }
    return input;
}

void option_hook(ObjcId self, Selector command, ObjcId input) noexcept {
    using Fn = void (*)(ObjcId, Selector, ObjcId);
    const auto state = installed.acquire();
    const auto original = original_imp<option, Fn>(state.get());
    if (!original) return;
    if (!state || !state->methods[option]) return original(self, command, input);
    const auto call = state->gate->enter();
    original(self, command, state->enabled(input, call) ? option_key(*state, input) : input);
}

template <Target target, typename... Extra>
ObjcId indexed_text_hook(ObjcId self, Selector command, std::int32_t number, Extra... extra) noexcept {
    using Fn = ObjcId (*)(ObjcId, Selector, std::int32_t, Extra...);
    const auto state = installed.acquire();
    const auto original = original_imp<target, Fn>(state.get());
    if (!original) return nullptr;
    if (!state || !state->methods[target]) return original(self, command, number, extra...);
    const auto call = state->gate->enter();
    const auto& objects = state->objects;
    if constexpr (target == alert_title) {
        const auto title = original(self, command, number);
        if (!state->enabled(title, call)) return title;
        if (const auto* chars = objects.utf8_string(title)) {
            const auto found = state->text.alert_titles.find(chars);
            if (found != state->text.alert_titles.end()) {
                if (const auto key = objects.string_with_utf8(found->second)) return key;
            }
        }
        return title;
    } else {
        if constexpr (target == verb) {
            if (state->can_translate(self, call)) {
                if (const auto text = objects.string_with_utf8("")) return text;
            }
        } else if (state->enabled(self, call) && number >= 1 && number <= 4) {
            constexpr const char* faces[]{"一点", "二点", "三点", "四点"};
            const auto english = original(self, command, number, extra...);
            const auto face = faces[number - 1];
            if (const auto chars = objects.utf8_string(english)) remember_ui_pair(chars, face);
            if (state->can_translate(self, call)) {
                if (const auto text = objects.string_with_utf8(face)) return text;
            }
            return english;
        }
        return original(self, command, number, extra...);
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

std::string compose_dice_text(std::u32string_view text, bool as_dialogue, std::u32string_view bid) {
    const auto close = as_dialogue ? text.npos : text.find_last_of(U"”’'");
    std::u32string out = as_dialogue ? dice_lines(text) : std::u32string(text.substr(0, close));
    if (!as_dialogue && close == text.npos) {
        out += U'“';
    } else if (!out.empty()) {
        if (out.back() == U'，' || out.back() == U',') out.back() = U'。';
        else if (!bid.empty() && sentence_marks.find(out.back()) == text.npos) out += U'。';
    }
    if (!bid.empty()) {
        out += bid;
        if (sentence_marks.find(bid.back()) == text.npos) out += U'。';
    }
    if (!as_dialogue) {
        if (close == text.npos) out += U'”';
        else out += text.substr(close);
    }
    std::string result;
    for (const auto point : out) append_utf8(point, result);
    return result;
}

ObjcId dialogue_hook(ObjcId self, Selector command, ObjcId text,
                    std::int32_t as_dialogue, ObjcId appending) noexcept {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, std::int32_t, ObjcId);
    const auto state = installed.acquire();
    const auto original = original_imp<dialogue, Fn>(state.get());
    if (!original) return nullptr;
    const auto forward = [&] { return original(self, command, text, as_dialogue, appending); };
    if (!state || !state->methods[dialogue]) return forward();
    const auto call = state->gate->enter();
    if (!text || !state->can_translate(self, call)) return forward();
    const auto& objects = state->objects;
    const auto* chars = objects.utf8_string(text);
    if (!chars) return forward();
    const std::string_view input = chars;
    if (std::ranges::all_of(input, [](unsigned char ch) { return ch < 0x80; })) return forward();
    const auto* extra = appending ? objects.utf8_string(appending) : nullptr;
    if (!as_dialogue && (!extra || !*extra)) return text;
    try {
        std::vector<std::uint32_t> points;
        std::wstring error;
        if (!decode_utf8(input, points, false, error)) return text;
        const std::u32string source(points.begin(), points.end());
        if (!decode_utf8(extra ? extra : "", points, false, error)) return text;
        const std::u32string bid(points.begin(), points.end());
        const auto result = compose_dice_text(source, as_dialogue != 0, bid);
        if (const auto replacement = objects.string_with_utf8(result.c_str())) return replacement;
    } catch (...) {
    }
    return text;
}

}

void DiceHookState::Text::add_exact(const char* source, std::string_view translation) {
    alert_titles.try_emplace(translation, source);
    constexpr std::array<std::string_view, 5> labels{
        "Roll dice", "Roll dice again", "Call!", "Reveal dice", "Continue"};
    if (std::ranges::find(labels, source) != labels.end()) choices.try_emplace(translation, source);
}

DiceHookState::DiceHookState(const RuntimeApi& api, const LocaleState* locale_state, Text text)
    : state_(std::make_shared<State>(api, locale_state, std::move(text))) {}

bool DiceHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (state_->gate || !state_->api.method_getTypeEncoding) return false;
    for (std::size_t index = 0; index < target_count; ++index) {
        const auto method = bridge.instance_method(owners[index], bridge.selector(selectors[index]));
        if (method && encoding_equals(state_->api.method_getTypeEncoding(method), encodings[index]))
            state_->methods[index] = method;
    }
    if (std::ranges::none_of(state_->methods, [](ObjcMethod method) { return method != nullptr; })) return false;
    state_->gate = &gate;
    if (installed.install(state_)) {
        const auto& api = state_->api;
        if (state_->locale_state && api.object_getClass && api.method_getImplementation &&
            std::any_of(state_->methods.begin() + game, state_->methods.end(), [](auto method) { return method; })) {
            state_->listening = state_->locale_state->register_refresh_listener(state_.get(), &refresh_dice);
        }
        return true;
    }
    state_->gate = nullptr;
    return false;
}

bool DiceHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_->gate) return true;
    const std::array replacements{callback_imp(&option_hook), callback_imp(&indexed_text_hook<alert_title>),
        callback_imp(&dialogue_hook), callback_imp(&indexed_text_hook<value, std::int32_t>),
        callback_imp(&indexed_text_hook<verb>), callback_imp(&dice_init<game, ObjcId, ObjcId>),
        callback_imp(&dice_init<info_box>), callback_imp(&dice_init<bubble, ObjcId, ObjcId>)};
    const std::array deallocs{callback_imp(&dice_dealloc<game>), callback_imp(&dice_dealloc<info_box>),
                              callback_imp(&dice_dealloc<bubble>)};
    for (std::size_t index = 0; index < target_count; ++index) {
        if (const auto method = state_->methods[index]) {
            if (index >= game) {
                if (!state_->listening) continue;
                const auto cls = state_->api.objc_getClass(owners[index]);
                if (!cleanup[index - game].stage(state_->api, transaction, cls, deallocs[index - game])) continue;
            }
            const auto original = transaction.stage(method, encodings[index], replacements[index],
                                                    state_->originals[index]);
            if (!original) return false;
            fallbacks[index].store(original);
        }
    }
    state_->active.store(true, std::memory_order_release);
    return true;
}

void DiceHookState::retire_after_rollback() noexcept {
    state_->active.store(false, std::memory_order_release);
    if (std::exchange(state_->listening, false))
        state_->locale_state->unregister_refresh_listener(state_.get());
    installed.clear(state_.get());
    std::lock_guard lock{state_->live_mutex};
    state_->live.clear();
}

}
