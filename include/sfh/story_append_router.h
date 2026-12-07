#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sfh {

struct BranchFlushOutputPart {
    enum class Kind { literal, slot };

    Kind kind{};
    std::string value;

    static BranchFlushOutputPart literal(std::string_view text);
    static BranchFlushOutputPart slot(std::string_view name);
};

struct BranchFlushBranch {
    std::string id;
    std::vector<std::string> slots;
    std::vector<BranchFlushOutputPart> output;
    // Frozen tail destinations valid for this terminal branch. An empty set
    // means the branch must end with a normal finish event.
    std::vector<std::string> tail_diverts;
};

// A plan is immutable while a StoryAppendRouter window is open.  Common slots
// occur in every branch; exactly one BranchFlushBranch may occur per window.
struct BranchFlushPlan {
    std::vector<std::string> common_slots;
    std::vector<BranchFlushBranch> branches;
    std::size_t maximum_output_bytes{};
    std::map<std::string, std::uint64_t, std::less<>> slot_branches;
    std::map<std::string, std::uint64_t, std::less<>> path_branches;
};

struct BranchFlushEvent {
    enum class Kind {
        append,
        select_branch,
        enter_read_only_condition,
        leave_read_only_condition,
        finish,
        tail_divert,
    };

    Kind kind{};
    std::string_view slot;
    std::string_view text;
    std::string_view destination;
    // The hook layer sets this after all pre-commit output allocation and
    // conversion checks succeed. False requests fail-closed original replay.
    bool output_ready{true};

    static BranchFlushEvent append(std::string_view slot, std::string_view text) noexcept;
    static BranchFlushEvent select_branch(std::string_view branch) noexcept;
    static BranchFlushEvent enter_read_only_condition() noexcept;
    static BranchFlushEvent leave_read_only_condition() noexcept;
    static BranchFlushEvent finish(bool output_ready = true) noexcept;
    static BranchFlushEvent tail_divert(
        std::string_view destination, bool output_ready = true) noexcept;
};

enum class StoryAppendDisposition {
    none,
    pass_through,
    suppressed,
    flushed,
    replayed,
};

// append_texts are the exact calls the append-hook owner must make to the
// original append implementation. They are empty for suppressed captures.
struct StoryAppendAction {
    StoryAppendDisposition disposition{StoryAppendDisposition::none};
    std::vector<std::string> append_texts;
};

// This is intentionally a pure per-evaluation state machine. The Objective-C
// hook layer owns TLS/reentrancy guards, selector staging, and original IMP
// calls; it feeds their already-evaluated append events into this object.
class StoryAppendRouter {
public:
    StoryAppendRouter() = default;

    // The caller retains plan ownership until the window closes. Invalid plans
    // are refused before any append can be suppressed.
    bool open(const BranchFlushPlan& plan) noexcept;
    static bool prepare(BranchFlushPlan& plan);
    bool open_prevalidated(const BranchFlushPlan& plan) noexcept;
    StoryAppendAction apply(const BranchFlushEvent& event);

    bool in_window() const noexcept;
    std::size_t read_only_condition_depth() const noexcept;

private:
    struct CapturedAppend {
        std::string slot;
        std::string text;
    };

    const BranchFlushPlan* plan_{};
    std::uint64_t candidate_mask_{};
    std::vector<const BranchFlushBranch*> candidate_branches_;
    std::vector<CapturedAppend> captured_;
    std::size_t condition_depth_{};

    void close() noexcept;
    bool is_valid_plan(const BranchFlushPlan& plan) const noexcept;
    StoryAppendAction handle_append(const BranchFlushEvent& event);
    StoryAppendAction handle_branch_selection(std::string_view branch_path);
    StoryAppendAction flush(
        bool output_ready,
        std::optional<std::string_view> tail_destination = std::nullopt);
    StoryAppendAction replay(
        std::optional<std::string_view> additional_text = std::nullopt);
};

} // namespace sfh
