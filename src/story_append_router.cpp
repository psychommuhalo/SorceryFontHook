#include "sfh/story_append_router.h"

#include <algorithm>
#include <new>

namespace sfh {
namespace {

bool contains(const std::vector<std::string>& values, std::string_view value) noexcept {
    for (const auto& candidate : values) {
        if (candidate == value) return true;
    }
    return false;
}

bool same_values(const std::vector<std::string>& left,
                 const std::vector<std::string>& right) noexcept {
    if (left.size() != right.size()) return false;
    for (const auto& value : left) {
        if (!contains(right, value)) return false;
    }
    return true;
}

} // namespace

BranchFlushOutputPart BranchFlushOutputPart::literal(std::string_view text) {
    return {Kind::literal, std::string(text)};
}

BranchFlushOutputPart BranchFlushOutputPart::slot(std::string_view name) {
    return {Kind::slot, std::string(name)};
}

BranchFlushEvent BranchFlushEvent::append(std::string_view slot, std::string_view text) noexcept {
    return {Kind::append, slot, text, {}, true};
}

BranchFlushEvent BranchFlushEvent::select_branch(std::string_view branch) noexcept {
    return {Kind::select_branch, branch, {}, {}, true};
}

BranchFlushEvent BranchFlushEvent::enter_read_only_condition() noexcept {
    return {Kind::enter_read_only_condition, {}, {}, {}, true};
}

BranchFlushEvent BranchFlushEvent::leave_read_only_condition() noexcept {
    return {Kind::leave_read_only_condition, {}, {}, {}, true};
}

BranchFlushEvent BranchFlushEvent::finish(bool output_ready) noexcept {
    return {Kind::finish, {}, {}, {}, output_ready};
}

BranchFlushEvent BranchFlushEvent::tail_divert(
    std::string_view destination, bool output_ready) noexcept {
    return {Kind::tail_divert, {}, {}, destination, output_ready};
}

bool StoryAppendRouter::open(const BranchFlushPlan& plan) noexcept {
    close();
    if (!is_valid_plan(plan)) return false;
    try {
        candidate_branches_.reserve(plan.branches.size());
        std::size_t maximum_captures = plan.common_slots.size();
        for (const auto& branch : plan.branches) {
            maximum_captures = (std::max)(
                maximum_captures, plan.common_slots.size() + branch.slots.size());
        }
        captured_.reserve(maximum_captures);
        for (const auto& branch : plan.branches) {
            candidate_branches_.push_back(&branch);
        }
        plan_ = &plan;
        return true;
    } catch (const std::bad_alloc&) {
        close();
        return false;
    }
}

StoryAppendAction StoryAppendRouter::apply(const BranchFlushEvent& event) {
    if (!in_window()) {
        if (event.kind == BranchFlushEvent::Kind::append) {
            return {StoryAppendDisposition::pass_through, {std::string(event.text)}};
        }
        return {};
    }

    switch (event.kind) {
    case BranchFlushEvent::Kind::append:
        return handle_append(event);
    case BranchFlushEvent::Kind::select_branch:
        return handle_branch_selection(event.slot);
    case BranchFlushEvent::Kind::enter_read_only_condition:
        ++condition_depth_;
        return {};
    case BranchFlushEvent::Kind::leave_read_only_condition:
        if (condition_depth_ == 0) return replay();
        --condition_depth_;
        return {};
    case BranchFlushEvent::Kind::finish:
        return flush(event.output_ready);
    case BranchFlushEvent::Kind::tail_divert:
        return flush(event.output_ready, event.destination);
    }
    return replay();
}

bool StoryAppendRouter::in_window() const noexcept {
    return plan_ != nullptr;
}

std::size_t StoryAppendRouter::read_only_condition_depth() const noexcept {
    return condition_depth_;
}

void StoryAppendRouter::close() noexcept {
    plan_ = nullptr;
    candidate_branches_.clear();
    captured_.clear();
    condition_depth_ = 0;
}

bool StoryAppendRouter::is_valid_plan(const BranchFlushPlan& plan) const noexcept {
    if (plan.branches.empty()) return false;
    for (std::size_t index = 0; index < plan.common_slots.size(); ++index) {
        if (plan.common_slots[index].empty()) return false;
        for (std::size_t other = 0; other < index; ++other) {
            if (plan.common_slots[index] == plan.common_slots[other]) return false;
        }
    }
    for (std::size_t branch_index = 0; branch_index < plan.branches.size(); ++branch_index) {
        const auto& branch = plan.branches[branch_index];
        if (branch.id.empty() || branch.slots.empty()) return false;
        for (std::size_t other = 0; other < branch_index; ++other) {
            if (branch.id == plan.branches[other].id) return false;
            if (same_values(branch.slots, plan.branches[other].slots)) return false;
        }
        for (std::size_t slot_index = 0; slot_index < branch.slots.size(); ++slot_index) {
            const auto& slot = branch.slots[slot_index];
            if (slot.empty() || contains(plan.common_slots, slot)) return false;
            for (std::size_t other = 0; other < slot_index; ++other) {
                if (slot == branch.slots[other]) return false;
            }
        }
        for (std::size_t exit_index = 0; exit_index < branch.tail_diverts.size(); ++exit_index) {
            const auto& destination = branch.tail_diverts[exit_index];
            if (destination.empty()) return false;
            for (std::size_t other = 0; other < exit_index; ++other) {
                if (destination == branch.tail_diverts[other]) return false;
            }
        }
        for (std::size_t part_index = 0; part_index < branch.output.size(); ++part_index) {
            const auto& part = branch.output[part_index];
            if (part.kind == BranchFlushOutputPart::Kind::literal) continue;
            if (part.kind != BranchFlushOutputPart::Kind::slot || part.value.empty()) return false;
            if (!contains(plan.common_slots, part.value) && !contains(branch.slots, part.value)) return false;
            for (std::size_t other = 0; other < part_index; ++other) {
                if (branch.output[other].kind == BranchFlushOutputPart::Kind::slot &&
                    branch.output[other].value == part.value) {
                    return false;
                }
            }
        }
    }
    return true;
}

StoryAppendAction StoryAppendRouter::handle_append(const BranchFlushEvent& event) {
    const auto is_common = contains(plan_->common_slots, event.slot);
    if (!is_common) {
        bool available{};
        for (const auto* branch : candidate_branches_) {
            if (contains(branch->slots, event.slot)) {
                available = true;
                break;
            }
        }
        if (!available) return replay(event.text);
    }
    for (const auto& captured : captured_) {
        if (captured.slot == event.slot) return replay(event.text);
    }
    try {
        captured_.push_back({std::string(event.slot), std::string(event.text)});
    } catch (const std::bad_alloc&) {
        return replay(event.text);
    }
    if (!is_common) {
        candidate_branches_.erase(
            std::remove_if(
                candidate_branches_.begin(), candidate_branches_.end(),
                [&event](const BranchFlushBranch* branch) {
                    return !contains(branch->slots, event.slot);
                }),
            candidate_branches_.end());
    }
    return {StoryAppendDisposition::suppressed, {}};
}

StoryAppendAction StoryAppendRouter::handle_branch_selection(std::string_view branch_path) {
    if (branch_path.empty()) return replay();
    candidate_branches_.erase(
        std::remove_if(candidate_branches_.begin(), candidate_branches_.end(),
            [branch_path](const BranchFlushBranch* candidate) {
                return candidate->id != branch_path &&
                    !(candidate->id.size() > branch_path.size() &&
                      candidate->id.starts_with(branch_path) &&
                      candidate->id[branch_path.size()] == '/');
            }),
        candidate_branches_.end());
    if (candidate_branches_.empty()) return replay();
    return {};
}

StoryAppendAction StoryAppendRouter::flush(
    bool output_ready,
    std::optional<std::string_view> tail_destination) {
    if (!output_ready) return replay();
    candidate_branches_.erase(
        std::remove_if(
            candidate_branches_.begin(), candidate_branches_.end(),
            [tail_destination](const BranchFlushBranch* branch) {
                if (tail_destination.has_value()) {
                    return !contains(branch->tail_diverts, *tail_destination);
                }
                return !branch->tail_diverts.empty();
            }),
        candidate_branches_.end());
    const BranchFlushBranch* selected_branch{};
    for (const auto* branch : candidate_branches_) {
        bool complete = true;
        for (const auto& slot : plan_->common_slots) {
            bool found{};
            for (const auto& captured : captured_) {
                if (captured.slot == slot) found = true;
            }
            if (!found) complete = false;
        }
        for (const auto& slot : branch->slots) {
            bool found{};
            for (const auto& captured : captured_) {
                if (captured.slot == slot) found = true;
            }
            if (!found) complete = false;
        }
        if (!complete) continue;
        if (selected_branch != nullptr) return replay();
        selected_branch = branch;
    }
    if (selected_branch == nullptr) return replay();

    std::size_t output_size{};
    for (const auto& part : selected_branch->output) {
        std::size_t part_size = part.value.size();
        if (part.kind == BranchFlushOutputPart::Kind::slot) {
            for (const auto& captured : captured_) {
                if (captured.slot == part.value) {
                    part_size = captured.text.size();
                    break;
                }
            }
        }
        if (part_size > plan_->maximum_output_bytes - output_size) return replay();
        output_size += part_size;
    }

    try {
        std::string output;
        output.reserve(output_size);
        for (const auto& part : selected_branch->output) {
            if (part.kind == BranchFlushOutputPart::Kind::literal) {
                output += part.value;
                continue;
            }
            for (const auto& captured : captured_) {
                if (captured.slot == part.value) {
                    output += captured.text;
                    break;
                }
            }
        }
        StoryAppendAction result{StoryAppendDisposition::flushed, {}};
        result.append_texts.push_back(std::move(output));
        close();
        return result;
    } catch (const std::bad_alloc&) {
        return replay();
    }
}

StoryAppendAction StoryAppendRouter::replay(
    std::optional<std::string_view> additional_text) {
    StoryAppendAction result{StoryAppendDisposition::replayed, {}};
    result.append_texts.reserve(captured_.size() + (additional_text.has_value() ? 1 : 0));
    for (const auto& captured : captured_) {
        result.append_texts.push_back(captured.text);
    }
    if (additional_text.has_value()) result.append_texts.emplace_back(*additional_text);
    close();
    return result;
}

} // namespace sfh
