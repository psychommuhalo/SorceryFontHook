#include "story_refresh_hook.h"

#include "sfh/native_json.h"
#include "sfh/objc_objects.h"
#include "sfh/runtime_util.h"
#include "sfh/ui_text_hook.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sfh {
namespace {
using detail::objc_send;
using NoArgObjectFn = ObjcId (*)(ObjcId, Selector);
using ObjectSetter = void (*)(ObjcId, Selector, ObjcId);
using VoidMethod = void (*)(ObjcId, Selector);
struct ReleaseObject {
    const ObjcObjects* objects{};
    void operator()(ObjcId object) const noexcept { objects->release(object); }
};

using OwnedObject = std::unique_ptr<objc_object, ReleaseObject>;

struct SimpleFrame { float x, y, width, height; };

using FightNode = native_json::JsonValue;

// Saved rounds contain the rendered strings. Match the same branches of the
// two scene trees without running game logic or advancing the combat RNG.
std::string report_key(std::string_view value) {
    std::string result;
    while (!value.empty()) {
        // A stop at the end of a play disappears before a joining comma.
        if (value.starts_with("。")) { value.remove_prefix(3); continue; }
        const auto c = value.front();
        value.remove_prefix(1);
        if (c == ' ' || c == '\t' || c == '\r' || c == '.') continue;
        result += c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    }
    return result;
}

struct SavedReport {
    struct Part {
        std::string key, output;
        std::size_t next{};
    };
    using Index = std::unordered_map<std::string, std::vector<Part>>;
    // Slot zero starts and ends a phrase. Alternatives share the remaining
    // slots so nested choices never materialize a Cartesian product.
    std::vector<std::array<Index, 2>> phrases{1};
    std::string enemy_en, enemy_zh;
    static constexpr std::size_t prefix_size = 4;

    void compile(const FightNode& en, const FightNode& zh, std::size_t start, std::size_t end) {
        if (en.kind != zh.kind) return;
        const auto literal = [&](const std::string& english, const std::string& chinese) {
            for (const bool to_english : {false, true}) {
                auto key = report_key(to_english ? chinese : english);
                auto& bucket = phrases[start][to_english][key.substr(0, prefix_size)];
                bucket.push_back({std::move(key), to_english ? english : chinese, end});
            }
        };
        if (en.kind == FightNode::Kind::string) return literal(en.string_value, zh.string_value);
        if (en.kind == FightNode::Kind::array) {
            if (en.array_value.empty() && zh.array_value.empty()) return literal({}, {});
            std::size_t i = 0;
            for (const auto& left : en.array_value) {
                const auto last = &left == &en.array_value.back();
                const auto next = last ? end : phrases.size();
                if (!last) phrases.emplace_back();
                // The locale compiler removes standalone English space nodes.
                const bool space = left.kind == FightNode::Kind::string && left.string_value == " ";
                if (space && (i == zh.array_value.size() || zh.array_value[i].string_value != " ")) {
                    if (last && i != zh.array_value.size()) return;
                    compile(left, FightNode::string({}), start, next);
                } else {
                    if (i == zh.array_value.size() || (last && i + 1 != zh.array_value.size())) return;
                    compile(left, zh.array_value[i++], start, next);
                }
                start = next;
            }
            return;
        }
        if (const auto tag = en.member("tag"); tag && !tag->array_value.empty()) {
            const auto& name = tag->array_value.front().string_value;
            // Plays are matched separately from the surrounding format string.
            if (name == "PLAYER TEXT" || name == "MONSTER TEXT") return literal({}, {});
            if (name == "the monster" || name == "The monster") {
                literal((name.starts_with('T') ? "The " : "the ") + enemy_en, enemy_zh);
                literal("he", "他");
                literal("she", "她");
                literal("it", "它");
                literal("they", "他们");
            }
            return;
        }
        for (const std::string_view key : {"sequence", "cycle", "random", "then", "otherwise"}) {
            const auto left = en.member(key), right = zh.member(key);
            if (!left || !right) continue;
            if (key == "then" || key == "otherwise") {
                compile(*left, *right, start, end);
            } else if (left->array_value.size() == right->array_value.size()) {
                for (std::size_t i = 0; i < left->array_value.size(); ++i)
                    compile(left->array_value[i], right->array_value[i], start, end);
            }
        }
    }

    void collect(const FightNode& en, const FightNode& zh, unsigned levels = 0) {
        if (en.kind == FightNode::Kind::object && !en.member("tag") && !en.member("condition") &&
            !en.member("sequence") && !en.member("cycle") && !en.member("random")) {
            for (const auto& [key, value] : en.object_value) {
                if (const auto other = zh.member(key)) collect(value, *other, levels);
            }
        } else if (levels && en.kind == FightNode::Kind::array) {
            if (en.array_value.size() != zh.array_value.size()) return;
            for (std::size_t i = 0; i < en.array_value.size(); ++i)
                collect(en.array_value[i], zh.array_value[i], levels - 1);
        } else {
            compile(en, zh, 0, 0);
        }
    }

    SavedReport(const FightNode& en, const FightNode& zh, std::string_view ref)
        : enemy_en(en.member("name")->string_value), enemy_zh(zh.member("name")->string_value) {
        if (ref == "beggar_tutorial" && enemy_zh == "Beggar") enemy_zh = "乞丐";
        for (const auto section : {"weakeningText", "failingText", "endText", "situationContent"}) {
            const auto left = en.member(section), right = zh.member(section);
            if (!left || !right) continue;
            if (std::string_view{section} != "situationContent") {
                collect(*left, *right);
                continue;
            }
            for (const auto& [name, situation] : left->object_value) {
                const auto other = right->member(name);
                if (!other) continue;
                for (const auto key : {"plays", "formatStrings"}) {
                    const auto a = situation.member(key), b = other->member(key);
                    if (a && b) collect(*a, *b, std::string_view{key} == "plays" ? 2 : 3);
                }
            }
        }
    }

    std::string render(const std::string& input, bool to_english, const Part& suffix) const {
        // Each input offset at a join needs just one output or an ambiguity marker.
        using Matches = std::unordered_map<std::size_t, std::optional<std::string>>;
        constexpr std::size_t max_offsets = 256;
        std::unordered_map<std::size_t, Matches> partial;
        std::vector<std::pair<std::size_t, std::size_t>> pending;
        // Two incompatible translations of the same prefix make the round ambiguous.
        Matches matched{{0, std::string{}}};
        const auto extend = [](Matches& results, std::size_t end, std::optional<std::string> text) {
            const auto [it, inserted] = results.try_emplace(end, std::move(text));
            if (inserted) return true;
            if (!it->second || it->second == text) return false;
            it->second.reset();
            return true;
        };
        for (std::size_t i = 0; i < input.size(); ++i) {
            const auto found = matched.find(i);
            if (found == matched.end()) continue;
            const auto& prefix = found->second;
            if (input[i] == '\n') {
                extend(matched, i + 1, prefix ? std::optional{*prefix + '\n'} : std::nullopt);
                continue;
            }
            const auto append = [&](std::size_t end, const std::optional<std::string>& output) {
                if (end - i < 2 || (output && output->empty())) return;
                if (!prefix || !output) {
                    extend(matched, end, std::nullopt);
                    return;
                }
                auto next = *prefix;
                while (!next.empty() && next.back() == ' ') next.pop_back();
                const auto first = output->find_first_not_of(' ');
                if (first == std::string::npos) return;
                const auto tail = std::string_view{*output}.substr(first);
                if (tail.starts_with(',') || tail.starts_with("，")) {
                    if (next.ends_with('.')) next.pop_back();
                    if (next.ends_with("。")) next.resize(next.size() - 3);
                } else if (to_english && !next.empty() && !next.ends_with('\n') && !tail.starts_with('<')) {
                    next += ' ';
                }
                next += tail;
                extend(matched, end, std::move(next));
            };
            if (!suffix.key.empty() && input.compare(i, suffix.key.size(), suffix.key) == 0)
                append(i + suffix.key.size(), suffix.output);
            partial.clear();
            partial[0].emplace(i, std::string{});
            pending.emplace_back(0, i);
            while (!pending.empty()) {
                const auto [slot, pos] = pending.back();
                pending.pop_back();
                const auto& head = partial.at(slot).at(pos);
                const auto& index = phrases[slot][to_english];
                // Short literals and empty format tags have their own buckets.
                for (std::size_t n = 0; n <= prefix_size && pos + n <= input.size(); ++n) {
                    const auto bucket = index.find(input.substr(pos, n));
                    if (bucket == index.end()) continue;
                    for (const auto& part : bucket->second) {
                        if (input.compare(pos, part.key.size(), part.key) != 0) continue;
                        const auto end = pos + part.key.size();
                        auto output = head ? std::optional{*head + part.output} : std::nullopt;
                        if (!part.next) {
                            append(end, output);
                            continue;
                        }
                        // Bound distinct live offsets per join, independently of the number of choices.
                        auto& reached = partial[part.next];
                        if (reached.size() == max_offsets && !reached.contains(end)) return {};
                        if (extend(reached, end, std::move(output))) pending.emplace_back(part.next, end);
                    }
                }
            }
        }
        return matched[input.size()].value_or("");
    }
};
}

struct StoryRefreshHook::State {
    explicit State(PakRouteObserver& pak) : routes(pak) {}
    PakRouteObserver& routes;
    const RuntimeApi& api = routes.api();
    HookGate& gate = routes.gate();
    const LocaleState* locale_state = routes.story_locale();
    std::recursive_mutex& knot_mutex = routes.knot_mutex();
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    std::unordered_map<std::string, SavedReport> reports;

    struct ChunkEntry {
        OwnedObject chunk, name, context;
    };
    struct ContentSlot {
        OwnedObject view;
        std::string initial_markup;
        std::vector<OwnedObject> appended;
    };
    struct ChunkDisplay {
        OwnedObject content_array;
        std::vector<ContentSlot> text_views;
        std::vector<ObjcId> visible_views;
        ObjcId chunk{}, previous_chunk{}, reused_view{};
        std::string selected_path, selected_title, alternate_title;
    };
    struct PendingChoice {
        ObjcId previous{}, next{}, content_view{};
        std::string path, title;
    } pending_choice;
    struct SimpleDisplay {
        ObjcId chunk{}, previous{};
        SimpleFrame frame{};
        OwnedObject color;
        int out_of_metaphor{};
    };
    // These owners are weak and removed by their dealloc hooks.
    ObjcId active_story{}, options_view{}, options_chunk{}, latest_chunk{};
    bool title_options{};
    std::unordered_map<ObjcId, ChunkEntry> chunk_entries;
    std::unordered_set<ObjcId> non_replayable_chunks;
    std::unordered_map<ObjcId, std::vector<ChunkDisplay>> content_displays;
    std::unordered_map<ObjcId, SimpleDisplay> simple_displays;
    std::vector<ObjcId> markers;
    std::vector<std::pair<std::string, std::string>> map_titles;
    std::string_view map_route;
    ObjcClass chunk_class{}, chunk_view_class{}, string_class{}, simple_option_class{};
    ObjcIvar chunk_entry_name{}, custom_class_name{};
    ObjcIvar simple_label{}, simple_options{}, simple_option_path{}, simple_option_label{};
    std::atomic_bool views_enabled{};

    void forget_story() noexcept;
    void track_story(ObjcId story);
    void track_options(ObjcId view, ObjcId chunk, ObjcId options, bool titles);
    void capture_choice(ObjcId view, int index, ObjcId next);
    void track_content(ObjcId view, ObjcId array, ObjcId views, ObjcId reused);
    void track_append(ObjcId view, ObjcId chunk_view, ObjcId fragment);
    void bind_display(ChunkDisplay& display, ObjcId chunk, ObjcId previous);
    void prune_content(ObjcId view);
    void prune_entries();
    bool is_non_replayable_chunk(ObjcId chunk, bool* combat = nullptr) const;
    void recover_combat_pairs(ObjcId chunk, LocaleMode mode);
    void localize_chunk_array(ObjcId chunk, LocaleMode mode) const;

    Imp implementation(ObjcId receiver, Selector sel, std::string_view encoding = {}) const {
        const auto cls = receiver && sel ? api.object_getClass(receiver) : nullptr;
        const auto method = cls && sel ? api.class_getInstanceMethod(cls, sel) : nullptr;
        if (!encoding.empty() && (!method || !encoding_equals(api.method_getTypeEncoding(method), encoding))) return nullptr;
        return method ? api.method_getImplementation(method) : nullptr;
    }
    OwnedObject own(ObjcId object) const { return OwnedObject{object, ReleaseObject{&objects}}; }
    OwnedObject hold(ObjcId object) const { return own(objects.retain(object)); }
    ObjcId copy_context(ObjcId context) const {
        return objc_send(api, context, "copyWithZone:", {}, static_cast<void*>(nullptr));
    }
    std::uint32_t count(ObjcId array) const { return objc_send<std::uint32_t>(api, array, "count"); }
    ObjcId at(ObjcId array, std::uint32_t index) const { return objc_send(api, array, "objectAtIndex:", {}, index); }
    std::string text(ObjcId value) const {
        const auto utf8 = value ? objects.utf8_string(value) : nullptr;
        return utf8 ? utf8 : "";
    }
    void refresh_views(LocaleMode mode, bool has_roots);
    ObjcId member(ObjcId dictionary, const char* key) const {
        return objc_send(api, dictionary, "objectForKey:", {}, objects.string_with_utf8(key));
    }
    void load_map_titles();
    ObjcId map_title(ObjcId title, LocaleMode mode);
    OwnedObject replay_chunk(ObjcId chunk, ObjcId context, ObjcId before);
    void layout_text(ObjcId label) const;
    void layout_chunk(ObjcId view) const;
    ObjcId localized_markup(const ContentSlot& slot, LocaleMode mode) const;
    bool refresh_content(ObjcId view, const ChunkDisplay& display, ObjcId shadow, LocaleMode mode);
    bool refresh_selected_title(ObjcId view, ChunkDisplay& display, ObjcId shadow_options);
    void refresh_simple(ObjcId view, const SimpleDisplay& display, ObjcId shadow);
    bool is_kind(ObjcId object, ObjcClass cls) const {
        return object && cls && objc_send<ObjcBool>(api, object, "isKindOfClass:", {}, cls);
    }
    bool contains(ObjcId array, ObjcId object) const;
    bool stage_views(HookTransaction& transaction) noexcept;
};

namespace {

HookStateSlot<StoryRefreshHook::State> hook_state;

enum ViewHook : std::size_t {
    hook_story, hook_options, hook_content, hook_marker, hook_custom, hook_action, hook_remove_content,
    hook_options_array, hook_options_titles, hook_story_init, hook_story_json, hook_saved_chunk,
    hook_choice_index, hook_choice_event, hook_append, hook_simple, hook_map_name, hook_map_alternative,
    hook_process_result, hook_clear_chunk, hook_append_string, hook_append_custom, hook_evaluate_block,
    view_hook_count
};
std::array<OriginalImpSlot, view_hook_count> view_originals;
std::array<LocaleDeallocHook, view_hook_count> view_cleanup;
thread_local bool replaying{};
thread_local ObjcId replay_chunk_target{};
thread_local ObjcId replay_source_array{};

struct EvaluationScope {
    static inline thread_local EvaluationScope* current{};
    ObjcId chunk;
    EvaluationScope* previous = current;

    explicit EvaluationScope(ObjcId self) : chunk(self) { current = this; }
    ~EvaluationScope() { current = previous; }

    static bool contains(ObjcId self) {
        for (auto frame = current; frame; frame = frame->previous) {
            if (frame->chunk == self) return true;
        }
        return false;
    }
};

void process_result(ObjcId self, Selector command) {
    const EvaluationScope scope{self};
    typed_imp<VoidMethod>(view_originals[hook_process_result].wait())(self, command);
}

void mark_external_mutation(ObjcId self, ViewHook kind) {
    if (replaying || (kind != hook_clear_chunk && EvaluationScope::contains(self))) return;
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled) return;
    const auto call = state->gate.enter();
    if (!call.extension_enabled()) return;
    const std::lock_guard lock{state->knot_mutex};
    if (kind == hook_evaluate_block) {
        auto entry = detail::objc_ivar(state->api, self, state->chunk_entry_name);
        if (!entry) entry = objc_send(state->api, self, "entryStitchFullName");
        if (state->text(entry) != "start") return;
    }
    state->non_replayable_chunks.insert(self);
}

template<ViewHook kind, class... Args>
void mutate_chunk(ObjcId self, Selector command, Args... args) {
    using Fn = void (*)(ObjcId, Selector, Args...);
    const auto original = typed_imp<Fn>(view_originals[kind].wait());
    try {
        mark_external_mutation(self, kind);
    } catch (...) {
        // A failed observation must still let the game append its original content.
    }
    original(self, command, args...);
}

template<ViewHook kind>
void view_dealloc(ObjcId self, Selector command) noexcept {
    {
        const auto state = hook_state.acquire();
        if (state && state->views_enabled) {
            const std::lock_guard lock{state->knot_mutex};
            if constexpr (kind == hook_story) {
                if (state->active_story == self) state->forget_story();
            } else if constexpr (kind == hook_options) {
                if (state->options_view == self) {
                    state->options_view = state->options_chunk = nullptr;
                    state->title_options = false;
                }
            } else if constexpr (kind == hook_content) {
                auto removed = state->content_displays.extract(self);
                if (state->pending_choice.content_view == self) state->pending_choice = {};
                try { state->prune_entries(); } catch (...) {}
            } else if constexpr (kind == hook_simple) {
                auto removed = state->simple_displays.extract(self);
                try { state->prune_entries(); } catch (...) {}
            } else {
                std::erase(state->markers, self);
            }
        }
    }
    view_cleanup[kind].forward(self, command);
}

ObjcId story_turn(ObjcId self, Selector command, ObjcId stitch, int silent) {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, int);
    const auto original = typed_imp<Fn>(view_originals[hook_story].wait());
    const auto state = hook_state.acquire();
    if (silent || replaying || !state || !state->views_enabled) return original(self, command, stitch, silent);
    const auto call = state->gate.enter();
    if (!call.extension_enabled()) return original(self, command, stitch, silent);
    const auto history = objc_send(state->api, self, "state");
    auto snapshot = state->own(state->copy_context(objc_send(state->api, history, "currentLogicContext")));
    auto name = state->hold(objc_send(state->api, stitch, "fullName"));
    {
        const std::lock_guard lock{state->knot_mutex};
        state->track_story(self);
    }
    const auto chunk = original(self, command, stitch, silent);
    const std::lock_guard lock{state->knot_mutex};
    if (chunk && state->active_story == self) {
        state->latest_chunk = objc_send(state->api, objc_send(state->api, self, "state"), "latestChunk");
        state->chunk_entries.try_emplace(chunk, StoryRefreshHook::State::ChunkEntry{
            state->hold(chunk), std::move(name), std::move(snapshot)});
        state->prune_entries();
    }
    return chunk;
}

template<ViewHook kind>
ObjcId story_init(ObjcId self, Selector command, ObjcId name, ObjcId data) {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
    const auto original = typed_imp<Fn>(view_originals[kind].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, name, data);
    const auto call = state->gate.enter();
    const auto story = original(self, command, name, data);
    if (story && call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_story(story);
    }
    return story;
}

ObjcId saved_chunk(ObjcId self, Selector command, ObjcId dictionary, ObjcId context, ObjcId story) {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId, ObjcId);
    const auto original = typed_imp<Fn>(view_originals[hook_saved_chunk].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, dictionary, context, story);
    const auto call = state->gate.enter();
    const auto chunk = original(self, command, dictionary, context, story);
    if (chunk && story && call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_story(story);
    }
    return chunk;
}

template<ViewHook kind, class... Args>
void show_options(ObjcId self, Selector command, ObjcId input, Args... width) {
    using Fn = void (*)(ObjcId, Selector, ObjcId, Args...);
    const auto original = typed_imp<Fn>(view_originals[kind].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, input, width...);
    const auto call = state->gate.enter();
    original(self, command, input, width...);
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_options(self, kind == hook_options ? input : nullptr,
                             kind == hook_options_array ? input : nullptr, kind == hook_options_titles);
    }
}

void choice_event(ObjcId self, Selector command, int index) {
    using Fn = void (*)(ObjcId, Selector, int);
    const auto original = typed_imp<Fn>(view_originals[hook_choice_event].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, index);
    const auto call = state->gate.enter();
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->capture_choice(self, index, nullptr);
    }
    original(self, command, index);
}

void choice_transition(ObjcId self, Selector command, int index, ObjcId next, ObjcId extra) {
    using Fn = void (*)(ObjcId, Selector, int, ObjcId, ObjcId);
    const auto original = typed_imp<Fn>(view_originals[hook_choice_index].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, index, next, extra);
    const auto call = state->gate.enter();
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->capture_choice(self, index, next);
    }
    original(self, command, index, next, extra);
}

ObjcId show_content(ObjcId self, Selector command, ObjcId array, ObjcId reused) {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
    const auto original = typed_imp<Fn>(view_originals[hook_content].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, array, reused);
    const auto call = state->gate.enter();
    const auto views = original(self, command, array, reused);
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_content(self, array, views, reused);
    }
    return views;
}

void append_content(ObjcId self, Selector command, ObjcId text) {
    const auto original = typed_imp<ObjectSetter>(view_originals[hook_append].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, text);
    const auto call = state->gate.enter();
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_append(self, objc_send(state->api, self, "lastChunkView"), text);
    }
    original(self, command, text);
}

using SimpleInit = ObjcId (*)(ObjcId, Selector, SimpleFrame, ObjcId, ObjcId, int);

ObjcId simple_init(ObjcId self, Selector command, SimpleFrame frame, ObjcId chunk, ObjcId color, int options) {
    const auto original = typed_imp<SimpleInit>(view_originals[hook_simple].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, frame, chunk, color, options);
    const auto call = state->gate.enter();
    const auto view = original(self, command, frame, chunk, color, options);
    if (view && chunk && call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        if (const auto story = objc_send(state->api, chunk, "parent")) state->track_story(story);
        const auto history = objc_send(state->api, state->active_story, "state");
        ObjcId previous{};
        for (int i = objc_send<int>(state->api, history, "numberOfChunks") - 1; i > 0; --i) {
            if (objc_send(state->api, history, "chunkAtIndex:", {}, i) != chunk) continue;
            previous = objc_send(state->api, history, "chunkAtIndex:", {}, i - 1);
            break;
        }
        state->simple_displays.insert_or_assign(view, StoryRefreshHook::State::SimpleDisplay{
            chunk, previous, frame, state->hold(color), options});
    }
    return view;
}

template<ViewHook kind>
ObjcId map_location_title(ObjcId self, Selector command) {
    const auto original = typed_imp<NoArgObjectFn>(view_originals[kind].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command);
    const auto call = state->gate.enter();
    const auto title = original(self, command);
    if (!call.extension_enabled() || !title) return title;
    return localized_map_title(title, state->locale_state->mode());
}

struct ContentRange { std::uint32_t location, length; };

void remove_content(ObjcId self, Selector command, ContentRange range) {
    using Fn = void (*)(ObjcId, Selector, ContentRange);
    typed_imp<Fn>(view_originals[hook_remove_content].wait())(self, command, range);
    const auto state = hook_state.acquire();
    if (state && state->views_enabled && !replaying) {
        const std::lock_guard lock{state->knot_mutex};
        state->prune_content(self);
        state->prune_entries();
    }
}

void set_marker_title(ObjcId self, Selector command, ObjcId title) {
    typed_imp<ObjectSetter>(view_originals[hook_marker].wait())(self, command, title);
    const auto state = hook_state.acquire();
    if (state && state->views_enabled && !replaying) {
        const std::lock_guard lock{state->knot_mutex};
        auto& markers = state->markers;
        if (std::find(markers.begin(), markers.end(), self) == markers.end()) markers.push_back(self);
    }
}

template<ViewHook kind>
void evaluate_content(ObjcId self, Selector command, ObjcId chunk) {
    if (chunk && chunk == replay_chunk_target) {
        if constexpr (kind == hook_custom) {
            if (const auto state = hook_state.acquire()) {
                auto name = state->text(detail::objc_ivar(state->api, self, state->custom_class_name));
                if (name.empty()) name = state->text(objc_send(state->api, self, "customContentClassName"));
                const auto cls = name.empty() ? nullptr : state->api.objc_getClass(name.c_str());
                for (std::uint32_t i = 0, n = state->count(replay_source_array); i < n; ++i) {
                    if (state->is_kind(state->at(replay_source_array, i), cls)) {
                        objc_send<void>(state->api, chunk, "appendCustomContent:", {}, self);
                        break;
                    }
                }
            }
        }
        return;
    }
    typed_imp<ObjectSetter>(view_originals[kind].wait())(self, command, chunk);
}

}

bool StoryRefreshHook::State::stage_views(HookTransaction& transaction) noexcept {
    chunk_class = api.objc_getClass("INKStoryChunk");
    chunk_view_class = api.objc_getClass("ChunkView");
    string_class = api.objc_getClass("NSString");
    if (!chunk_class || !chunk_view_class || !string_class) return false;
    chunk_entry_name = detail::objc_ivar(api, chunk_class, "_entryStitchFullName");
    custom_class_name = detail::objc_ivar(api, api.objc_getClass("INKCustomContentElement"), "_customContentClassName");
    struct Binding {
        ViewHook kind;
        const char* type;
        const char* selector;
        const char* encoding;
        Imp hook;
        Imp cleanup{};
    };
    const Binding bindings[] = {
        {hook_story, "INKStory", "processNewChunkWithStitch:silently:", "@16@0:4@8i12",
            callback_imp(&story_turn), callback_imp(&view_dealloc<hook_story>)},
        {hook_options, "StoryOptionsView", "createOptionViewsForChunk:width:", "v16@0:4@8f12",
            callback_imp(&show_options<hook_options, float>), callback_imp(&view_dealloc<hook_options>)},
        {hook_content, "StoryContentView", "createContentViewsFromContentArray:reusingChunkView:", "@16@0:4@8@12",
            callback_imp(&show_content), callback_imp(&view_dealloc<hook_content>)},
        {hook_marker, "MapMarkerView", "setTitle:", "v12@0:4@8",
            callback_imp(&set_marker_title), callback_imp(&view_dealloc<hook_marker>)},
        {hook_custom, "INKCustomContentElement", "evaluateInChunk:", "v12@0:4@8", callback_imp(&evaluate_content<hook_custom>)},
        {hook_action, "INKActionContentElement", "evaluateInChunk:", "v12@0:4@8", callback_imp(&evaluate_content<hook_action>)},
    };
    const Binding optional[] = {
        {hook_clear_chunk, "INKStoryChunk", "removeAllContent", "v8@0:4",
            callback_imp<VoidMethod>(&mutate_chunk<hook_clear_chunk>)},
        {hook_options_array, "StoryOptionsView", "createOptionViews:width:", "v16@0:4@8f12",
            callback_imp(&show_options<hook_options_array, float>)},
        {hook_options_titles, "StoryOptionsView", "createOptionViewsWithTitles:", "v12@0:4@8", callback_imp(&show_options<hook_options_titles>)},
        {hook_story_init, "INKStory", "initFromStoryName:data:", "@16@0:4@8@12", callback_imp(&story_init<hook_story_init>)},
        {hook_story_json, "INKStory", "initFromStoryJson:data:", "@16@0:4@8@12", callback_imp(&story_init<hook_story_json>)},
        {hook_saved_chunk, "INKStoryChunk", "initFromDictionary:usingInitialContext:story:", "@20@0:4@8@12@16",
            callback_imp(&saved_chunk)},
        {hook_choice_index, "StoryView", "choiceTransitionWithOptionIndex:newChunkContent:extraViewCreation:",
            "v20@0:4i8@12@?16", callback_imp(&choice_transition)},
        {hook_choice_event, "StoryView", "storyOptionIndexWasChosen:", "v12@0:4i8", callback_imp(&choice_event)},
        {hook_append, "StoryContentView", "appendStringContent:", "v12@0:4@8", callback_imp(&append_content)},
        {hook_remove_content, "StoryContentView", "removeContentInRange:", "v16@0:4{_NSRange=II}8",
            callback_imp(&remove_content)},
        {hook_map_name, "MapLocation", "descriptiveName", "@8@0:4", callback_imp(&map_location_title<hook_map_name>)},
        {hook_map_alternative, "MapLocation", "alternativeDescription", "@8@0:4",
            callback_imp(&map_location_title<hook_map_alternative>)}
    };
    const auto stage_binding = [&](const Binding& binding) {
        const auto cls = api.objc_getClass(binding.type);
        if (!cls) return false;
        const auto method = api.class_getInstanceMethod(cls, api.sel_registerName(binding.selector));
        return method && encoding_equals(api.method_getTypeEncoding(method), binding.encoding) &&
            (!binding.cleanup || view_cleanup[binding.kind].stage(api, transaction, cls, binding.cleanup)) &&
            transaction.stage(method, binding.encoding, binding.hook, view_originals[binding.kind]);
    };
    for (const auto& binding : bindings) if (!stage_binding(binding)) return false;

    for (const auto& binding : optional) {
        const auto checkpoint = transaction.checkpoint();
        if (!stage_binding(binding) && !transaction.rollback_to(checkpoint)) return false;
    }

    // These calls also happen during ordinary story evaluation.
    const auto process_checkpoint = transaction.checkpoint();
    if (stage_binding({hook_process_result, "INKStoryChunk", "processResult", "v8@0:4", callback_imp(&process_result)})) {
        using AppendStringFn = void (*)(ObjcId, Selector, ObjcId, int);
        const Binding mutations[] = {
            {hook_append_string, "INKStoryChunk", "appendString:asNewContentObject:", "v16@0:4@8i12",
                callback_imp<AppendStringFn>(&mutate_chunk<hook_append_string>)},
            {hook_append_custom, "INKStoryChunk", "appendCustomContent:", "v12@0:4@8",
                callback_imp<ObjectSetter>(&mutate_chunk<hook_append_custom>)},
            {hook_evaluate_block, "INKStoryChunk", "evaluateBuildingBlock:", "v12@0:4@8",
                callback_imp<ObjectSetter>(&mutate_chunk<hook_evaluate_block>)}
        };
        for (const auto& binding : mutations) {
            const auto checkpoint = transaction.checkpoint();
            if (!stage_binding(binding) && !transaction.rollback_to(checkpoint)) return false;
        }
    } else if (!transaction.rollback_to(process_checkpoint)) return false;

    const auto simple_class = api.objc_getClass("SimpleChunkView");
    simple_option_class = api.objc_getClass("SimpleOptionButton");
    simple_label = detail::objc_ivar(api, simple_class, "_contentLabel");
    simple_options = detail::objc_ivar(api, simple_class, "_options");
    simple_option_path = detail::objc_ivar(api, simple_option_class, "_linkPath");
    simple_option_label = detail::objc_ivar(api, simple_option_class, "_label");
    if (simple_label && simple_options && simple_option_path && simple_option_label) {
        const auto checkpoint = transaction.checkpoint();
        if (!stage_binding({hook_simple, "SimpleChunkView", "initWithFrame:forChunk:textColor:useOutOfMetaphorOptions:",
              "@36@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32", callback_imp(&simple_init),
              callback_imp(&view_dealloc<hook_simple>)}) && !transaction.rollback_to(checkpoint)) return false;
    }
    return true;
}

bool StoryRefreshHook::State::contains(ObjcId array, ObjcId object) const {
    if (!object) return false;
    for (std::uint32_t i = 0, n = count(array); i < n; ++i) {
        if (at(array, i) == object) return true;
    }
    return false;
}

void StoryRefreshHook::State::forget_story() noexcept {
    active_story = options_view = options_chunk = latest_chunk = nullptr;
    title_options = false;
    pending_choice = {};
    for (auto& [view, displays] : content_displays)
        std::erase_if(displays, [](const ChunkDisplay& display) { return display.chunk != nullptr; });
    chunk_entries.clear();
    non_replayable_chunks.clear();
    simple_displays.clear();
}

void StoryRefreshHook::State::track_story(ObjcId story) {
    if (active_story == story) return;
    forget_story();
    active_story = story;
}

void StoryRefreshHook::State::track_options(ObjcId view, ObjcId chunk, ObjcId options, bool titles) {
    if (const auto story = objc_send(api, chunk, "parent")) track_story(story);
    const auto latest = objc_send(api, objc_send(api, active_story, "state"), "latestChunk");
    const auto parent = objc_send(api, view, "superview");
    const auto content = objc_send(api, parent, "storyContentView");
    const bool belongs = content && objc_send(api, parent, "storyOptionsView") == view;
    if (titles || (latest && (chunk ? chunk == latest : (options && objc_send(api, latest, "options") == options) || belongs))) {
        latest_chunk = latest;
        options_view = view;
        options_chunk = titles ? nullptr : latest;
        title_options = titles;
    } else if (options_view == view) {
        options_view = options_chunk = nullptr;
        title_options = false;
    }
}

void StoryRefreshHook::State::capture_choice(ObjcId view, int index, ObjcId next) {
    if (!active_story || index < 0) return;
    const auto content = objc_send(api, view, "storyContentView");
    const auto state = objc_send(api, active_story, "state");
    auto previous = objc_send(api, state, "latestChunk");
    if (next) {
        for (int i = objc_send<int>(api, state, "numberOfChunks"); i > 0;) {
            --i;
            if (objc_send(api, state, "chunkAtIndex:", {}, i) != next) continue;
            if (i > 0) previous = objc_send(api, state, "chunkAtIndex:", {}, i - 1);
            break;
        }
        if (previous == next) return;
        if (pending_choice.previous == previous && (!pending_choice.content_view || pending_choice.content_view == content)) {
            pending_choice.next = next;
            return;
        }
    } else if (title_options && objc_send(api, view, "storyOptionsView") == options_view) {
        return;
    }
    const auto options = objc_send(api, previous, "options");
    if (static_cast<std::uint32_t>(index) >= count(options)) return;
    auto option = objc_send(api, previous, "optionAtIndex:", {}, index);
    if (!option) option = at(options, static_cast<std::uint32_t>(index));
    auto path = text(objc_send(api, option, "linkPath"));
    if (!path.empty()) pending_choice = {previous, next, content, std::move(path), text(objc_send(api, option, "title"))};
}

void StoryRefreshHook::State::bind_display(ChunkDisplay& display, ObjcId chunk, ObjcId previous) {
    display.chunk = chunk;
    display.previous_chunk = previous;
}

void StoryRefreshHook::State::track_content(ObjcId view, ObjcId array, ObjcId views, ObjcId reused) {
    if (!array || (!views && !reused)) return;
    ChunkDisplay display;
    display.content_array = hold(array);
    if (!display.content_array) return;
    display.reused_view = reused;
    display.selected_title = text(objc_send(api, reused, "title"));
    std::uint32_t cursor = 0;
    const auto length = count(array);
    for (std::uint32_t i = 0, n = count(views); i < n; ++i) {
        const auto child = at(views, i);
        if (!child) continue;
        display.visible_views.push_back(child);
        if (!is_kind(child, chunk_view_class)) continue;
        while (cursor < length) {
            const auto markup = at(array, cursor++);
            if (!is_kind(markup, string_class)) continue;
            display.text_views.push_back({hold(child), text(markup), {}});
            break;
        }
    }

    const auto state = objc_send(api, active_story, "state");
    const auto end = objc_send<int>(api, state, "numberOfChunks");
    for (int i = end; i > 0;) {
        --i;
        const auto chunk = objc_send(api, state, "chunkAtIndex:", {}, i);
        if (objc_send(api, chunk, "evaluatedContentObjects") != array) continue;
        bind_display(display, chunk, i > 0 ? objc_send(api, state, "chunkAtIndex:", {}, i - 1) : nullptr);
        break;
    }

    auto& displays = content_displays[view];
    if (!display.chunk && end > 0 && pending_choice.next && reused) {
        const auto latest = objc_send(api, state, "latestChunk");
        const auto source = objc_send(api, latest, "evaluatedContentObjects");
        // A choice transition can pass a shallow copy of the story array.
        if (latest == pending_choice.next && !is_non_replayable_chunk(latest) &&
            pending_choice.content_view == view && length && length == count(source)) {
            std::uint32_t i = 0;
            while (i < length && at(array, i) == at(source, i)) ++i;
            if (i == length) bind_display(display, latest, end > 1 ? objc_send(api, state, "chunkAtIndex:", {}, end - 2) : nullptr);
        }
    }
    if (pending_choice.previous && (!pending_choice.content_view || pending_choice.content_view == view) &&
        ((pending_choice.next && pending_choice.next == display.chunk) ||
         (!pending_choice.next && pending_choice.previous == display.previous_chunk))) {
        display.selected_path = std::move(pending_choice.path);
        display.selected_title = std::move(pending_choice.title);
        pending_choice = {};
    }
    // When the game reuses a view, only its new display may update its body.
    for (auto& existing : displays) {
        for (auto& slot : existing.text_views) {
            if (slot.view && (slot.view.get() == reused || contains(views, slot.view.get()))) slot = {};
        }
        std::erase_if(existing.visible_views, [&](ObjcId child) {
            return child == reused || std::find(display.visible_views.begin(), display.visible_views.end(), child) != display.visible_views.end();
        });
        if (reused && (existing.reused_view == reused || contains(views, existing.reused_view))) existing.reused_view = nullptr;
    }
    displays.push_back(std::move(display));
    prune_entries();
}

void StoryRefreshHook::State::track_append(ObjcId view, ObjcId chunk_view, ObjcId fragment) {
    if (!chunk_view || !fragment) return;
    const auto found = content_displays.find(view);
    if (found == content_displays.end()) return;
    for (auto& display : found->second) {
        for (auto& slot : display.text_views) {
            if (slot.view.get() != chunk_view) continue;
            if (auto pin = hold(fragment)) slot.appended.push_back(std::move(pin));
            return;
        }
    }
}

void StoryRefreshHook::State::prune_content(ObjcId view) {
    const auto found = content_displays.find(view);
    if (found == content_displays.end()) return;
    const auto live = objc_send(api, view, "contentViews");
    auto& displays = found->second;
    std::erase_if(displays, [&](ChunkDisplay& display) {
        std::erase_if(display.visible_views, [&](ObjcId child) { return !contains(live, child); });
        for (auto& slot : display.text_views) {
            if (slot.view && !contains(live, slot.view.get())) slot = {};
        }
        if (!contains(live, display.reused_view)) display.reused_view = nullptr;
        return display.visible_views.empty() && !display.reused_view;
    });
    if (displays.empty()) content_displays.erase(found);
}

void StoryRefreshHook::State::prune_entries() {
    if (chunk_entries.empty() && non_replayable_chunks.empty()) return;
    std::unordered_set<ObjcId> retained;
    retained.insert(latest_chunk);
    if (pending_choice.previous) retained.insert(pending_choice.previous);
    for (const auto& [view, display] : simple_displays) {
        retained.insert(display.chunk);
        if (display.previous) retained.insert(display.previous);
    }
    for (const auto& [view, displays] : content_displays) {
        for (const auto& display : displays) {
            if (display.chunk) retained.insert(display.chunk);
            if (display.previous_chunk) retained.insert(display.previous_chunk);
        }
    }
    std::erase_if(chunk_entries, [&](const auto& entry) { return !retained.contains(entry.first); });
    if (non_replayable_chunks.empty()) return;
    const auto state = objc_send(api, active_story, "state");
    for (int i = 0, n = objc_send<int>(api, state, "numberOfChunks"); i < n; ++i) {
        const auto chunk = objc_send(api, state, "chunkAtIndex:", {}, i);
        if (non_replayable_chunks.contains(chunk)) retained.insert(chunk);
    }
    std::erase_if(non_replayable_chunks, [&](ObjcId chunk) { return !retained.contains(chunk); });
}

void StoryRefreshHook::State::load_map_titles() {
    const auto item = routes.find_item("map.json");
    const auto route = routes.container_for_item(item);
    if (route.empty() || route == map_route) return;
    const auto [en, zh] = routes.json_pair(item, route, "map");
    const auto source = member(en, "locations");
    const auto target = member(zh, "locations");
    if (!source || !target) return;
    std::vector<std::pair<std::string, std::string>> titles;
    const auto keys = objc_send(api, source, "allKeys");
    for (std::uint32_t i = 0, n = count(keys); i < n; ++i) {
        const auto key = at(keys, i);
        const auto left = objc_send(api, source, "objectForKey:", {}, key);
        const auto right = objc_send(api, target, "objectForKey:", {}, key);
        for (const auto field : {"descriptiveName", "ancientDescriptiveName"}) {
            auto english = text(member(left, field));
            auto chinese = text(member(right, field));
            if (!english.empty() && !chinese.empty() && english != chinese)
                titles.emplace_back(std::move(english), std::move(chinese));
        }
    }
    map_titles = std::move(titles);
    map_route = route;
}

ObjcId StoryRefreshHook::State::map_title(ObjcId title, LocaleMode mode) {
    const auto value = text(title);
    if (value.empty()) return title;
    load_map_titles();
    for (const auto& [en, zh] : map_titles) {
        if (value != en && value != zh) continue;
        // A waypoint may already be in the requested language when passed to a rewind prompt.
        remember_ui_pair(en, zh);
        const auto& target = mode == LocaleMode::zh ? zh : en;
        if (value == target) return title;
        if (const auto translated = objects.string_with_utf8(target.c_str())) return translated;
        break;
    }
    return title;
}

ObjcId localized_map_title(ObjcId title, LocaleMode mode) noexcept {
    const auto state = hook_state.acquire();
    if (state && state->views_enabled) {
        try {
            const std::lock_guard lock{state->knot_mutex};
            return state->map_title(title, mode);
        } catch (...) {}
    }
    return title;
}

OwnedObject StoryRefreshHook::State::replay_chunk(ObjcId chunk, ObjcId context, ObjcId before) {
    ObjcId name{};
    if (const auto entry = chunk_entries.find(chunk); entry != chunk_entries.end()) {
        name = entry->second.name.get();
        if (entry->second.context) context = entry->second.context.get();
    }
    if (!name) name = detail::objc_ivar(api, chunk, chunk_entry_name);
    if (!name) name = objc_send(api, objc_send(api, chunk, "entryStitch"), "fullName");
    if (!name || !context) return {};
    const auto logic = own(copy_context(context));
    if (!logic || logic.get() == context) return {};
    const auto allocated = objects.alloc(chunk_class);
    if (!allocated) return {};
    auto shadow = own(objc_send(api, allocated, "initWithStitchName:inLogicContext:parent:", {}, name, logic.get(), active_story));
    if (shadow) {
        struct RestoreTarget {
            ObjcId previous = replay_chunk_target;
            ObjcId source = replay_source_array;
            ~RestoreTarget() { replay_chunk_target = previous; replay_source_array = source; }
        } restore;
        replay_chunk_target = shadow.get();
        replay_source_array = before;
        objc_send<void>(api, shadow.get(), "setSilent:", {}, 1);
        objc_send<void>(api, shadow.get(), "processResult");
    }
    return shadow;
}

void StoryRefreshHook::State::layout_text(ObjcId label) const {
    objc_send<void>(api, label, "setNeedsTextLayout");
    objc_send<void>(api, label, "setNeedsLayout");
}

void StoryRefreshHook::State::layout_chunk(ObjcId view) const {
    layout_text(objc_send(api, view, "contentView"));
    layout_text(objc_send(api, view, "titleView"));
    objc_send<void>(api, view, "setNeedsLayout");
    objc_send<void>(api, view, "sizeToFit");
    objc_send<void>(api, view, "layoutSubviews");
}

bool StoryRefreshHook::State::is_non_replayable_chunk(ObjcId chunk, bool* combat) const {
    const auto data = objc_send(api, chunk, "extraData");
    const auto enabled = [&](const char* key) {
        if (!data) return false;
        const auto flag = member(data, key);
        return objc_send<int>(api, flag, "boolValue") != 0;
    };
    const bool combat_only = enabled("isCombatOnlyChunk");
    if (combat) *combat = combat_only;
    return combat_only || non_replayable_chunks.contains(chunk) || enabled("isDiceScratchChunk");
}

void StoryRefreshHook::State::recover_combat_pairs(ObjcId chunk, LocaleMode mode) {
    const auto battle = member(objc_send(api, chunk, "extraData"), "combat");
    const auto ref = text(member(member(battle, "enemyData"), "ref"));
    if (ref.empty() || ref.find_first_of("/\\") != ref.npos) return;
    const auto array = objc_send(api, chunk, "evaluatedContentObjects");
    const bool to_english = mode == LocaleMode::en;
    const auto path = "FightScenes/" + ref + ".json";
    const SavedReport* report{};
    for (std::uint32_t i = 0, n = count(array); i < n; ++i) {
        const auto value = at(array, i);
        if (!is_kind(value, string_class) || localized_ui_title(value, mode) != value) continue;
        auto input = text(value);
        if (input.empty() || input.size() > 16384) continue;
        const auto other = to_english ? LocaleMode::zh : LocaleMode::en;
        if (localized_ui_title(value, other) != value) continue;
        if (!report) {
            const auto item = routes.find_item(path.c_str());
            if (!item) return;
            const auto scene = std::string(routes.container_for_item(item)) + "/" + path;
            if (const auto found = reports.find(scene); found != reports.end()) {
                report = &found->second;
            } else {
                const auto read = [&](LocaleMode language) -> std::optional<FightNode> {
                    LocaleState::ScopedThreadMode scope{language};
                    const auto data = objc_send(api, item, "data");
                    const auto bytes = objc_send<const char*>(api, data, "bytes");
                    const auto length = objc_send<std::uint32_t>(api, data, "length");
                    if (!bytes || !length || length > 4 * 1024 * 1024) return {};
                    std::wstring error;
                    return native_json::parse_json({bytes, length}, error);
                };
                const auto en = read(LocaleMode::en);
                const auto zh = read(LocaleMode::zh);
                if (!en || !zh || !en->member("name") || !zh->member("name")) return;
                report = &reports.try_emplace(scene, *en, *zh, ref).first->second;
            }
        }
        const auto key = report_key(input);
        SavedReport::Part ending;
        // classifyWin: appends a UI format after the scene text, including legacy saves.
        const auto suffix = key.rfind("<br><i>");
        if (suffix != std::string::npos && key.ends_with("</i>")) {
            const auto tag = input.rfind("<i>");
            if (tag == input.npos || tag < 4) continue;
            auto message = input.substr(tag + 3, input.size() - tag - 7);
            const auto divider = to_english ? std::string_view{"。"} : std::string_view{". "};
            const auto end = message.find(divider);
            if (end == message.npos) continue;
            auto loss = message.substr(0, end);
            const auto rating = message.substr(end + divider.size());
            const auto translated = text(localized_ui_title(objects.string_with_utf8(rating.c_str()), mode));
            if (translated.empty() || translated == rating) continue;
            const auto zero = loss == "损失了否点体力" || loss == "未损失体力" || loss == "No stamina lost";
            if (!zero) {
                const auto first = loss.find_first_of("0123456789");
                if (first == loss.npos) continue;
                const auto number = loss.substr(first, loss.find_first_not_of("0123456789", first) - first);
                if (loss != (to_english ? "损失了" + number + "点体力" : number + " stamina lost")) continue;
                loss = to_english ? number + " stamina lost" : "损失了" + number + "点体力";
            } else {
                loss = to_english ? "No stamina lost" : "未损失体力";
            }
            ending = {key.substr(suffix), "<br><i>" + loss + (to_english ? ". " : "。") + translated + "</i>"};
        }
        const auto output = report->render(key, to_english, ending);
        if (output.empty() || report_key(output) == key) continue;
        const auto contains_han = [](std::string_view text) {
            return std::any_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0xe4 && c <= 0xe9; });
        };
        if (contains_han(input) != to_english || contains_han(output) == to_english) continue;
        if (to_english) {
            remember_ui_pair(output, input);
            constexpr std::string_view legacy = "损失了否点体力。";
            if (const auto at_loss = input.rfind(legacy); at_loss != input.npos) {
                input.replace(at_loss, legacy.size(), "未损失体力。");
                remember_ui_pair(output, input);
            }
        } else {
            remember_ui_pair(input, output);
        }
    }
}

void StoryRefreshHook::State::localize_chunk_array(ObjcId chunk, LocaleMode mode) const {
    const auto array = objc_send(api, chunk, "evaluatedContentObjects");
    const auto selector = api.sel_registerName("replaceObjectAtIndex:withObject:");
    using Replace = void (*)(ObjcId, Selector, std::uint32_t, ObjcId);
    const auto replace = typed_imp<Replace>(implementation(array, selector, "v16@0:4I8@12"));
    if (!replace) return;
    for (std::uint32_t i = 0, n = count(array); i < n; ++i) {
        const auto value = at(array, i);
        if (!is_kind(value, string_class)) continue;
        const auto next = localized_ui_title(value, mode);
        if (next && next != value && !text(next).empty()) replace(array, selector, i, next);
    }
}

ObjcId StoryRefreshHook::State::localized_markup(const ContentSlot& slot, LocaleMode mode) const {
    const auto initial = objects.string_with_utf8(slot.initial_markup.c_str());
    if (!initial) return nullptr;
    const auto other = mode == LocaleMode::en ? LocaleMode::zh : LocaleMode::en;
    bool matched = false;
    const auto translate = [&](ObjcId part) {
        const auto target = localized_ui_title(part, mode);
        if (target && target != part) {
            matched = true;
            return target;
        }
        const auto counterpart = localized_ui_title(part, other);
        if (!counterpart || counterpart == part) return part;
        matched = true;
        return localized_ui_title(counterpart, mode);
    };
    const auto first = translate(initial);
    if (slot.appended.empty()) return matched ? first : nullptr;
    auto combined = text(first);
    for (const auto& fragment : slot.appended) combined += text(translate(fragment.get()));
    return matched ? objects.string_with_utf8(combined.c_str()) : nullptr;
}

bool StoryRefreshHook::State::refresh_content(ObjcId view, const ChunkDisplay& display, ObjcId shadow, LocaleMode mode) {
    if (display.text_views.empty()) return false;

    std::vector<ObjcId> after_strings;
    if (shadow) {
        const auto after = objc_send(api, shadow, "evaluatedContentObjects");
        for (std::uint32_t i = 0, n = count(after); i < n; ++i) {
            const auto item = at(after, i);
            if (!is_kind(item, string_class)) continue;
            if (text(item).find_first_not_of(" \t\r\n\v\f") == std::string::npos) return false;
            after_strings.push_back(item);
        }
        if (after_strings.size() < display.text_views.size()) return false;
    }
    const auto parser = reinterpret_cast<ObjcId>(api.objc_getClass("INKMarkupParser"));
    const auto font = objc_send(api, objc_send(api, view, "skin"), "fontSet");
    const auto styles = objc_send(api, view, "extraTextStyles");
    const auto content_selector = api.sel_registerName("setContent:");
    bool updated = false;
    for (std::size_t i = 0; i < display.text_views.size(); ++i) {
        const auto& slot = display.text_views[i];
        const auto chunk_view = slot.view.get();
        if (!contains(objc_send(api, view, "contentViews"), chunk_view)) continue;
        ObjcId next{};
        if (!shadow) {
            next = localized_markup(slot, mode);
            if (text(next).empty()) continue;
        } else if ((i + 1 == display.text_views.size() && i + 1 < after_strings.size()) || !slot.appended.empty()) {
            auto combined = text(after_strings[i]);
            if (i + 1 == display.text_views.size()) {
                for (std::size_t j = i + 1; j < after_strings.size(); ++j) {
                    combined += "<br><br>";
                    combined += text(after_strings[j]);
                }
            }
            for (const auto& fragment : slot.appended) combined += text(localized_ui_title(fragment.get(), mode));
            next = objects.string_with_utf8(combined.c_str());
        } else {
            next = after_strings[i];
        }
        if (!next) continue;
        const auto styled = objc_send(api, parser, "attributedStringFromMarkedUpString:withFont:customStyles:options:",
                                      {}, next, font, styles, 0u);
        if (!styled) continue;
        if (const auto set_content = implementation(chunk_view, content_selector)) {
            typed_imp<ObjectSetter>(set_content)(chunk_view, content_selector, styled);
        } else {
            const auto label = objc_send(api, chunk_view, "contentView");
            const auto attributed = api.sel_registerName("setAttributedText:");
            const auto set_text = implementation(label, attributed);
            if (!set_text) continue;
            typed_imp<ObjectSetter>(set_text)(label, attributed, styled);
        }
        layout_chunk(chunk_view);
        updated = true;
    }
    return updated;
}

bool StoryRefreshHook::State::refresh_selected_title(ObjcId view, ChunkDisplay& display, ObjcId shadow_options) {
    const auto reused = display.reused_view;
    if (!contains(objc_send(api, view, "contentViews"), reused)) return false;
    const auto live_options = objc_send(api, display.previous_chunk, "options");
    const auto matches_title = [&](ObjcId option) {
        const auto title = text(objc_send(api, option, "title"));
        return !title.empty() && (title == display.selected_title || title == display.alternate_title);
    };
    auto path = display.selected_path;
    if (path.empty()) {
        for (const auto options : {live_options, shadow_options}) {
            for (std::uint32_t i = 0, n = count(options); i < n; ++i) {
                const auto option = at(options, i);
                if (!matches_title(option)) continue;
                const auto candidate = text(objc_send(api, option, "linkPath"));
                if (candidate.empty()) continue;
                if (!path.empty() && path != candidate) return false;
                path = candidate;
            }
        }
    }
    if (path.empty()) return false;
    ObjcId matched{};
    for (std::uint32_t i = 0, n = count(shadow_options); i < n; ++i) {
        const auto option = at(shadow_options, i);
        if (text(objc_send(api, option, "linkPath")) != path) continue;
        const auto title = objc_send(api, option, "title");
        if (matches_title(option)) { matched = title; break; }
        if (i < count(live_options)) {
            const auto live = at(live_options, i);
            if (text(objc_send(api, live, "linkPath")) == path && matches_title(live)) { matched = title; break; }
        }
        if (!matched) matched = title;
    }
    if (!matched) return false;
    const auto pin = hold(reused);
    if (!pin) return false;
    display.selected_path = std::move(path);
    display.alternate_title = text(matched);
    objc_send<void>(api, reused, "setTitle:", {}, matched);
    layout_chunk(reused);
    return true;
}

void StoryRefreshHook::State::refresh_simple(ObjcId view, const SimpleDisplay& display, ObjcId shadow) {
    const auto selector = api.sel_registerName("initWithFrame:forChunk:textColor:useOutOfMetaphorOptions:");
    const auto allocated = objects.alloc(api.object_getClass(view));
    const auto init = implementation(allocated, selector);
    if (!init) { objects.release(allocated); return; }
    const auto next = own(typed_imp<SimpleInit>(init)(allocated, selector, display.frame, shadow,
                                                      display.color.get(), display.out_of_metaphor));
    if (!next) return;
    const auto label = detail::objc_ivar(api, view, simple_label);
    if (const auto source_label = detail::objc_ivar(api, next.get(), simple_label)) {
        objc_send<void>(api, label, "setAttributedText:", {}, objc_send(api, source_label, "attributedText"));
        layout_text(label);
    }
    const auto options = detail::objc_ivar(api, view, simple_options);
    const auto shadow_options = detail::objc_ivar(api, next.get(), simple_options);
    std::vector<bool> used(count(shadow_options));
    for (std::uint32_t i = 0, n = count(options); i < n; ++i) {
        const auto button = at(options, i);
        if (!is_kind(button, simple_option_class)) continue;
        const auto path = text(detail::objc_ivar(api, button, simple_option_path));
        if (path.empty()) continue;
        for (std::uint32_t j = 0; j < used.size(); ++j) {
            if (used[j]) continue;
            const auto candidate = at(shadow_options, j);
            if (!is_kind(candidate, simple_option_class)) continue;
            if (text(detail::objc_ivar(api, candidate, simple_option_path)) != path) continue;
            const auto option_label = detail::objc_ivar(api, button, simple_option_label);
            const auto source_label = detail::objc_ivar(api, candidate, simple_option_label);
            if (const auto rich = objc_send(api, source_label, "attributedText")) {
                objc_send<void>(api, option_label, "setAttributedText:", {}, rich);
            } else if (const auto title = objc_send(api, source_label, "text")) {
                objc_send<void>(api, option_label, "setText:", {}, title);
            }
            layout_text(option_label);
            objc_send<void>(api, option_label, "sizeToFit");
            objc_send<void>(api, button, "setNeedsLayout");
            objc_send<void>(api, button, "sizeToFit");
            objc_send<void>(api, button, "layoutSubviews");
            used[j] = true;
            break;
        }
    }
    objc_send<void>(api, view, "setNeedsLayout");
    objc_send<void>(api, view, "sizeToFit");
    objc_send<void>(api, view, "layoutSubviews");
}

void StoryRefreshHook::State::refresh_views(LocaleMode mode, bool has_roots) {
    const ReentrancyGuard guard{replaying};
    struct Choice {
        std::string path, previous;
        OwnedObject title;
    };
    std::vector<Choice> choices;
    const auto story = hold(active_story);
    const auto state = objc_send(api, story.get(), "state");
    const auto latest = objc_send(api, state, "latestChunk");
    const auto pinned_options = hold(options_view);
    auto updated_options = own(nullptr);
    std::vector<OwnedObject> changed_content;
    const auto option_at = [&](ObjcId view, ObjcId buttons, std::uint32_t i) {
        const auto option = objc_send(api, view, "optionViewAtIndex:", {}, static_cast<int>(i));
        return option ? option : at(buttons, i);
    };
    const auto layout_option = [&](ObjcId option) {
        // The centered title needs the full width assigned by ChunkView.
        layout_text(objc_send(api, option, "titleView"));
        objc_send<void>(api, option, "setNeedsLayout");
        objc_send<void>(api, option, "sizeToFit");
    };
    if (title_options && pinned_options) {
        const auto buttons = objc_send(api, pinned_options.get(), "optionViews");
        for (std::uint32_t i = 0, n = count(buttons); i < n; ++i) {
            const auto button = option_at(pinned_options.get(), buttons, i);
            const auto title = objc_send(api, button, "title");
            const auto next = localized_ui_title(title, mode);
            if (!next || next == title) continue;
            objc_send<void>(api, pinned_options.get(), "setOptionTitleAtIndex:to:", {}, static_cast<int>(i), next);
            layout_option(button);
            updated_options = hold(pinned_options.get());
        }
    }
    if ((has_roots && state) || !content_displays.empty()) {
        std::vector<OwnedObject> views;
        views.reserve(content_displays.size());
        for (const auto& [view, displays] : content_displays) {
            auto pin = hold(view);
            if (pin) views.push_back(std::move(pin));
        }
        for (const auto& view : views) prune_content(view.get());
        auto current_options_view = pinned_options.get();
        if (!title_options && (!current_options_view || options_chunk != latest)) {
            for (const auto& view : views) {
                const auto parent = objc_send(api, view.get(), "superview");
                if (objc_send(api, parent, "storyContentView") != view.get()) continue;
                if (const auto recovered = objc_send(api, parent, "storyOptionsView")) {
                    current_options_view = recovered;
                    break;
                }
            }
        }
        const auto live_options_view = hold(current_options_view);

        std::vector<ObjcId> history;
        std::vector<bool> skip_replay;
        std::unordered_map<ObjcId, std::size_t> by_array;
        std::unordered_map<ObjcId, std::size_t> by_chunk;
        for (int i = 0, n = objc_send<int>(api, state, "numberOfChunks"); i < n; ++i) {
            const auto chunk = objc_send(api, state, "chunkAtIndex:", {}, i);
            const auto array = objc_send(api, chunk, "evaluatedContentObjects");
            // Live turns can use temporary one-element arrays. Resolve their pairs
            // before refreshing any view, including those without a history binding.
            bool combat{};
            skip_replay.push_back(is_non_replayable_chunk(chunk, &combat));
            if (combat) {
                recover_combat_pairs(chunk, mode);
                localize_chunk_array(chunk, mode);
            }
            if (array) by_array.emplace(array, history.size());
            by_chunk.emplace(chunk, history.size());
            history.push_back(chunk);
        }

        struct DisplayRef { std::size_t view; ChunkDisplay* display; };
        std::vector<std::vector<DisplayRef>> displayed(history.size());
        std::vector<bool> changed(views.size());
        for (std::size_t i = 0; i < views.size(); ++i) {
            const auto found = content_displays.find(views[i].get());
            if (found == content_displays.end()) continue;
            for (auto& display : found->second) {
                const auto array = by_array.find(display.content_array.get());
                const auto bound = by_chunk.find(display.chunk);
                if (array == by_array.end() && bound == by_chunk.end()) {
                    if (refresh_content(views[i].get(), display, nullptr, mode)) changed[i] = true;
                    continue;
                }
                const auto j = array != by_array.end() ? array->second : bound->second;
                const auto chunk = history[j];
                const auto previous = j ? history[j - 1] : nullptr;
                if (display.chunk != chunk || display.previous_chunk != previous) bind_display(display, chunk, previous);
                displayed[j].push_back({i, &display});
            }
        }
        prune_entries();

        struct SimpleRef { OwnedObject view; const SimpleDisplay* display; };
        std::vector<std::vector<SimpleRef>> simple(history.size());
        for (const auto& [view, display] : simple_displays) {
            const auto index = by_chunk.find(display.chunk);
            if (index != by_chunk.end()) {
                if (auto pin = hold(view)) simple[index->second].push_back({std::move(pin), &display});
            }
        }
        auto previous_shadow = own(nullptr);
        for (std::size_t i = 0; i < history.size(); ++i) {
            const auto chunk = history[i];
            if (!chunk) { previous_shadow.reset(); continue; }
            if (skip_replay[i]) {
                previous_shadow.reset();
                for (const auto& ref : displayed[i]) {
                    if (refresh_content(views[ref.view].get(), *ref.display, nullptr, mode)) changed[ref.view] = true;
                }
                continue;
            }
            if (!has_roots) continue;
            for (const auto& ref : displayed[i]) {
                if (refresh_selected_title(views[ref.view].get(), *ref.display,
                                           objc_send(api, previous_shadow.get(), "options"))) changed[ref.view] = true;
            }
            const bool selected_next = i + 1 < history.size() &&
                std::any_of(displayed[i + 1].begin(), displayed[i + 1].end(), [](const DisplayRef& ref) {
                    return ref.display->reused_view && (!ref.display->selected_title.empty() || !ref.display->selected_path.empty());
                });
            previous_shadow.reset();
            if (chunk != latest && displayed[i].empty() && simple[i].empty() && !selected_next) continue;
            const auto context = i == 0 ? objc_send(api, state, "initialLogicContext") : objc_send(api, history[i - 1], "logicContext");
            const auto before = objc_send(api, chunk, "evaluatedContentObjects");
            auto shadow = replay_chunk(chunk, context, before);
            if (!shadow) continue;
            for (const auto& ref : displayed[i]) {
                if (refresh_content(views[ref.view].get(), *ref.display, shadow.get(), mode)) changed[ref.view] = true;
            }
            for (const auto& ref : simple[i]) refresh_simple(ref.view.get(), *ref.display, shadow.get());
            previous_shadow = std::move(shadow);
        }

        if (!title_options && latest && !history.empty() && history.back() == latest && previous_shadow) {
            const auto option_view = live_options_view.get();
            const auto current = objc_send(api, latest, "options");
            const auto other = objc_send(api, previous_shadow.get(), "options");
            const auto count_other = count(other);
            std::vector<bool> used(count_other);
            const auto buttons = objc_send(api, option_view, "optionViews");
            const auto visible = count(buttons);
            const bool bound = option_view == options_view && options_chunk == latest;
            for (std::uint32_t i = 0, n = count(current); i < n; ++i) {
                const auto option = at(current, i);
                const auto path = text(objc_send(api, option, "linkPath"));
                if (path.empty()) continue;
                for (std::uint32_t j = 0; j < count_other; ++j) {
                    if (used[j]) continue;
                    const auto candidate = at(other, j);
                    if (text(objc_send(api, candidate, "linkPath")) != path) continue;
                    const auto title = objc_send(api, candidate, "title");
                    if (!title) continue;
                    used[j] = true;
                    const auto previous = text(objc_send(api, option, "title"));
                    choices.push_back({path, previous, hold(title)});
                    const auto button = i < visible ? option_at(option_view, buttons, i) : nullptr;
                    if (button && (bound || text(objc_send(api, button, "title")) == previous)) {
                        objc_send<void>(api, option, "setTitle:", {}, title);
                        objc_send<void>(api, option_view, "setOptionTitleAtIndex:to:", {}, static_cast<int>(i), title);
                        layout_option(button);
                        if (!updated_options) updated_options = hold(option_view);
                    }
                    break;
                }
            }
        }
        for (std::size_t i = 0; i < views.size(); ++i) {
            if (changed[i]) changed_content.push_back(std::move(views[i]));
        }
    }
    std::vector<OwnedObject> parents;
    const auto add_parent = [&](ObjcId parent) {
        if (parent && std::none_of(parents.begin(), parents.end(), [parent](const OwnedObject& pin) { return pin.get() == parent; })) {
            if (auto pin = hold(parent)) parents.push_back(std::move(pin));
        }
    };
    const auto options_parent = objc_send(api, updated_options.get(), "superview");
    const auto options_content = objc_send(api, options_parent, "storyContentView");
    if (options_content && std::none_of(changed_content.begin(), changed_content.end(),
                                      [options_content](const OwnedObject& pin) { return pin.get() == options_content; })) {
        if (auto pin = hold(options_content)) changed_content.push_back(std::move(pin));
    }
    for (const auto& view : changed_content) {
        add_parent(objc_send(api, view.get(), "superview"));
        objc_send<void>(api, view.get(), "allowLayoutUpdate");
        objc_send<void>(api, view.get(), "setNeedsLayout");
        objc_send<void>(api, view.get(), "layoutSubviews");
    }
    objc_send<void>(api, updated_options.get(), "setNeedsLayout");
    objc_send<void>(api, updated_options.get(), "layoutSubviews");
    add_parent(options_parent);
    for (const auto& pin : parents) {
        const auto parent = pin.get();
        objc_send<void>(api, parent, "setNeedsLayout");
        objc_send<void>(api, parent, "layoutSubviews");
        objc_send<void>(api, parent, "updateContentSize");
    }
    const auto visible_markers = markers;
    for (const auto view : visible_markers) {
        if (std::find(markers.begin(), markers.end(), view) == markers.end()) continue;
        const auto pin = hold(view);
        if (!pin) continue;
        const auto info = objc_send(api, view, "userInfo");
        auto path = text(objc_send(api, info, "linkPath"));
        if (path.empty()) path = text(member(info, "linkPath"));
        if (path.empty()) path = text(info);
        const auto title = objc_send(api, view, "title");
        const auto previous = text(title);
        ObjcId next{};
        for (const auto& choice : choices) {
            if (path == choice.path) { next = choice.title.get(); break; }
            if (!next && !previous.empty() && previous == choice.previous) next = choice.title.get();
        }
        if (!next) next = localized_ui_title(title, mode);
        if (!next || next == title) next = map_title(title, mode);
        if (next && next != title) {
            objc_send<void>(api, view, "setTitle:", {}, next);
            objc_send<void>(api, view, "setNeedsRestyle");
        }
    }
}

StoryRefreshHook::~StoryRefreshHook() {
    retire_after_rollback();
}

bool StoryRefreshHook::prepare() noexcept try {
    std::lock_guard lock{PakRouteObserver::install_mutex};
    if (state_ || !routes_.story_locale()) return false;
    auto state = std::make_shared<State>(routes_);
    if (!hook_state.install(state)) return false;
    const auto refresh = [](void* context, LocaleMode mode) noexcept {
        const auto current = hook_state.acquire();
        if (!current || current.get() != context || !current->views_enabled || replaying) return;
        const auto call = current->gate.enter();
        if (!call.extension_enabled()) return;
        try {
            const std::lock_guard guard{current->knot_mutex};
            if (const auto roots = current->routes.ready_roots(mode)) current->refresh_views(mode, *roots);
        } catch (...) {
        }
    };
    if (!state->locale_state->register_refresh_listener(state.get(), refresh, RefreshPhase::view_refresh)) {
        hook_state.clear(state.get());
        return false;
    }
    routes_.story_ = this;
    state_ = std::move(state);
    return true;
} catch (...) {
    return false;
}

bool StoryRefreshHook::stage(HookTransaction& transaction) noexcept {
    std::lock_guard lock{PakRouteObserver::install_mutex};
    if (!state_ || state_->views_enabled) return false;
    if (!routes_.knots_enabled()) return true;
    const auto checkpoint = transaction.checkpoint();
    state_->views_enabled = state_->stage_views(transaction);
    if (state_->views_enabled) return true;
    if (auto* logger = routes_.logger()) logger->write(LogSeverity::warning, "live story view hooks unavailable");
    return transaction.rollback_to(checkpoint);
}

void StoryRefreshHook::retire_after_rollback() noexcept {
    std::lock_guard lock{PakRouteObserver::install_mutex};
    retire_locked();
}

void StoryRefreshHook::retire_locked() noexcept {
    if (!state_) return;
    routes_.story_ = nullptr;
    state_->views_enabled = false;
    state_->locale_state->unregister_refresh_listener(state_.get());
    hook_state.clear(state_.get());
    state_.reset();
}

}
