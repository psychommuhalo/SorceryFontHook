#include "sfh/combat_hook.h"

#include "sfh/runtime_util.h"
#include "sfh/objc_objects.h"
#include "sfh/ui_text_hook.h"
#include "sfh/utf8.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfh {
#ifdef SFH_STATIC
// Stand-in for the game's two banks of 624 words plus the current cursor.
std::array<std::uint32_t, 1249> test_report_random{};
#endif
namespace {

using detail::objc_send;
constexpr std::string_view combat_encoding{"@12@0:4@8"};
constexpr std::string_view two_objects_encoding{"@16@0:4@8@12"};
constexpr std::string_view report_encoding{"@24@0:4{?=iii}8@20"};
constexpr std::string_view index_encoding{"@12@0:4i8"};
constexpr auto generator_initializer = "initWithEnemyDictionary:modifierSet:";
constexpr auto rebuild_modifiers = "getAttackDefendModsFromDictionary:";
constexpr auto load_resource = "dictionaryWithResource:ofType:";

struct CombatOutcome { int values[3]; };
using ReportFn = ObjcId (*)(ObjcId, Selector, CombatOutcome, ObjcId);

using CombatFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using TwoObjectsFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
using Getter = ObjcId (*)(ObjcId, Selector);

constexpr std::array<std::string_view, 4> pronoun_genders{"neuter", "male", "female", "plural"};
constexpr std::array<std::string_view, 5> pronoun_words{"he", "his", "he's", "him", "himself"};
constexpr std::array pronoun_defaults{"它", "他", "她", "它们"};
constexpr std::array pronoun_keys{"he", "his", "he's", "him", "himself", "pronouns", "gender"};

struct PronounText {
    std::string text;
    mutable std::atomic<ObjcId> retained{};
};

using PronounTable = std::array<std::array<PronounText, pronoun_words.size()>, pronoun_genders.size()>;

void read_pronouns(PronounTable& table, std::string_view tsv) {
    const auto header_end = tsv.find('\n');
    if (header_end == tsv.npos) return;
    tsv.remove_prefix(header_end + 1);
    while (!tsv.empty()) {
        const auto end = tsv.find('\n');
        auto row = tsv.substr(0, end);
        tsv.remove_prefix(end == tsv.npos ? tsv.size() : end + 1);
        if (row.ends_with('\r')) row.remove_suffix(1);
        const auto gender_end = row.find('\t');
        if (gender_end == row.npos) continue;
        const auto word_end = row.find('\t', gender_end + 1);
        if (word_end == row.npos) continue;
        const auto gender = std::ranges::find(pronoun_genders, row.substr(0, gender_end));
        const auto word = std::ranges::find(pronoun_words, row.substr(gender_end + 1, word_end - gender_end - 1));
        const auto text = row.substr(word_end + 1);
        if (gender != pronoun_genders.end() && word != pronoun_words.end() && !text.empty() &&
            text.find('\t') == text.npos && text.find('\0') == text.npos && valid_utf8(text)) {
            table[gender - pronoun_genders.begin()][word - pronoun_words.begin()].text = text;
        }
    }
}

struct ReleaseCombatObject {
    const ObjcObjects* objects;
    void operator()(ObjcId object) const noexcept { objects->release(object); }
};

using OwnedCombatObject = std::unique_ptr<objc_object, ReleaseCombatObject>;

struct LiveCombatGenerator {
    OwnedCombatObject modifiers;
    LocaleMode mode;
    OwnedCombatObject shadow{};
};

struct LiveCombat {
    ObjcId generator;
    std::string resource;
};

}

struct CombatHookState::State {
    State(const RuntimeApi& runtime, const LocaleState* locale, Logger* log, std::string_view tsv)
        : api(runtime), locale_state(locale), logger(log) {
        read_pronouns(pronouns, tsv);
    }

    bool is_zh() const noexcept {
        return locale_state ? locale_state->mode() == LocaleMode::zh : static_zh;
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    const LocaleState* locale_state{};
    bool static_zh{};
    Logger* logger{};
    ObjcMethod pronoun_method{};
    OriginalImpSlot pronoun_original;
    ObjcIvar enemy_dictionary{};
    PronounTable pronouns;
    mutable std::array<std::atomic<ObjcId>, pronoun_keys.size()> pronoun_key_objects{};
    mutable std::array<std::atomic<ObjcId>, pronoun_defaults.size()> pronoun_default_objects{};
    std::ptrdiff_t player_is_female_offset{-1};
    std::size_t player_is_female_size{};
    ObjcClass combat_class{};
    ObjcClass generator_class{};
    ObjcMethod combat_init{};
    ObjcMethod generator_init{};
    OriginalImpSlot combat_init_original;
    OriginalImpSlot generator_init_original;
    ObjcMethod report_method{};
    ObjcMethod random_method{};
    OriginalImpSlot report_original;
    OriginalImpSlot random_original;
    Selector generator_init_selector{};
    Selector state_init_selector{};
    ObjcIvar enemy_ref{};
    ObjcIvar text_generator{};
    std::ptrdiff_t enemy_name_offset{};
    std::ptrdiff_t proper_name_offset{};
    std::ptrdiff_t dictionary_offset{};
    std::ptrdiff_t encounter_modifiers_offset{};
    std::ptrdiff_t player_content_offset{};
    std::ptrdiff_t monster_content_offset{};
    ObjcId resource_receiver{};
    ObjcId array_receiver{};
    std::atomic_bool tracking_combat{};
    std::recursive_mutex live_combat_mutex;
    std::unordered_map<ObjcId, LiveCombat> live_combat;
    std::unordered_map<ObjcId, LiveCombatGenerator> live_generators;
    HookGate* gate{};
    bool listening{};
    bool staged{};
};

namespace {
using State = CombatHookState::State;
HookStateSlot<State> hook_state;
HookSlot pronoun_fallback, combat_init_fallback, generator_init_fallback;
HookSlot report_fallback, random_fallback;
LocaleDeallocHook combat_cleanup, generator_cleanup;
std::mutex hook_install_mutex;
thread_local bool pronoun_hook_active{};

ObjcId cached_pronoun_string(const ObjcObjects& objects, std::atomic<ObjcId>& slot, const char* text) {
    if (const auto cached = slot.load(std::memory_order_acquire)) return cached;
    const auto value = objects.string_with_utf8(text);
    if (!value) return nullptr;
    if (const auto retained = objects.retain(value)) {
        ObjcId existing{};
        if (slot.compare_exchange_strong(existing, retained, std::memory_order_acq_rel))
            return retained;
        objects.release(retained);
        return existing;
    }
    return value;
}

ObjcId pronoun_dictionary_value(const State& state, ObjcId dictionary, std::size_t key_index) {
    if (!dictionary) return nullptr;
    const auto key = cached_pronoun_string(state.objects, state.pronoun_key_objects[key_index],
                                           pronoun_keys[key_index]);
    return key ? objc_send(state.api, dictionary, "objectForKey:", combat_encoding, key) : nullptr;
}

ObjcId chinese_pronoun(const State& state, ObjcId self, ObjcId value) {
    const auto& objects = state.objects;
    const auto* request_text = objects.utf8_string(value);
    if (!request_text) return nullptr;
    const std::string_view request{request_text};
    if (request.empty()) return nullptr;
    const auto word = std::ranges::find_if(pronoun_words, [&](std::string_view candidate) {
        return request == candidate || (request.front() == 'H' && request.substr(1) == candidate.substr(1));
    });
    if (word == pronoun_words.end()) return nullptr;
    const auto word_index = static_cast<std::size_t>(word - pronoun_words.begin());

    const auto dictionary = detail::objc_ivar(state.api, self, state.enemy_dictionary);
    const auto battle_pronouns = pronoun_dictionary_value(state, dictionary, pronoun_words.size());
    if (const auto translation = pronoun_dictionary_value(state, battle_pronouns, word_index)) {
        if (const auto* text = objects.utf8_string(translation); text && *text && valid_utf8(text))
            return translation;
    }
    const auto gender_value = pronoun_dictionary_value(state, dictionary, pronoun_keys.size() - 1);
    const auto* gender_text = gender_value ? objects.utf8_string(gender_value) : nullptr;
    const std::string_view gender = gender_text ? gender_text : "";

    std::size_t pronoun = 0;
    if (const auto found = std::ranges::find(pronoun_genders, gender); found != pronoun_genders.end()) {
        pronoun = static_cast<std::size_t>(found - pronoun_genders.begin());
    } else if (gender == "neuterReflectPlayer" && state.player_is_female_offset >= 0 &&
               state.player_is_female_size != 0) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(self);
        bool is_female{};
        if (state.player_is_female_size == sizeof(int)) {
            int flag{};
            std::memcpy(&flag, bytes + state.player_is_female_offset, sizeof(flag));
            is_female = flag != 0;
        } else {
            is_female = bytes[state.player_is_female_offset] != 0;
        }
        pronoun = is_female ? 2 : 1;
    }

    const auto& entry = state.pronouns[pronoun][word_index];
    if (!entry.text.empty()) {
        if (const auto result = cached_pronoun_string(objects, entry.retained, entry.text.c_str())) return result;
    }
    return cached_pronoun_string(objects, state.pronoun_default_objects[pronoun], pronoun_defaults[pronoun]);
}

ObjcId pronoun_hook(ObjcId self, Selector command, ObjcId value) noexcept {
    const auto state = hook_state.acquire();
    const bool active = state && state->pronoun_method;
    const auto delegate = [&]() noexcept -> ObjcId {
        const auto original = active ? state->pronoun_original.wait() : pronoun_fallback.load();
        if (!original) return nullptr;
        try {
            return typed_imp<CombatFn>(original)(self, command, value);
        } catch (...) {
            return nullptr;
        }
    };
    if (!active) return delegate();

    auto call = state->gate->enter();
    if (!call.extension_enabled() || !self || !value || pronoun_hook_active) {
        return delegate();
    }
    ReentrancyGuard guard{pronoun_hook_active};
    try {
        auto chinese = state->is_zh();
        std::unique_lock lock{state->live_combat_mutex, std::defer_lock};
        if (state->tracking_combat.load(std::memory_order_acquire)) {
            lock.lock();
            if (const auto found = state->live_generators.find(self); found != state->live_generators.end())
                chinese = found->second.mode == LocaleMode::zh;
        }
        if (chinese) {
            if (const auto replacement = chinese_pronoun(*state, self, value)) return replacement;
        } else {
            return delegate();
        }
    } catch (...) {
    }
    return delegate();
}

void prepare_player_gender(State& state, ObjcClass cls) noexcept {
    const auto& api = state.api;
    const auto player = api.class_getInstanceVariable(cls, "_playerIsFemale");
    const auto* type = player ? api.ivar_getTypeEncoding(player) : nullptr;
    if (!type) return;
    const std::string_view encoding{type};
    const std::size_t size = (encoding == "i" || encoding == "I") ? sizeof(int)
        : (encoding == "C" || encoding == "c" || encoding == "B") ? 1u : 0u;
    const auto offset = api.ivar_getOffset(player);
    if (size && offset >= 0 && static_cast<std::size_t>(offset) + size <= api.class_getInstanceSize(cls)) {
        state.player_is_female_offset = offset;
        state.player_is_female_size = size;
    }
}

Imp combat_method(const RuntimeApi& api, ObjcClass cls, Selector selector, std::string_view encoding) {
    const auto method = cls && selector ? api.class_getInstanceMethod(cls, selector) : nullptr;
    return method && encoding_equals(api.method_getTypeEncoding(method), encoding)
        ? api.method_getImplementation(method) : nullptr;
}

// The Win32 report also draws two branch probabilities directly, before
// constructOutputFrom: starts picking text. Only use the verified game layout.
std::uint32_t* report_random_state([[maybe_unused]] ReportFn report) noexcept {
#ifdef SFH_STATIC
    return test_report_random.data();
#else
    const auto base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (!base || reinterpret_cast<const unsigned char*>(report) != base + 0x46ee0) return nullptr;
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != 0x5898f6b2 || nt->OptionalHeader.SizeOfImage != 0x821000 ||
        std::memcmp(base + 0x476c7, "\xe8\x24\x78\xfe\xff", 5) ||
        std::memcmp(base + 0x47bb3, "\xe8\x38\x73\xfe\xff", 5)) return nullptr;
    std::uint32_t* words{};
    std::memcpy(&words, base + 0x2efc9, sizeof(words));
    if (reinterpret_cast<const unsigned char*>(words) != base + 0x5c9530 ||
        !(base[0x5ca8bc] & 1) || *words > 1248) return nullptr;
    return words;
#endif
}

struct ReportRandomSnapshot {
    std::uint32_t* live;
    std::array<std::uint32_t, 1 + 2 * 624> words;

    explicit ReportRandomSnapshot(std::uint32_t* source) noexcept : live(source) {
        std::memcpy(words.data(), live, sizeof(words));
    }
    void restore() const noexcept { std::memcpy(live, words.data(), sizeof(words)); }
};

struct ReportChoices {
    State& state;
    std::vector<int> indices{};
    std::size_t cursor{};
    bool replay{};
    bool valid{true};

    void record(ObjcId content) {
        if (!valid) return;
        valid = false;
        const auto path = objc_send(state.api, content, "path", "@8@0:4");
        const auto chars = state.objects.utf8_string(path);
        if (!chars) return;
        const std::string_view text{chars};
        const auto dot = text.rfind('.');
        if (dot == text.npos) return;
        int index{};
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data() + dot + 1, end, index);
        if (parsed.ec != std::errc{} || parsed.ptr != end || index < 0) return;
        indices.push_back(index);
        valid = true;
    }

    ObjcId next(ObjcId content) {
        if (!valid) return nullptr;
        valid = false;
        if (!content || cursor == indices.size()) return nullptr;
        const auto& api = state.api;
        const auto items = objc_send(api, content, "array", "@8@0:4");
        const auto size = objc_send<unsigned>(api, items, "count", "I8@0:4");
        if (!size) return nullptr;
        const auto index = (std::min)(static_cast<unsigned>(indices[cursor++]), size - 1);
        const auto result = objc_send(api, content, "contentAtIndex:", index_encoding, static_cast<int>(index));
        valid = result != nullptr;
        return result;
    }
};

thread_local ReportChoices* current_choices{};

struct ReportScope {
    explicit ReportScope(ReportChoices& choices) noexcept { current_choices = &choices; }
    ~ReportScope() { current_choices = nullptr; }
};

ObjcId random_hook(ObjcId self, Selector command) noexcept {
    ObjcId result{};
    auto* choices = current_choices;
    try {
        if (choices && choices->replay) return choices->next(self);
        const auto state = hook_state.acquire();
        const auto original = state && state->random_method ? state->random_original.wait() : random_fallback.load();
        if (original) result = typed_imp<Getter>(original)(self, command);
        if (choices) choices->record(result);
    } catch (...) {
        if (choices) choices->valid = false;
    }
    return result;
}

template<class Init, class... Args>
OwnedCombatObject make_combat_object(const ObjcObjects& objects, ObjcClass cls, Selector selector,
                                     Init init, Args... args) {
    OwnedCombatObject storage{objects.alloc(cls), ReleaseCombatObject{&objects}};
    if (!storage) return {};
    const auto result = init(storage.get(), selector, args...);
    // An Objective-C initializer consumes the allocation, including on a nil return.
    storage.release();
    return OwnedCombatObject{result, ReleaseCombatObject{&objects}};
}

OwnedCombatObject copy_combat_state(State& state, ObjcId source) {
    const auto cls = state.api.object_getClass(source);
    const auto init = typed_imp<CombatFn>(combat_method(state.api, cls, state.state_init_selector, combat_encoding));
    if (!init) return {};
    const auto data = objc_send(state.api, source, "dictionaryOfData", "@8@0:4");
    if (!data) return {};
    // dictionaryOfData shares textCycleCounts. initWithDictionary: copies it before the live report advances it.
    return make_combat_object(state.objects, cls, state.state_init_selector, init, data);
}

ObjcId load_fight_scene(State& state, const LiveCombat& live) {
    const auto path = state.objects.string_with_utf8(live.resource.c_str());
    return path ? objc_send(state.api, state.resource_receiver, load_resource, two_objects_encoding, path, ObjcId{})
                : nullptr;
}

ObjcId shadow_generator(State& state, const LiveCombat& live, LiveCombatGenerator& generator) {
    if (!generator.shadow) {
        const auto dictionary = load_fight_scene(state, live);
        const auto init = typed_imp<TwoObjectsFn>(state.generator_init_original.wait());
        if (!dictionary || !init) return nullptr;
        generator.shadow = make_combat_object(state.objects, state.generator_class, state.generator_init_selector,
                                              init, dictionary, generator.modifiers.get());
        if (!generator.shadow) return nullptr;
    }
    if (state.player_is_female_size > 0) {
        const auto offset = state.player_is_female_offset;
        std::memcpy(reinterpret_cast<unsigned char*>(generator.shadow.get()) + offset,
                    reinterpret_cast<const unsigned char*>(live.generator) + offset, state.player_is_female_size);
    }
    return generator.shadow.get();
}

ObjcId report_hook(ObjcId self, Selector command, CombatOutcome outcome, ObjcId source) noexcept {
    const auto state = hook_state.acquire();
    const auto original = typed_imp<ReportFn>(state && state->report_method
        ? state->report_original.wait() : report_fallback.load());
    if (!original) return nullptr;
    const auto primary = [&]() noexcept -> ObjcId {
        try {
            return original(self, command, outcome, source);
        } catch (...) {
            return nullptr;
        }
    };
    if (!state || !self || !source || current_choices) return primary();
    const auto call = state->gate->enter();
    if (!call.extension_enabled() || !state->tracking_combat.load(std::memory_order_acquire)) return primary();

    ObjcId result{};
    try {
        std::lock_guard lock{state->live_combat_mutex};
        const auto battle = std::ranges::find_if(state->live_combat, [self](const auto& entry) {
            return entry.second.generator == self;
        });
        const auto entry = state->live_generators.find(self);
        if (battle == state->live_combat.end() || entry == state->live_generators.end()) return primary();
        const auto mode = entry->second.mode;
        const auto other_mode = mode == LocaleMode::en ? LocaleMode::zh : LocaleMode::en;
        const auto owner = battle->first;
        OwnedCombatObject copy{};
        {
            LocaleState::ScopedThreadMode other(other_mode);
            copy = copy_combat_state(*state, source);
        }
        if (!copy || copy.get() == source) return primary();

        ReportChoices choices{*state};
        ReportScope scope{choices};
        const auto random = report_random_state(original);
        if (!random) return primary();
        const ReportRandomSnapshot before{random};
        result = primary();
        if (!result || !choices.valid) return result;
        const auto live = state->live_combat.find(owner);
        const auto generator = state->live_generators.find(self);
        if (live == state->live_combat.end() || live->second.generator != self ||
            generator == state->live_generators.end() || generator->second.mode != mode) return result;
        choices.replay = true;
        LocaleState::ScopedThreadMode other(other_mode);
        const auto shadow = shadow_generator(*state, live->second, generator->second);
        if (!shadow || shadow == self) return result;
        ObjcId translated{};
        {
            struct RestoreRandom : ReportRandomSnapshot {
                using ReportRandomSnapshot::ReportRandomSnapshot;
                ~RestoreRandom() { restore(); }
            } after{random};
            before.restore();
            translated = original(shadow, command, outcome, copy.get());
        }
        if (!translated || !choices.valid || choices.cursor != choices.indices.size()) return result;
        const auto left = state->objects.utf8_string(result);
        const auto right = state->objects.utf8_string(translated);
        if (left && right) {
            if (mode == LocaleMode::en) remember_ui_pair(left, right);
            else remember_ui_pair(right, left);
        }
    } catch (...) {
        if (!result) return primary();
    }
    return result;
}

void swap_combat_object(ObjcId object, std::ptrdiff_t offset, OwnedCombatObject& replacement) noexcept {
    auto* storage = reinterpret_cast<unsigned char*>(object) + offset;
    ObjcId previous{};
    std::memcpy(&previous, storage, sizeof(previous));
    const auto next = replacement.release();
    std::memcpy(storage, &next, sizeof(next));
    replacement.reset(previous);
}

void reload_combat(State& state, ObjcId combat, const LiveCombat& live,
                   LiveCombatGenerator& generator, LocaleMode mode) {
    const auto& api = state.api;
    const auto hold = [&](ObjcId value) {
        return OwnedCombatObject{state.objects.retain(value), ReleaseCombatObject{&state.objects}};
    };
    const auto rebuild_selector = api.sel_registerName(rebuild_modifiers);
    const auto rebuild = typed_imp<void (*)(ObjcId, Selector, ObjcId)>(combat_method(
        api, api.object_getClass(live.generator), rebuild_selector, "v12@0:4@8"));
    if (!rebuild) return;

    const auto generation = state.locale_state->generation();
    if (state.locale_state->mode() != mode) return;
    auto dictionary = hold(load_fight_scene(state, live));
    if (!dictionary || generation != state.locale_state->generation() || state.locale_state->mode() != mode) return;
    const auto lookup = [&](const char* key) -> ObjcId {
        const auto object = state.objects.string_with_utf8(key);
        return object ? objc_send(api, dictionary.get(), "objectForKey:", combat_encoding, object) : nullptr;
    };
    auto name = hold(lookup("name"));
    if (!name || !state.objects.utf8_string(name.get())) return;
    int proper{};
    if (const auto value = lookup("proper")) {
        const auto bool_value = api.sel_registerName("boolValue");
        const auto read = typed_imp<int (*)(ObjcId, Selector)>(combat_method(
            api, api.object_getClass(value), bool_value, "i8@0:4"));
        if (!read) return;
        proper = read(value, bool_value);
    }

    // The game's initializer rebuilds the modifier keys from the caller's player/monster sets.
    std::array<ObjcId, 2> sets{};
    auto modifiers = hold(nullptr);
    if (generator.modifiers) {
        const auto object_for_key = api.sel_registerName("objectForKey:");
        const auto get_set = typed_imp<CombatFn>(combat_method(
            api, api.object_getClass(generator.modifiers.get()), object_for_key, combat_encoding));
        const auto player_key = state.objects.string_with_utf8("player");
        const auto monster_key = state.objects.string_with_utf8("monster");
        if (!get_set || !player_key || !monster_key) return;
        sets = {get_set(generator.modifiers.get(), object_for_key, player_key),
                get_set(generator.modifiers.get(), object_for_key, monster_key)};
        modifiers = hold(objc_send(api, state.array_receiver, "array", "@8@0:4"));
        if (!modifiers) return;
    }
    swap_combat_object(live.generator, state.encounter_modifiers_offset, modifiers);
    try {
        for (const auto set : sets)
            if (set) rebuild(live.generator, rebuild_selector, set);
    } catch (...) {
        swap_combat_object(live.generator, state.encounter_modifiers_offset, modifiers);
        throw;
    }

    swap_combat_object(live.generator, state.dictionary_offset, dictionary);
    swap_combat_object(combat, state.enemy_name_offset, name);
    auto* proper_storage = reinterpret_cast<unsigned char*>(combat) + state.proper_name_offset;
    std::memcpy(proper_storage, &proper, sizeof(proper));
    // reportTextFromOutcome:state: builds these from the active dictionary for each report.
    auto player = hold(nullptr);
    auto monster = hold(nullptr);
    swap_combat_object(live.generator, state.player_content_offset, player);
    swap_combat_object(live.generator, state.monster_content_offset, monster);
    generator.mode = mode;
    generator.shadow.reset();
}

void refresh_combat(void* context, LocaleMode mode) noexcept {
    auto& state = *static_cast<State*>(context);
    const auto call = state.gate->enter();
    if (!call.extension_enabled() || !state.tracking_combat.load(std::memory_order_acquire)) return;
    try {
        std::lock_guard lock{state.live_combat_mutex};
        std::vector<ObjcId> combats;
        combats.reserve(state.live_combat.size());
        for (const auto& entry : state.live_combat) combats.push_back(entry.first);
        for (const auto combat : combats) {
            const auto found = state.live_combat.find(combat);
            if (found == state.live_combat.end()) continue;
            const auto& live = found->second;
            const auto generator = state.live_generators.find(live.generator);
            if (generator == state.live_generators.end() || generator->second.mode == mode) continue;
            const OwnedCombatObject retained{state.objects.retain(combat), ReleaseCombatObject{&state.objects}};
            if (!retained || detail::objc_ivar(state.api, combat, state.text_generator) != live.generator) continue;
            try {
                reload_combat(state, combat, live, generator->second, mode);
            } catch (...) {
            }
        }
    } catch (...) {
    }
}

ObjcId combat_init_hook(ObjcId self, Selector command, ObjcId dictionary) noexcept {
    const auto state = hook_state.acquire();
    const auto original = state && state->combat_init ? state->combat_init_original.wait()
                                                       : combat_init_fallback.load();
    if (!original) return nullptr;
    ObjcId result{};
    try {
        if (!state) return typed_imp<CombatFn>(original)(self, command, dictionary);
        const auto call = state->gate->enter();
        result = typed_imp<CombatFn>(original)(self, command, dictionary);
        if (!result || !call.extension_enabled() || !state->tracking_combat.load(std::memory_order_acquire))
            return result;
        const auto generator = detail::objc_ivar(state->api, result, state->text_generator);
        const auto ref = detail::objc_ivar(state->api, result, state->enemy_ref);
        const auto* name = ref ? state->objects.utf8_string(ref) : nullptr;
        std::lock_guard lock{state->live_combat_mutex};
        if (name && *name && state->live_generators.contains(generator)) {
            state->live_combat.insert_or_assign(result, LiveCombat{generator, std::string{"FightScenes/"} + name + ".json"});
        }
    } catch (...) {
    }
    return result;
}

ObjcId generator_init_hook(ObjcId self, Selector command, ObjcId dictionary, ObjcId modifiers) noexcept {
    const auto state = hook_state.acquire();
    const auto original = state && state->generator_init ? state->generator_init_original.wait()
                                                          : generator_init_fallback.load();
    if (!original) return nullptr;
    ObjcId result{};
    try {
        if (!state) return typed_imp<TwoObjectsFn>(original)(self, command, dictionary, modifiers);
        const auto call = state->gate->enter();
        const auto mode = state->locale_state->mode();
        result = typed_imp<TwoObjectsFn>(original)(self, command, dictionary, modifiers);
        if (!result || !call.extension_enabled() || !state->tracking_combat.load(std::memory_order_acquire))
            return result;
        OwnedCombatObject retained{state->objects.retain(modifiers), ReleaseCombatObject{&state->objects}};
        if (modifiers && !retained) return result;
        std::lock_guard lock{state->live_combat_mutex};
        state->live_generators.insert_or_assign(result, LiveCombatGenerator{std::move(retained), mode});
    } catch (...) {
    }
    return result;
}

void combat_dealloc(ObjcId self, Selector command) noexcept {
    if (const auto state = hook_state.acquire()) {
        OwnedCombatObject shadow{};
        std::lock_guard lock{state->live_combat_mutex};
        if (const auto removed = state->live_combat.extract(self)) {
            const auto generator = state->live_generators.find(removed.mapped().generator);
            if (generator != state->live_generators.end()) shadow = std::move(generator->second.shadow);
        }
    }
    combat_cleanup.forward(self, command);
}

void generator_dealloc(ObjcId self, Selector command) noexcept {
    if (const auto state = hook_state.acquire()) {
        // A modifier set can release game objects. Remove the entry before releasing it.
        decltype(state->live_generators)::node_type removed;
        {
            std::lock_guard lock{state->live_combat_mutex};
            removed = state->live_generators.extract(self);
            if (removed) {
                std::erase_if(state->live_combat, [self](const auto& entry) {
                    return entry.second.generator == self;
                });
            }
        }
    }
    generator_cleanup.forward(self, command);
}

void prepare_combat_tracking(State& state, RuntimeBridge& bridge, ObjcClass generator) {
    const auto& api = state.api;
    if (!state.locale_state || !api.class_getSuperclass) return;
    const auto combat = api.objc_getClass("Combat");
    const auto resource_class = api.objc_getClass("NSDictionary");
    const auto array_class = api.objc_getClass("NSMutableArray");
    const auto load = bridge.selector(load_resource);
    const auto array = bridge.selector("array");
    const auto rebuild = bridge.selector(rebuild_modifiers);
    const auto own_method = [&](ObjcClass cls, const char* name, std::string_view type) -> ObjcMethod {
        const auto selector = bridge.selector(name);
        if (!combat_method(api, cls, selector, type)) return nullptr;
        const auto method = api.class_getInstanceMethod(cls, selector);
        const auto parent = api.class_getSuperclass(cls);
        return !parent || method != api.class_getInstanceMethod(parent, selector) ? method : nullptr;
    };
    const auto combat_init = own_method(combat, "initWithDictionary:", combat_encoding);
    const auto generator_init = own_method(generator, generator_initializer, two_objects_encoding);
    if (!combat_init || !generator_init || !resource_class || !array_class || !bridge.selector("boolValue") ||
        !combat_method(api, api.object_getClass(reinterpret_cast<ObjcId>(resource_class)), load, two_objects_encoding) ||
        !combat_method(api, api.object_getClass(reinterpret_cast<ObjcId>(array_class)), array, "@8@0:4") ||
        !combat_method(api, generator, rebuild, "v12@0:4@8")) return;

    const auto ref = detail::objc_ivar(api, combat, "_enemyRef");
    const auto text = detail::objc_ivar(api, combat, "_textGenerator");
    const auto name = detail::objc_ivar(api, combat, "_enemyName");
    const auto proper = bridge.validated_ivar(combat, "_enemyNameIsProperNoun");
    const auto modifiers = detail::objc_ivar(api, generator, "_encounterModifierSet");
    const auto player = detail::objc_ivar(api, generator, "_playerContent");
    const auto monster = detail::objc_ivar(api, generator, "_monsterContent");
    if (!ref || !text || !name || !proper || !modifiers || !player || !monster ||
        !encoding_equals(api.ivar_getTypeEncoding(proper), "i")) return;

    state.combat_class = combat;
    state.generator_class = generator;
    state.combat_init = combat_init;
    state.generator_init = generator_init;
    state.enemy_ref = ref;
    state.text_generator = text;
    state.enemy_name_offset = api.ivar_getOffset(name);
    state.proper_name_offset = api.ivar_getOffset(proper);
    state.dictionary_offset = api.ivar_getOffset(state.enemy_dictionary);
    state.encounter_modifiers_offset = api.ivar_getOffset(modifiers);
    state.player_content_offset = api.ivar_getOffset(player);
    state.monster_content_offset = api.ivar_getOffset(monster);
    state.resource_receiver = reinterpret_cast<ObjcId>(resource_class);
    state.array_receiver = reinterpret_cast<ObjcId>(array_class);

    auto content = api.objc_getClass("TextGenContent");
    if (!content) content = api.objc_getClass("CombatTextContent");
    const auto random = own_method(content, "getRandom", "@8@0:4");
    const auto report = own_method(generator, "reportTextFromOutcome:state:", report_encoding);
    if (!random || !report) return;
    state.generator_init_selector = bridge.selector(generator_initializer);
    state.state_init_selector = bridge.selector("initWithDictionary:");
    if (!state.generator_init_selector || !state.state_init_selector || !bridge.selector("dictionaryOfData") ||
        !bridge.selector("count") || !combat_method(api, content, bridge.selector("path"), "@8@0:4") ||
        !combat_method(api, content, array, "@8@0:4") ||
        !combat_method(api, content, bridge.selector("contentAtIndex:"), index_encoding)) return;
    state.random_method = random;
    state.report_method = report;
}

void stop_tracking(State& state) noexcept {
    state.tracking_combat.store(false, std::memory_order_release);
    if (std::exchange(state.listening, false)) state.locale_state->unregister_refresh_listener(&state);
}

}

CombatHookState::CombatHookState(const RuntimeApi& api, const LocaleState* locale, Logger* logger,
                                 std::string_view pronoun_tsv) noexcept {
    try {
        state_ = std::make_shared<State>(api, locale, logger, pronoun_tsv);
    } catch (...) {
    }
}

CombatHookState::CombatHookState(const RuntimeApi& api, bool static_zh, Logger* logger,
                                 std::string_view pronoun_tsv) noexcept
    : CombatHookState(api, nullptr, logger, pronoun_tsv) {
    if (state_) state_->static_zh = static_zh;
}

bool CombatHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->gate || (!state_->locale_state && !state_->static_zh)) return false;
        const auto& api = state_->api;
        if (!api.objc_getClass || !api.sel_registerName || !api.class_getInstanceMethod ||
            !api.method_getImplementation || !api.method_getTypeEncoding || !api.method_setImplementation ||
            !api.object_getClass || !api.objc_msg_lookup || !api.object_getIvar) return false;
        const auto generator = api.objc_getClass("CombatTextGenerator");
        const auto selector = bridge.selector("genderedPronoun:");
        const auto original = combat_method(api, generator, selector, combat_encoding);
        state_->enemy_dictionary = detail::objc_ivar(api, generator, "_enemyDictionary");
        const auto type = state_->enemy_dictionary ? api.ivar_getTypeEncoding(state_->enemy_dictionary) : nullptr;
        if (!original || original == callback_imp(&pronoun_hook) || !bridge.selector("objectForKey:") ||
            !type || (type[1] && type[1] != '"')) {
            if (state_->logger) state_->logger->write(LogSeverity::warning,
                "combat zh pronoun hook unavailable reason=target_validation");
            return false;
        }
        state_->pronoun_method = api.class_getInstanceMethod(generator, selector);
        prepare_player_gender(*state_, generator);
        prepare_combat_tracking(*state_, bridge, generator);
        state_->gate = &gate;
        if (!hook_state.install(state_)) return false;
        gate.disable();
        if (state_->combat_init) {
            state_->listening = state_->locale_state->register_refresh_listener(
                state_.get(), &refresh_combat, RefreshPhase::data_reload);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool CombatHookState::stage(HookTransaction& transaction) noexcept {
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_ || !hook_state.holds(state_.get()) || state_->staged) return false;
        const auto stage_hook = [&](ObjcMethod method, std::string_view encoding, Imp replacement,
                                    OriginalImpSlot& original, HookSlot& fallback, const char* name) {
            if (!method) return false;
            const auto checkpoint = transaction.checkpoint();
            if (const auto displaced = transaction.stage(method, encoding, replacement, original)) {
                fallback.store(displaced);
                if (state_->logger) state_->logger->write(LogSeverity::info, "%s hook staged", name);
                return true;
            }
            transaction.rollback_to(checkpoint);
            if (state_->logger) state_->logger->write(LogSeverity::warning,
                                                     "%s hook unavailable reason=stage_failed", name);
            return false;
        };
        state_->staged = stage_hook(state_->pronoun_method, combat_encoding, callback_imp(&pronoun_hook),
                                    state_->pronoun_original, pronoun_fallback, "combat zh pronoun");
        if (!state_->staged) stop_tracking(*state_);
        if (!state_->listening) return state_->staged;

        const auto checkpoint = transaction.checkpoint();
        if (!combat_cleanup.stage(state_->api, transaction, state_->combat_class, callback_imp(&combat_dealloc)) ||
            !generator_cleanup.stage(state_->api, transaction, state_->generator_class, callback_imp(&generator_dealloc)) ||
            !stage_hook(state_->combat_init, combat_encoding, callback_imp(&combat_init_hook),
                        state_->combat_init_original, combat_init_fallback, "combat locale init") ||
            !stage_hook(state_->generator_init, two_objects_encoding, callback_imp(&generator_init_hook),
                        state_->generator_init_original, generator_init_fallback, "combat generator locale init")) {
            stop_tracking(*state_);
            return transaction.rollback_to(checkpoint);
        }
        state_->tracking_combat.store(true, std::memory_order_release);
        const auto optional = transaction.checkpoint();
        if (state_->report_method &&
            (!stage_hook(state_->random_method, "@8@0:4", callback_imp(&random_hook),
                         state_->random_original, random_fallback, "combat random") ||
             !stage_hook(state_->report_method, report_encoding, callback_imp(&report_hook),
                         state_->report_original, report_fallback, "combat report"))) {
            return transaction.rollback_to(optional);
        }
        return true;
    } catch (...) {
        return false;
    }
}

void CombatHookState::retire_after_rollback() noexcept {
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_ || !hook_state.holds(state_.get())) return;
        stop_tracking(*state_);
        hook_state.clear(state_.get());
        {
            std::lock_guard lock{state_->live_combat_mutex};
            state_->live_combat.clear();
            state_->live_generators.clear();
        }
        const auto release = [&](std::atomic<ObjcId>& slot) {
            if (const auto retained = slot.exchange(nullptr, std::memory_order_acq_rel))
                state_->objects.release(retained);
        };
        for (auto& key : state_->pronoun_key_objects) release(key);
        for (auto& value : state_->pronoun_default_objects) release(value);
        for (auto& gender : state_->pronouns)
            for (auto& value : gender) release(value.retained);
    } catch (...) {
    }
}

}
