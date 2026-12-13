#include "sfh/story_branch_hook.h"

#include "sfh/native_json.h"
#include "sfh/objc_objects.h"
#include "sfh/punctuation_hook.h"
#include "sfh/story_append_router.h"
#include "sfh/story_runtime_abi.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sfh {

struct StoryBranchHookState::State {
    struct PreparedWindow {
        const BranchFlushLayout* layout{};
        BranchFlushPlan plan;
        std::string prefix;
        std::size_t divert_count{};
    };

    State(const RuntimeApi& runtime_api, std::shared_ptr<const RuntimeLayouts> runtime_layouts,
          Logger* runtime_logger, PunctuationRules runtime_rules,
          std::filesystem::path runtime_trace_path, const LocaleState* runtime_locale,
          bool static_zh_value, bool cleanup_enabled_value)
        : api(runtime_api), layouts(std::move(runtime_layouts)), logger(runtime_logger),
          punctuation(std::move(runtime_rules)), locale(runtime_locale), static_zh(static_zh_value),
          cleanup_enabled(cleanup_enabled_value), trace_path(std::move(runtime_trace_path)) {}

    bool is_zh() const noexcept {
        return locale ? locale->mode() == LocaleMode::zh : static_zh;
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    std::shared_ptr<const RuntimeLayouts> layouts;
    std::unordered_map<std::string_view, std::vector<PreparedWindow>> windows;
    Logger* logger{};
    const CompiledPunctuationRules punctuation;
    const LocaleState* locale{};
    bool static_zh{};
    bool cleanup_enabled{};
    std::filesystem::path trace_path;
    std::mutex trace_mutex;
    std::ofstream trace_output;
    std::unordered_set<std::string> trace_entries;
    HookGate* gate{};

    ObjcClass array_class{};
    ObjcClass literal_class{};
    ObjcClass logic_literal_class{};
    ObjcClass condition_class{};
    ObjcClass divert_class{};
    ObjcClass chunk_class{};
    ObjcClass ns_array_class{};
    ObjcClass ns_string_class{};
    ObjcClass ns_mutable_string_class{};
    ObjcIvar content_array_ivar{};

    std::array<ObjcMethod, 5> methods{};
    std::array<Imp, 5> target_implementations{};
    std::array<OriginalImpSlot, 5> originals;
    Selector evaluate_selector{};
    Selector append_selector{};
    Selector content_value_selector{};
    Selector value_selector{};
    Selector condition_selector{};
    Selector then_selector{};
    Selector otherwise_selector{};
    Selector destination_selector{};
    Selector current_string_selector{};
    Selector path_selector{};
    Selector count_selector{};
    Selector object_at_selector{};
    Selector retain_selector{};
    Selector set_string_selector{};
    Selector length_selector{};
    Selector character_at_selector{};
    std::atomic<ObjcClass> indexed_string_class{};
    std::atomic_flag indexed_string_claimed{};
    Imp indexed_length{};
    Imp indexed_character{};

    Imp content_value_imp{};
    Imp value_imp{};
    Imp condition_imp{};
    Imp then_imp{};
    Imp otherwise_imp{};
    Imp destination_imp{};
    Imp current_string_imp{};
    Imp path_imp{};
    Imp count_imp{};
    Imp object_at_imp{};

    bool prepared{};
    bool stage_started{};
    bool retired{};
    bool branch_enabled{};
    std::atomic<bool> active{};
    std::atomic_flag failure_logged = ATOMIC_FLAG_INIT;
};

namespace {

constexpr std::string_view hook_encoding{"v12@0:4@8"};
constexpr std::string_view object_encoding{"@8@0:4"};
constexpr std::string_view count_encoding{"I8@0:4"};
constexpr std::string_view object_at_encoding{"@12@0:4I8"};

using VoidObjectFn = void (*)(ObjcId, Selector, ObjcId);
using ObjectFn = ObjcId (*)(ObjcId, Selector);
using CountFn = std::uint32_t (*)(ObjcId, Selector);
using CharacterAtFn = std::uint16_t (*)(ObjcId, Selector, std::uint32_t);
using ObjectAtFn = ObjcId (*)(ObjcId, Selector, std::uint32_t);
using SetStringFn = void (*)(ObjcId, Selector, ObjcId);

template <typename Function>
Function typed_imp(Imp implementation) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Function>(implementation);
}

template <typename Function>
Imp callback_imp(Function callback) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Imp>(callback);
}

std::mutex install_mutex;
HookStateSlot<StoryBranchHookState::State> installed_state;

struct CaptureBinding {
    std::string id;
    std::string expected_text;
    ObjcId expected_object{};
};

struct ConditionBinding {
    ObjcId then_array{};
    ObjcId otherwise_array{};
    std::string then_branch_path;
    std::string otherwise_branch_path;
};

struct GraphBinding {
    const BranchFlushLayout* layout{};
    const BranchFlushPlan* plan{};
    std::unordered_map<ObjcId, CaptureBinding> literals;
    std::unordered_map<ObjcId, std::string> diverts;
    std::unordered_map<ObjcId, ConditionBinding> conditions;
    std::unordered_set<ObjcId> arrays;
};

struct BranchDirections {
    std::array<bool, 64> then_branches;
    std::size_t count{};

    void select(bool then_branch) noexcept {
        if (count < then_branches.size()) then_branches[count++] = then_branch;
    }
};

struct EvaluationFrame {
    StoryBranchHookState::State* state{};
    ObjcId root{};
    ObjcId chunk{};
    ObjcId backing{};
    GraphBinding binding;
    StoryAppendRouter router;
    std::vector<ObjcId> retained;
    struct ConditionEvidence {
        ObjcId then_array{};
        ObjcId otherwise_array{};
        std::string_view then_branch_path;
        std::string_view otherwise_branch_path;
        bool observed{};
    };
    std::array<ConditionEvidence, 64> condition_evidence{};
    std::size_t condition_evidence_depth{};
    bool failed{};
    BranchDirections trace_branches;
};

struct UnregisteredBranch {
    ObjcId chunk;
    BranchDirections branches;
    std::string snippet;
};

struct UnregisteredCondition {
    UnregisteredBranch& branch;
    ObjcId then_array;
    ObjcId otherwise_array;
    bool observed{};
};

thread_local EvaluationFrame* active_frame{};
thread_local UnregisteredBranch* unregistered_branch{};
thread_local UnregisteredCondition* unregistered_condition{};
thread_local ObjcId active_literal{};
thread_local std::size_t active_literal_appends{};
thread_local bool direct_append_guard{};

struct AppendTail {
    const StoryBranchHookState::State* state{};
    ObjcId chunk{};
    ObjcId backing{};
    InterwordAppendCursor cursor;
};
thread_local AppendTail append_tail;

void write_trace(StoryBranchHookState::State& state, std::string_view event,
                 std::string_view identity, const BranchDirections& branches,
                 std::string_view reason = {}, std::size_t captures = 0,
                 std::string_view snippet = {}) noexcept {
    if (state.trace_path.empty()) return;
    try {
        std::string line{"{\"event\":"};
        native_json::append_json_string(event, line);
        line += event == "unregistered_branch" ? ",\"path\":" : ",\"layout\":";
        native_json::append_json_string(identity, line);
        line += ",\"branches\":[";
        for (std::size_t index = 0; index < branches.count; ++index) {
            if (index != 0) line += ',';
            native_json::append_json_string(branches.then_branches[index] ? "then" : "otherwise", line);
        }
        line += ']';
        if (!reason.empty()) {
            line += ",\"reason\":";
            native_json::append_json_string(reason, line);
        }
        std::lock_guard lock{state.trace_mutex};
        if (state.trace_entries.size() >= 4000 || !state.trace_entries.insert(line).second)
            return;
        if (event == "flush_hit") {
            line += ",\"captures\":" + std::to_string(captures);
        } else if (event == "unregistered_branch") {
            line += ",\"snippet\":";
            native_json::append_json_string(snippet, line);
        }
        if (!state.trace_output.is_open())
            state.trace_output.open(state.trace_path, std::ios::binary | std::ios::app);
        state.trace_output << line << "}\n" << std::flush;
    } catch (...) {
    }
}

bool is_kind_of(const RuntimeApi& api, ObjcId object, ObjcClass expected) noexcept {
    if (!object || !expected || !api.object_getClass) return false;
    auto current = api.object_getClass(object);
    if (current == expected) return true;
    if (!api.class_getSuperclass) return false;
    std::array<ObjcClass, 64> visited;
    std::size_t count{};
    while (current && count != visited.size()) {
        if (current == expected) return true;
        for (std::size_t index{}; index != count; ++index) {
            if (visited[index] == current) return false;
        }
        visited[count++] = current;
        current = api.class_getSuperclass(current);
    }
    return false;
}

std::string path_root(const BranchFlushLayout& layout) {
    const auto first_slash = layout.parent_runtime_path.find('/');
    if (first_slash != std::string::npos) {
        const auto source_pointer = layout.parent_runtime_path.substr(first_slash);
        const auto prefix = source_pointer + "/";
        for (const auto& capture : layout.captures) {
            if (capture.path.starts_with(prefix)) return source_pointer;
        }
    }
    // Small canonical fixtures may omit the enclosing stitch path.  This is
    // still exact because every capture must bind and the full graph is checked.
    const auto last_slash = layout.parent_runtime_path.rfind('/');
    const auto leaf = last_slash == std::string::npos
        ? std::string_view{layout.parent_runtime_path}
        : std::string_view{layout.parent_runtime_path}.substr(last_slash + 1);
    return leaf.empty() ? std::string{} : "/" + std::string(leaf);
}

bool begins_with_child(std::string_view path, std::string_view prefix,
                       std::uint32_t& index, std::string_view& suffix) noexcept {
    if (!path.starts_with(prefix) || path.size() <= prefix.size() ||
        path[prefix.size()] != '/') return false;
    auto remaining = path.substr(prefix.size() + 1);
    const auto slash = remaining.find('/');
    const auto number = remaining.substr(0, slash);
    if (number.empty()) return false;
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), index);
    if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()) return false;
    suffix = slash == std::string_view::npos ? std::string_view{} : remaining.substr(slash);
    return true;
}

const BranchFlushCapture* capture_at(const BranchFlushLayout& layout,
                                     std::string_view path) noexcept {
    for (const auto& capture : layout.captures) if (capture.path == path) return &capture;
    return nullptr;
}

const BranchFlushTailDivert* divert_at(const BranchFlushLayout& layout,
                                       std::string_view path) noexcept {
    const BranchFlushTailDivert* result{};
    for (const auto& branch : layout.branches) {
        for (const auto& divert : branch.tail_diverts) {
            if (divert.path != path) continue;
            if (result && result->destination != divert.destination) return nullptr;
            result = &divert;
        }
    }
    return result;
}

bool any_descendant(const BranchFlushLayout& layout, std::string_view prefix) noexcept {
    const auto test = std::string(prefix) + "/";
    for (const auto& capture : layout.captures) if (capture.path.starts_with(test)) return true;
    for (const auto& branch : layout.branches) {
        for (const auto& divert : branch.tail_diverts) if (divert.path.starts_with(test)) return true;
    }
    return false;
}

ObjcId array_storage(StoryBranchHookState::State& state, ObjcId array) noexcept {
    if (!array || state.api.object_getClass(array) != state.array_class ||
        !state.api.object_getIvar) return nullptr;
    const auto storage = state.api.object_getIvar(array, state.content_array_ivar);
    return is_kind_of(state.api, storage, state.ns_array_class) ? storage : nullptr;
}

bool read_utf8(StoryBranchHookState::State& state, ObjcId string,
               std::string& output) noexcept {
    try {
        if (!is_kind_of(state.api, string, state.ns_string_class)) return false;
        const auto value = state.objects.utf8_string(string);
        if (!value) return false;
        output.assign(value);
        return true;
    } catch (...) {
        output.clear();
        return false;
    }
}

void capture_unregistered_snippet(StoryBranchHookState::State& state,
                                  UnregisteredBranch& branch, ObjcId text) noexcept {
    try {
        if (!branch.snippet.empty() || !is_kind_of(state.api, text, state.ns_string_class))
            return;
        const auto* value = state.objects.utf8_string(text);
        if (!value) return;
        std::size_t end{};
        while (end < 80 && value[end] != '\0') ++end;
        if (end == 80) {
            while (end > 0 && (static_cast<unsigned char>(value[end]) & 0xC0) == 0x80)
                --end;
        }
        branch.snippet.assign(value, end);
    } catch (...) {
    }
}

bool runtime_parent_path(StoryBranchHookState::State& state, ObjcId array,
                         std::string& output) noexcept {
    try {
        if (!array || state.api.object_getClass(array) != state.array_class ||
            !state.path_selector || !state.path_imp) return false;
        const auto path = typed_imp<ObjectFn>(state.path_imp)(array, state.path_selector);
        return path && read_utf8(state, path, output) && !output.empty();
    } catch (...) {
        output.clear();
        return false;
    }
}

bool bind_array(StoryBranchHookState::State& state, const BranchFlushLayout& layout,
                ObjcId array, std::string_view prefix, bool root,
                GraphBinding& binding, std::unordered_set<ObjcId>& seen) {
    const auto storage = array_storage(state, array);
    if (!storage || !seen.insert(array).second || !seen.insert(storage).second ||
        !binding.arrays.insert(array).second)
        return false;
    const auto count_dynamic = state.api.objc_msg_lookup(storage, state.count_selector);
    const auto at_dynamic = state.api.objc_msg_lookup(storage, state.object_at_selector);
    if (!count_dynamic || !at_dynamic) return false;
    const auto count = typed_imp<CountFn>(count_dynamic)(storage, state.count_selector);
    const std::uint32_t begin = root ? layout.window_begin : 0;
    const std::uint32_t end = root ? layout.window_end : count;
    if (begin > end || end > count || (!root && end != count)) return false;

    for (std::uint32_t index = begin; index != end; ++index) {
        const auto child = typed_imp<ObjectAtFn>(at_dynamic)(
            storage, state.object_at_selector, index);
        if (!child || !seen.insert(child).second) return false;
        const auto child_path = std::string(prefix) + "/" + std::to_string(index);
        const auto capture = capture_at(layout, child_path);
        const auto divert = divert_at(layout, child_path);
        const bool descendants = any_descendant(layout, child_path);
        if ((capture || divert) && descendants) return false;

        if (capture) {
            if (state.api.object_getClass(child) != state.literal_class) return false;
            const auto logic = typed_imp<ObjectFn>(state.content_value_imp)(
                child, state.content_value_selector);
            if (!logic || !seen.insert(logic).second ||
                state.api.object_getClass(logic) != state.logic_literal_class) return false;
            const auto string = typed_imp<ObjectFn>(state.value_imp)(logic, state.value_selector);
            std::string text;
            if (!string || !seen.insert(string).second ||
                !read_utf8(state, string, text) || text != capture->expected_text) return false;
            if (!binding.literals.emplace(child, CaptureBinding{
                    capture->id, capture->expected_text, string}).second)
                return false;
            continue;
        }
        if (divert) {
            if (state.api.object_getClass(child) != state.divert_class) return false;
            const auto destination = typed_imp<ObjectFn>(state.destination_imp)(
                child, state.destination_selector);
            std::string text;
            if (!destination || !seen.insert(destination).second ||
                !read_utf8(state, destination, text) || text != divert->destination) return false;
            if (!binding.diverts.emplace(child, text).second) return false;
            continue;
        }
        if (!descendants || state.api.object_getClass(child) != state.condition_class)
            return false;
        const auto predicate = typed_imp<ObjectFn>(state.condition_imp)(
            child, state.condition_selector);
        if (!predicate || !seen.insert(predicate).second ||
            binding.conditions.contains(child)) return false;
        const auto then_array = typed_imp<ObjectFn>(state.then_imp)(child, state.then_selector);
        const auto otherwise_array = typed_imp<ObjectFn>(state.otherwise_imp)(
            child, state.otherwise_selector);
        const auto then_prefix = child_path + "/then";
        const auto otherwise_prefix = child_path + "/otherwise";
        const bool has_then = any_descendant(layout, then_prefix);
        const bool has_otherwise = any_descendant(layout, otherwise_prefix);
        if (!has_then || !has_otherwise || !then_array || !otherwise_array ||
            !bind_array(state, layout, then_array, then_prefix, false, binding, seen) ||
            !bind_array(state, layout, otherwise_array, otherwise_prefix, false, binding, seen) ||
            !binding.conditions.emplace(child, ConditionBinding{
                then_array, otherwise_array, then_prefix, otherwise_prefix}).second)
            return false;
    }

    // Every declared immediate child must belong to this exact slice.
    for (const auto& capture : layout.captures) {
        std::uint32_t index{};
        std::string_view suffix;
        if (begins_with_child(capture.path, prefix, index, suffix) &&
            (index < begin || index >= end)) return false;
    }
    return true;
}

bool build_plan(const BranchFlushLayout& layout, BranchFlushPlan& plan) {
    plan.maximum_output_bytes = 1024U * 1024U;
    plan.branches.reserve(layout.branches.size());
    for (const auto& branch : layout.branches) {
        BranchFlushBranch output;
        output.id = branch.id;
        output.slots = branch.required_captures;
        output.tail_diverts.reserve(branch.tail_diverts.size());
        for (const auto& divert : branch.tail_diverts)
            output.tail_diverts.push_back(divert.destination);
        output.output.reserve(branch.operations.size());
        for (const auto& operation : branch.operations) {
            output.output.push_back(operation.kind == LayoutOperationKind::literal
                ? BranchFlushOutputPart::literal(operation.text)
                : BranchFlushOutputPart::slot(operation.capture));
        }
        plan.branches.push_back(std::move(output));
    }
    return !plan.branches.empty();
}

std::optional<GraphBinding> bind_graph(StoryBranchHookState::State& state,
                                       ObjcId root, std::string_view parent_runtime_path) {
    const auto windows = state.windows.find(parent_runtime_path);
    if (windows == state.windows.end()) return std::nullopt;
    const auto storage = array_storage(state, root);
    if (!storage) return std::nullopt;
    const auto count_dynamic = state.api.objc_msg_lookup(storage, state.count_selector);
    if (!count_dynamic) return std::nullopt;
    const auto count = typed_imp<CountFn>(count_dynamic)(storage, state.count_selector);
    std::optional<GraphBinding> result;
    for (const auto& window : windows->second) {
        const auto* layout = window.layout;
        if (layout->window_begin >= count) continue;
        GraphBinding candidate;
        candidate.layout = layout;
        candidate.plan = &window.plan;
        std::unordered_set<ObjcId> seen;
        if (!bind_array(state, *layout, root, window.prefix, true, candidate, seen)) continue;
        if (candidate.literals.size() != layout->captures.size()) continue;
        if (candidate.diverts.size() != window.divert_count || result.has_value()) return std::nullopt;
        result.emplace(std::move(candidate));
    }
    return result;
}

bool retain_exact(EvaluationFrame& frame, ObjcId string) noexcept {
    try {
        auto& state = *frame.state;
        if (!string || !state.api.class_getInstanceMethod || !state.api.method_getTypeEncoding ||
            !state.api.objc_msg_lookup) return false;
        const auto method = state.api.class_getInstanceMethod(
            state.api.object_getClass(string), state.retain_selector);
        if (!method || !encoding_equals(state.api.method_getTypeEncoding(method), "@8@0:4"))
            return false;
        const auto implementation = state.api.objc_msg_lookup(string, state.retain_selector);
        if (!implementation) return false;
        // Reserve/log first (the frame pre-reserves the complete capture set),
        // so an allocation failure cannot occur after Objective-C ownership has
        // already changed.
        frame.retained.push_back(string);
        if (typed_imp<ObjectFn>(implementation)(string, state.retain_selector) != string) {
            state.objects.release(string);
            frame.retained.pop_back();
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

void release_retained(EvaluationFrame& frame) noexcept {
    const auto& objects = frame.state->objects;
    for (auto* string : frame.retained) objects.release(string);
    frame.retained.clear();
}

void repair_outside_append(StoryBranchHookState::State& state, ObjcId chunk, ObjcId text) noexcept;

void base_append(EvaluationFrame& frame, ObjcId text) noexcept {
    const auto original = frame.state->originals[4].wait();
    if (!original || !text) return;
    direct_append_guard = true;
    typed_imp<VoidObjectFn>(original)(frame.chunk, frame.state->append_selector, text);
    direct_append_guard = false;
    repair_outside_append(*frame.state, frame.chunk, text);
}

void replay(EvaluationFrame& frame, std::string_view reason) noexcept {
    if (!frame.failed) {
        if (!frame.state->trace_path.empty()) {
            write_trace(*frame.state, "flush_replay", frame.binding.layout->layout_id,
                        frame.trace_branches, reason);
        }
        try {
            frame.router.apply(BranchFlushEvent::finish(false));
        } catch (...) {
        }
        frame.failed = true;
    }
    for (auto* string : frame.retained) base_append(frame, string);
    release_retained(frame);
}

bool backing_is_stable(EvaluationFrame& frame) noexcept {
    const auto current = typed_imp<ObjectFn>(frame.state->current_string_imp)(
        frame.chunk, frame.state->current_string_selector);
    return current == frame.backing &&
        is_kind_of(frame.state->api, current, frame.state->ns_mutable_string_class);
}

bool commit_flush(EvaluationFrame& frame, StoryAppendAction action) noexcept {
    try {
        if (action.disposition == StoryAppendDisposition::replayed) {
            replay(frame, "router_replayed");
            return false;
        }
        if (action.disposition != StoryAppendDisposition::flushed ||
            action.append_texts.size() != 1 || !frame.state->is_zh() || !backing_is_stable(frame)) {
            replay(frame, "unstable_flush");
            return false;
        }
        const auto& composed = action.append_texts.front();
        const auto string = frame.state->objects.string_with_utf8(composed.c_str());
        if (!string) {
            replay(frame, "string_creation_failed");
            return false;
        }
        base_append(frame, string);
        if (!frame.state->trace_path.empty()) {
            write_trace(*frame.state, "flush_hit", frame.binding.layout->layout_id,
                        frame.trace_branches, {}, frame.retained.size());
        }
        release_retained(frame);
        return true;
    } catch (...) {
        replay(frame, "flush_exception");
        return false;
    }
}

void fail_current_append(EvaluationFrame& frame, ObjcId text) noexcept {
    if (!retain_exact(frame, text)) {
        replay(frame, "append_mismatch");
        base_append(frame, text);
        return;
    }
    replay(frame, "append_mismatch");
}

bool cjk_ideograph(std::uint16_t value) noexcept {
    return (value >= 0x3400 && value <= 0x4dbf) ||
           (value >= 0x4e00 && value <= 0x9fff) ||
           (value >= 0xf900 && value <= 0xfaff);
}

bool cjk_prefix(std::string_view text) noexcept {
    if (text.size() < 3) return false;
    const auto first = static_cast<unsigned char>(text[0]);
    if (first < 0xe3 || first > 0xef) return false;
    const auto second = static_cast<unsigned char>(text[1]);
    const auto third = static_cast<unsigned char>(text[2]);
    if ((second & 0xc0) != 0x80 || (third & 0xc0) != 0x80) return false;
    return cjk_ideograph(static_cast<std::uint16_t>(
        (first & 15) << 12 | (second & 63) << 6 | (third & 63)));
}

bool punctuation_prefix(std::string_view text) noexcept {
    switch (text.front()) {
    case ',': case '.': case '!': case '?': case ':': case ';':
        return true;
    default:
        return text.starts_with("、") || text.starts_with("。") || text.starts_with("，") ||
            text.starts_with("！") || text.starts_with("？") || text.starts_with("：") ||
            text.starts_with("；") || text.starts_with("”") || text.starts_with("’") ||
            text.starts_with("—") || text.starts_with("…");
    }
}

bool seam_can_change(StoryBranchHookState::State& state, ObjcId backing,
                     std::string_view fragment, std::size_t first_text) {
    if (!state.length_selector || !state.character_at_selector) return true;
    const auto cls = state.api.object_getClass(backing);
    if (!cls) return true;
    Imp length_imp{}, character_imp{};
    if (cls == state.indexed_string_class.load(std::memory_order_acquire)) {
        length_imp = state.indexed_length;
        character_imp = state.indexed_character;
    } else {
        const auto length = state.api.class_getInstanceMethod(cls, state.length_selector);
        const auto character = state.api.class_getInstanceMethod(cls, state.character_at_selector);
        if (length && character &&
            encoding_equals(state.api.method_getTypeEncoding(length), count_encoding) &&
            encoding_equals(state.api.method_getTypeEncoding(character), "S12@0:4I8")) {
            length_imp = state.api.method_getImplementation(length);
            character_imp = state.api.method_getImplementation(character);
        }
        if (!state.indexed_string_claimed.test_and_set(std::memory_order_relaxed)) {
            state.indexed_length = length_imp;
            state.indexed_character = character_imp;
            state.indexed_string_class.store(cls, std::memory_order_release);
        }
    }
    if (!length_imp || !character_imp) return true;

    std::size_t fragment_units{};
    for (const auto byte : fragment) {
        const auto value = static_cast<unsigned char>(byte);
        if ((value & 0xc0) != 0x80) fragment_units += value < 0xf0 ? 1 : 2;
    }
    const auto length_units = typed_imp<CountFn>(length_imp)(backing, state.length_selector);
    if (fragment_units > length_units) return true;
    auto end = length_units - static_cast<std::uint32_t>(fragment_units);
    bool has_space = first_text != 0;
    while (end != 0) {
        const auto value = typed_imp<CharacterAtFn>(character_imp)(
            backing, state.character_at_selector, --end);
        if (value != ' ' && value != '\t') return has_space && cjk_ideograph(value);
        has_space = true;
    }
    return false;
}

void repair_outside_append(StoryBranchHookState::State& state, ObjcId chunk, ObjcId text) noexcept {
    const auto& rules = state.punctuation.rules();
    if (!state.cleanup_enabled || !rules.enabled || !state.is_zh()) {
        append_tail = {};
        return;
    }
    try {
        const auto fragment_utf8 = state.objects.utf8_string(text);
        const std::string_view fragment = fragment_utf8 ? fragment_utf8 : "";
        bool seam_only = false;
        std::size_t first_text{};
        const bool follows_markup = append_tail.state == &state && append_tail.chunk == chunk &&
            (append_tail.cursor.in_tag || append_tail.cursor.scan < append_tail.cursor.size);
        if (fragment_utf8 && !follows_markup && state.punctuation.matches_only_punctuation() &&
            fragment.find_first_of("<>") == std::string_view::npos &&
            fragment.find("　") == fragment.npos && fragment.find("\xc2\xa0") == fragment.npos) {
            first_text = fragment.find_first_not_of(" \t");
            if (first_text == std::string_view::npos) return;
            const auto body = fragment.substr(first_text);
            bool internal_candidate = false;
            for (std::size_t mark = 0; mark < body.size(); ++mark) {
                if (!punctuation_prefix(body.substr(mark))) continue;
                auto next = mark + (static_cast<unsigned char>(body[mark]) < 0x80 ? 1 : 3);
                if (rules.ignore_spaces_between) next = body.find_first_not_of(" \t", next);
                if (next < body.size() && punctuation_prefix(body.substr(next))) {
                    internal_candidate = true;
                    break;
                }
            }
            for (auto space = body.find_first_of(" \t");
                 rules.remove_cjk_interword_spaces && !internal_candidate && space != body.npos;) {
                const auto end = body.find_first_not_of(" \t", space);
                if (end == body.npos) break;
                if (space >= 3 && cjk_prefix(body.substr(space - 3, 3)) &&
                    cjk_prefix(body.substr(end))) {
                    internal_candidate = true;
                    break;
                }
                space = body.find_first_of(" \t", end);
            }
            if (!internal_candidate && !punctuation_prefix(body)) {
                if (!rules.remove_cjk_interword_spaces || !cjk_prefix(body)) return;
                seam_only = true;
            }
        }
        const auto backing = typed_imp<ObjectFn>(state.current_string_imp)(
            chunk, state.current_string_selector);
        if (!is_kind_of(state.api, backing, state.ns_mutable_string_class)) {
            append_tail = {};
            return;
        }
        if (seam_only && !seam_can_change(state, backing, fragment, first_text)) return;
        const auto utf8 = state.objects.utf8_string(backing);
        if (!utf8) {
            append_tail = {};
            return;
        }
        const std::string_view value{utf8};
        const auto boundary = fragment_utf8 && value.ends_with(fragment)
            ? value.size() - fragment.size() : 0;
        if (append_tail.state != &state || append_tail.chunk != chunk ||
            append_tail.backing != backing || boundary == 0)
            append_tail = {&state, chunk, backing, {}};
        std::string repaired;
        if (!repair_chinese_interword_append_utf8(value, boundary, append_tail.cursor,
                                                 repaired, state.punctuation)) return;
        const auto replacement = state.objects.string_with_utf8(repaired.c_str());
        if (!replacement || !state.objects.set_string(backing, replacement)) append_tail = {};
    } catch (...) {
        append_tail = {};
    }
}

void append_hook(ObjcId self, Selector command, ObjcId text) noexcept;
void literal_hook(ObjcId self, Selector command, ObjcId chunk) noexcept;
void condition_hook(ObjcId self, Selector command, ObjcId chunk) noexcept;
void divert_hook(ObjcId self, Selector command, ObjcId chunk) noexcept;
void array_hook(ObjcId self, Selector command, ObjcId chunk) noexcept;

void append_hook(ObjcId self, Selector command, ObjcId text) noexcept {
    const auto state = installed_state.acquire();
    if (!state) return;
    const auto original = state->originals[4].wait();
    if (!original) return;
    auto token = state->gate->enter();
    if (!token.extension_enabled() || !state->active.load(std::memory_order_acquire) ||
        direct_append_guard) {
        append_tail = {};
        typed_imp<VoidObjectFn>(original)(self, command, text);
        return;
    }
    bool retained_current{};
    try {
        auto* frame = active_frame;
        if (!frame) {
            if (unregistered_branch && unregistered_branch->chunk == self)
                capture_unregistered_snippet(*state, *unregistered_branch, text);
            typed_imp<VoidObjectFn>(original)(self, command, text);
            repair_outside_append(*state, self, text);
            return;
        }
        if (frame->failed) {
            typed_imp<VoidObjectFn>(original)(self, command, text);
            repair_outside_append(*state, self, text);
            return;
        }
        if (self != frame->chunk || !active_literal) {
            fail_current_append(*frame, text);
            return;
        }
        ++active_literal_appends;
        const auto binding = frame->binding.literals.find(active_literal);
        std::string value;
        if (binding == frame->binding.literals.end() ||
            text != binding->second.expected_object ||
            !read_utf8(*state, text, value) || value != binding->second.expected_text) {
            fail_current_append(*frame, text);
            return;
        }
        if (!retain_exact(*frame, text)) {
            fail_current_append(*frame, text);
            return;
        }
        retained_current = true;
        const auto action = frame->router.apply(
            BranchFlushEvent::append(binding->second.id, value));
        if (action.disposition != StoryAppendDisposition::suppressed)
            replay(*frame, "router_append");
    } catch (...) {
        if (active_frame) {
            if (retained_current) replay(*active_frame, "append_exception");
            else fail_current_append(*active_frame, text);
        }
        else typed_imp<VoidObjectFn>(original)(self, command, text);
    }
}

void literal_hook(ObjcId self, Selector command, ObjcId chunk) noexcept {
    const auto state = installed_state.acquire();
    if (!state) return;
    const auto original = state->originals[1].wait();
    if (!original) return;
    auto token = state->gate->enter();
    auto* frame = active_frame;
    if (!token.extension_enabled() || !state->active.load(std::memory_order_acquire) ||
        !frame || frame->failed ||
        frame->binding.literals.find(self) == frame->binding.literals.end()) {
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        return;
    }
    if (active_literal) {
        replay(*frame, "nested_literal");
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        return;
    }
    active_literal = self;
    active_literal_appends = 0;
    typed_imp<VoidObjectFn>(original)(self, command, chunk);
    const auto append_count = active_literal_appends;
    active_literal = nullptr;
    active_literal_appends = 0;
    if (!frame->failed && append_count != 1) replay(*frame, "literal_append_count");
}

void condition_hook(ObjcId self, Selector command, ObjcId chunk) noexcept {
    const auto state = installed_state.acquire();
    if (!state) return;
    const auto original = state->originals[2].wait();
    if (!original) return;
    auto token = state->gate->enter();
    auto* frame = active_frame;
    if (token.extension_enabled() && state->active.load(std::memory_order_acquire) &&
        !frame && unregistered_branch && unregistered_branch->chunk == chunk) {
        UnregisteredCondition evidence{
            *unregistered_branch,
            typed_imp<ObjectFn>(state->then_imp)(self, state->then_selector),
            typed_imp<ObjectFn>(state->otherwise_imp)(self, state->otherwise_selector)};
        auto* previous = std::exchange(unregistered_condition, &evidence);
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        unregistered_condition = previous;
        return;
    }
    if (!token.extension_enabled() || !state->active.load(std::memory_order_acquire) ||
        !frame || frame->failed) {
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        return;
    }
    const auto binding = frame->binding.conditions.find(self);
    if (binding == frame->binding.conditions.end() ||
        frame->condition_evidence_depth == frame->condition_evidence.size()) {
        replay(*frame, "condition_unbound");
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        return;
    }
    auto& evidence = frame->condition_evidence[frame->condition_evidence_depth++];
    evidence = {binding->second.then_array, binding->second.otherwise_array,
                binding->second.then_branch_path, binding->second.otherwise_branch_path, false};
    frame->router.apply(BranchFlushEvent::enter_read_only_condition());
    typed_imp<VoidObjectFn>(original)(self, command, chunk);
    if (!frame->failed) {
        if (!evidence.observed) {
            replay(*frame, "condition_branch_missing");
        } else {
            const auto action = frame->router.apply(BranchFlushEvent::leave_read_only_condition());
            if (action.disposition == StoryAppendDisposition::replayed)
                replay(*frame, "condition_leave");
        }
    }
    --frame->condition_evidence_depth;
}

void divert_hook(ObjcId self, Selector command, ObjcId chunk) noexcept {
    const auto state = installed_state.acquire();
    if (!state) return;
    const auto original = state->originals[3].wait();
    if (!original) return;
    auto token = state->gate->enter();
    auto* frame = active_frame;
    if (token.extension_enabled() && state->active.load(std::memory_order_acquire) &&
        frame && !frame->failed) {
        const auto found = frame->binding.diverts.find(self);
        if (found == frame->binding.diverts.end()) {
            replay(*frame, "divert_unbound");
        } else {
            const auto destination = typed_imp<ObjectFn>(state->destination_imp)(
                self, state->destination_selector);
            std::string current;
            if (!read_utf8(*state, destination, current) || current != found->second) {
                replay(*frame, "divert_mismatch");
            } else {
                commit_flush(*frame, frame->router.apply(
                    BranchFlushEvent::tail_divert(current)));
            }
        }
    }
    typed_imp<VoidObjectFn>(original)(self, command, chunk);
}

void array_hook(ObjcId self, Selector command, ObjcId chunk) noexcept {
    const auto state = installed_state.acquire();
    if (!state) return;
    const auto original = state->originals[0].wait();
    if (!original) return;
    auto token = state->gate->enter();
    if (!token.extension_enabled() || !state->active.load(std::memory_order_acquire)) {
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        return;
    }
    if (!active_frame && !state->is_zh()) {
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        return;
    }
    if (active_frame) {
        if (!active_frame->failed) {
            auto& frame = *active_frame;
            if (!frame.binding.arrays.contains(self)) {
                replay(frame, "array_unbound");
            } else if (frame.condition_evidence_depth != 0) {
                auto& evidence = frame.condition_evidence[frame.condition_evidence_depth - 1];
                if (evidence.observed) {
                    replay(frame, "condition_branch_repeated");
                } else if (self == evidence.then_array || self == evidence.otherwise_array) {
                    evidence.observed = true;
                    if (!state->trace_path.empty())
                        frame.trace_branches.select(self == evidence.then_array);
                    const auto action = frame.router.apply(BranchFlushEvent::select_branch(
                        self == evidence.then_array
                            ? evidence.then_branch_path
                            : evidence.otherwise_branch_path));
                    if (action.disposition == StoryAppendDisposition::replayed)
                        replay(frame, "condition_selection");
                } else {
                    replay(frame, "condition_branch_unbound");
                }
            }
        }
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        return;
    }
    if (auto* evidence = unregistered_condition;
        evidence && !evidence->observed && evidence->branch.chunk == chunk &&
        (self == evidence->then_array || self == evidence->otherwise_array)) {
        evidence->observed = true;
        evidence->branch.branches.select(self == evidence->then_array);
    }
    EvaluationFrame frame;
    bool frame_open{};
    bool original_called{};
    auto* previous_unregistered = unregistered_branch;
    try {
        std::string parent_path;
        auto binding = runtime_parent_path(*state, self, parent_path)
            ? bind_graph(*state, self, parent_path) : std::nullopt;
        if (!binding) {
            original_called = true;
            if (!state->trace_path.empty() && !parent_path.empty()) {
                UnregisteredBranch observation{chunk};
                unregistered_branch = &observation;
                typed_imp<VoidObjectFn>(original)(self, command, chunk);
                unregistered_branch = previous_unregistered;
                if (observation.branches.count != 0) {
                    write_trace(*state, "unregistered_branch", parent_path,
                                observation.branches, {}, 0, observation.snippet);
                }
                return;
            }
            typed_imp<VoidObjectFn>(original)(self, command, chunk);
            return;
        }
        frame.state = state.get();
        frame.root = self;
        frame.chunk = chunk;
        frame.backing = typed_imp<ObjectFn>(state->current_string_imp)(
            chunk, state->current_string_selector);
        frame.binding = std::move(*binding);
        const auto reserve_count = frame.binding.literals.size();
        frame.retained.reserve(reserve_count);
        if (!is_kind_of(state->api, frame.backing, state->ns_mutable_string_class) ||
            !frame.router.open_prevalidated(*frame.binding.plan)) {
            original_called = true;
            typed_imp<VoidObjectFn>(original)(self, command, chunk);
            return;
        }
        frame_open = true;
        active_frame = &frame;
        original_called = true;
        typed_imp<VoidObjectFn>(original)(self, command, chunk);
        active_frame = nullptr;
        active_literal = nullptr;
        active_literal_appends = 0;
        if (!frame.failed && frame.router.in_window())
            commit_flush(frame, frame.router.apply(BranchFlushEvent::finish()));
        if (!frame.retained.empty()) replay(frame, "retained_after_finish");
    } catch (...) {
        unregistered_branch = previous_unregistered;
        active_frame = nullptr;
        active_literal = nullptr;
        active_literal_appends = 0;
        if (frame_open) replay(frame, "evaluation_exception");
        else if (!original_called) {
            typed_imp<VoidObjectFn>(original)(self, command, chunk);
        }
    }
}

bool validate_accessor(StoryBranchHookState::State& state, ObjcClass owner,
                       const char* name, Selector& selector,
                       Imp& implementation) noexcept {
    selector = state.api.sel_registerName(name);
    implementation = direct_method_imp(state.api, owner, selector, object_encoding);
    return implementation != nullptr;
}

void log_unavailable(StoryBranchHookState::State& state, const char* reason) noexcept {
    if (state.logger && !state.failure_logged.test_and_set(std::memory_order_relaxed))
        state.logger->write(LogSeverity::warning,
                            "story branch hook unavailable reason=%s", reason);
}

} // namespace

StoryBranchHookState::StoryBranchHookState(
    const RuntimeApi& api, std::shared_ptr<const RuntimeLayouts> layouts,
    bool static_zh, Logger* logger, PunctuationRules rules,
    std::filesystem::path trace_path, const LocaleState* locale_state,
    bool cleanup_enabled) noexcept {
    if ((!static_zh && !locale_state) || (!layouts && !cleanup_enabled)) return;
    try {
        if (rules.replacements.empty()) rules = compiled_punctuation_rules();
        state_ = std::make_shared<State>(api, std::move(layouts), logger,
                                         std::move(rules), std::move(trace_path), locale_state,
                                         static_zh, cleanup_enabled);
        state_->branch_enabled = state_->layouts &&
            (!state_->layouts->branch_flush_layouts().empty() || !state_->trace_path.empty());
    } catch (...) {
    }
}

bool StoryBranchHookState::prepare(RuntimeBridge&, HookGate& gate) noexcept {
    if (!state_) return false;
    std::lock_guard lock{install_mutex};
    auto& state = *state_;
    try {
        if (state.prepared || state.stage_started || state.retired) return false;
        if (state.branch_enabled) {
            state.windows.clear();
            for (const auto& layout : state.layouts->branch_flush_layouts()) {
                State::PreparedWindow window;
                window.layout = &layout;
                window.prefix = path_root(layout);
                if (window.prefix.empty() || !build_plan(layout, window.plan)) continue;
                if (!StoryAppendRouter::prepare(window.plan)) continue;
                std::unordered_set<std::string_view> divert_paths;
                for (const auto& branch : layout.branches) {
                    for (const auto& divert : branch.tail_diverts) divert_paths.insert(divert.path);
                }
                window.divert_count = divert_paths.size();
                state.windows[layout.parent_runtime_path].push_back(std::move(window));
            }
        }
        const auto& api = state.api;
        if (!api.objc_getClass || !api.sel_registerName || !api.class_getInstanceMethod ||
            !api.class_getSuperclass || !api.method_getImplementation ||
            !api.method_getTypeEncoding || !api.method_setImplementation ||
            !api.object_getClass || !api.objc_msg_lookup ||
            (state.branch_enabled && (!api.class_getInstanceVariable ||
             !api.ivar_getOffset || !api.ivar_getTypeEncoding || !api.object_getIvar ||
             !api.class_getInstanceSize))) {
            log_unavailable(state, "runtime_api");
            return false;
        }
        const auto probe = inspect_story_branch_runtime(api);
        if ((state.branch_enabled && !probe.complete()) ||
            (!state.branch_enabled && !probe.append)) {
            log_unavailable(state, state.branch_enabled
                ? "five_method_contract" : "append_method_contract");
            return false;
        }
        state.target_implementations = {
            probe.array,
            probe.literal,
            probe.condition,
            probe.divert,
            probe.append};
        state.array_class = api.objc_getClass("INKArrayContentElement");
        state.literal_class = api.objc_getClass("INKLiteralValueContentElement");
        state.logic_literal_class = api.objc_getClass("INKLogicLiteralValue");
        state.condition_class = api.objc_getClass("INKConditionContentElement");
        state.divert_class = api.objc_getClass("INKDivertContentElement");
        state.chunk_class = api.objc_getClass("INKStoryChunk");
        state.ns_array_class = api.objc_getClass("NSArray");
        state.ns_string_class = api.objc_getClass("NSString");
        state.ns_mutable_string_class = api.objc_getClass("NSMutableString");
        const auto content_class = api.objc_getClass("INKContentElement");
        if (!state.chunk_class || !state.ns_string_class || !state.ns_mutable_string_class ||
            (state.branch_enabled &&
             (!state.array_class || api.class_getSuperclass(state.array_class) != content_class ||
              !state.literal_class || !state.logic_literal_class || !state.condition_class ||
              !state.divert_class || !state.ns_array_class))) {
            log_unavailable(state, "classes");
            return false;
        }
        if (state.branch_enabled) {
            state.content_array_ivar = api.class_getInstanceVariable(
                state.array_class, "_contentArray");
            const auto inherited_ivar = api.class_getInstanceVariable(
                content_class, "_contentArray");
            if (!state.content_array_ivar || inherited_ivar == state.content_array_ivar ||
                api.ivar_getOffset(state.content_array_ivar) != 4 ||
                api.class_getInstanceSize(state.array_class) != 8 ||
                api.class_getInstanceSize(content_class) != 4 ||
                std::string_view{api.ivar_getTypeEncoding(state.content_array_ivar)} != "@") {
                log_unavailable(state, "array_ivar");
                return false;
            }
        }

        state.evaluate_selector = api.sel_registerName("evaluateInChunk:");
        state.append_selector = api.sel_registerName("appendString:");
        state.methods.fill(nullptr);
        state.methods[4] = api.class_getInstanceMethod(state.chunk_class, state.append_selector);
        if (state.branch_enabled) {
            state.methods[0] = api.class_getInstanceMethod(state.array_class, state.evaluate_selector);
            state.methods[1] = api.class_getInstanceMethod(state.literal_class, state.evaluate_selector);
            state.methods[2] = api.class_getInstanceMethod(state.condition_class, state.evaluate_selector);
            state.methods[3] = api.class_getInstanceMethod(state.divert_class, state.evaluate_selector);
        }

        if (state.branch_enabled && (!validate_accessor(state, state.literal_class, "contentValue",
                               state.content_value_selector, state.content_value_imp) ||
            !validate_accessor(state, state.logic_literal_class, "value",
                               state.value_selector, state.value_imp) ||
            !validate_accessor(state, state.condition_class, "condition",
                               state.condition_selector, state.condition_imp) ||
            !validate_accessor(state, state.condition_class, "then",
                               state.then_selector, state.then_imp) ||
            !validate_accessor(state, state.condition_class, "otherwise",
                               state.otherwise_selector, state.otherwise_imp) ||
            !validate_accessor(state, state.divert_class, "destinationPath",
                               state.destination_selector, state.destination_imp) ||
            !validate_accessor(state, state.chunk_class, "currentEvaluatedString",
                               state.current_string_selector, state.current_string_imp))) {
            log_unavailable(state, "accessors");
            return false;
        }
        if (!state.branch_enabled &&
            !validate_accessor(state, state.chunk_class, "currentEvaluatedString",
                               state.current_string_selector, state.current_string_imp)) {
            log_unavailable(state, "append_accessor");
            return false;
        }
        if (state.branch_enabled) {
            state.path_selector = api.sel_registerName("path");
            const auto path_method = state.path_selector
                ? api.class_getInstanceMethod(state.array_class, state.path_selector) : nullptr;
            if (!path_method || !encoding_equals(api.method_getTypeEncoding(path_method), object_encoding) ||
                !(state.path_imp = api.method_getImplementation(path_method))) {
                log_unavailable(state, "runtime_path");
                return false;
            }
            state.count_selector = api.sel_registerName("count");
            state.object_at_selector = api.sel_registerName("objectAtIndex:");
            const auto count_method = api.class_getInstanceMethod(
                state.ns_array_class, state.count_selector);
            const auto object_at_method = api.class_getInstanceMethod(
                state.ns_array_class, state.object_at_selector);
            if (!count_method || !object_at_method ||
                !encoding_equals(api.method_getTypeEncoding(count_method), count_encoding) ||
                !encoding_equals(api.method_getTypeEncoding(object_at_method), object_at_encoding) ||
                !(state.count_imp = api.method_getImplementation(count_method)) ||
                !(state.object_at_imp = api.method_getImplementation(object_at_method))) {
                log_unavailable(state, "array_accessors");
                return false;
            }
        }
        if (state.branch_enabled) state.retain_selector = api.sel_registerName("retain");
        state.set_string_selector = api.sel_registerName("setString:");
        state.length_selector = api.sel_registerName("length");
        state.character_at_selector = api.sel_registerName("characterAtIndex:");
        if (!state.set_string_selector || (state.branch_enabled && !state.retain_selector)) return false;

        if (!installed_state.install(state_)) {
            log_unavailable(state, "already_installed");
            return false;
        }
        state.gate = &gate;
        gate.disable();
        state.prepared = true;
        return true;
    } catch (...) {
        installed_state.clear(state_.get());
        log_unavailable(state, "prepare_exception");
        return false;
    }
}

bool StoryBranchHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    std::lock_guard lock{install_mutex};
    auto& state = *state_;
    if (!state.prepared || state.stage_started || state.retired) return false;
    if (state.branch_enabled) {
        const auto path_method = state.path_selector
            ? state.api.class_getInstanceMethod(state.array_class, state.path_selector) : nullptr;
        if (!path_method || !state.path_imp ||
            state.api.method_getImplementation(path_method) != state.path_imp) {
            log_unavailable(state, "runtime_path_changed");
            return false;
        }
    }
    state.stage_started = true;
    const auto checkpoint = transaction.checkpoint();
    const std::array<Imp, 5> replacements{
        callback_imp(&array_hook), callback_imp(&literal_hook),
        callback_imp(&condition_hook), callback_imp(&divert_hook),
        callback_imp(&append_hook)};
    bool staged = true;
    const auto first = state.branch_enabled ? std::size_t{} : std::size_t{4};
    for (std::size_t index = first; index != state.methods.size(); ++index) {
        if (!transaction.stage(state.methods[index], hook_encoding, replacements[index],
                               state.originals[index], state.target_implementations[index])) {
            staged = false;
            break;
        }
    }
    if (!staged) {
        const bool rolled_back = transaction.rollback_to(checkpoint);
        if (!rolled_back) {
            // Keep callback state alive behind the disabled gate.  The owning
            // bootstrap transaction will retry restoration during shutdown;
            // clearing it here could strand a live replacement without its
            // original IMP.
            log_unavailable(state, "atomic_stage_rollback_pending");
            return false;
        }
        state.stage_started = false;
        state.prepared = false;
        state.retired = true;
        installed_state.clear(state_.get());
        log_unavailable(state, "atomic_stage");
        return false;
    }
    if (state.logger)
        state.logger->write(LogSeverity::info,
                            state.branch_enabled
                                ? "story branch five-hook transaction staged layouts=%u"
                                : "story branch append-only transaction staged layouts=%u",
                            state.layouts
                                ? static_cast<unsigned>(state.layouts->branch_flush_layouts().size())
                                : 0u);
    state.active.store(true, std::memory_order_release);
    return true;
}

void StoryBranchHookState::retire_after_rollback() noexcept {
    if (!state_) return;
    std::lock_guard lock{install_mutex};
    auto& state = *state_;
    if (state.retired) return;
    state.active.store(false, std::memory_order_release);
    state.retired = true;
    state.prepared = false;
    if (installed_state.clear(state_.get())) state.trace_output.close();
}

} // namespace sfh
