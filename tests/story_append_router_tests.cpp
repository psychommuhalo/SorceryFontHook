#include "sfh/story_append_router.h"
#include "test_framework.h"

#include <cstdio>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace sfh;

BranchFlushPlan branch_plan(std::size_t output_limit = 128) {
    return {
        {"A"},
        {
            {"B", {"B"}, {BranchFlushOutputPart::slot("B"), BranchFlushOutputPart::literal("/"), BranchFlushOutputPart::slot("A")}, {}},
            {"C", {"C"}, {BranchFlushOutputPart::slot("C"), BranchFlushOutputPart::literal("/"), BranchFlushOutputPart::slot("A")}, {"done"}},
        },
        output_limit,
    };
}

void require_action(const StoryAppendAction& action,
                    StoryAppendDisposition disposition,
                    std::initializer_list<std::string_view> texts = {}) {
    SFH_REQUIRE(action.disposition == disposition);
    SFH_REQUIRE(action.append_texts.size() == texts.size());
    std::size_t index{};
    for (const auto text : texts) {
        SFH_REQUIRE(action.append_texts[index] == text);
        ++index;
    }
}

} // namespace

SFH_TEST(story_append_router_flushes_selected_branch_in_template_order_after_original_order_capture) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));

    require_action(router.apply(BranchFlushEvent::append("A", "original-a")),
                   StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::append("B", "original-b")),
                   StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::finish()),
                   StoryAppendDisposition::flushed,
                   {"original-b/original-a"});
    SFH_REQUIRE(!router.in_window());
}

SFH_TEST(story_append_router_routes_nested_terminal_branches_after_shared_outer_capture) {
    const BranchFlushPlan plan{
        {"prefix"},
        {
            {
                "root/otherwise/then",
                {"outer-otherwise", "nested-then"},
                {
                    BranchFlushOutputPart::slot("prefix"),
                    BranchFlushOutputPart::slot("nested-then"),
                },
            },
            {
                "root/otherwise/otherwise",
                {"outer-otherwise", "nested-otherwise"},
                {
                    BranchFlushOutputPart::slot("prefix"),
                    BranchFlushOutputPart::slot("nested-otherwise"),
                },
            },
        },
        128,
    };

    StoryAppendRouter nested_then;
    SFH_REQUIRE(nested_then.open(plan));
    require_action(nested_then.apply(BranchFlushEvent::append("prefix", "You ")),
                   StoryAppendDisposition::suppressed);
    require_action(nested_then.apply(BranchFlushEvent::append("outer-otherwise", "<br>")),
                   StoryAppendDisposition::suppressed);
    require_action(nested_then.apply(BranchFlushEvent::append("nested-then", "advance")),
                   StoryAppendDisposition::suppressed);
    require_action(nested_then.apply(BranchFlushEvent::finish()),
                   StoryAppendDisposition::flushed,
                   {"You advance"});

    StoryAppendRouter nested_otherwise;
    SFH_REQUIRE(nested_otherwise.open(plan));
    require_action(nested_otherwise.apply(BranchFlushEvent::append("prefix", "You ")),
                   StoryAppendDisposition::suppressed);
    require_action(nested_otherwise.apply(BranchFlushEvent::append("outer-otherwise", "<br>")),
                   StoryAppendDisposition::suppressed);
    require_action(nested_otherwise.apply(BranchFlushEvent::append("nested-otherwise", "wait")),
                   StoryAppendDisposition::suppressed);
    require_action(nested_otherwise.apply(BranchFlushEvent::finish()),
                   StoryAppendDisposition::flushed,
                   {"You wait"});
}

SFH_TEST(story_append_router_requires_validation_only_structural_capture_without_emitting_it) {
    const BranchFlushPlan plan{
        {},
        {
            {
                "root/then",
                {"text", "structural-br"},
                {BranchFlushOutputPart::slot("text")},
            },
        },
        128,
    };
    StoryAppendRouter complete;
    SFH_REQUIRE(complete.open(plan));
    require_action(complete.apply(BranchFlushEvent::append("text", "translated")),
                   StoryAppendDisposition::suppressed);
    require_action(complete.apply(BranchFlushEvent::append("structural-br", "<br>")),
                   StoryAppendDisposition::suppressed);
    require_action(complete.apply(BranchFlushEvent::finish()),
                   StoryAppendDisposition::flushed,
                   {"translated"});

    StoryAppendRouter missing_validation;
    SFH_REQUIRE(missing_validation.open(plan));
    require_action(missing_validation.apply(BranchFlushEvent::append("text", "translated")),
                   StoryAppendDisposition::suppressed);
    require_action(missing_validation.apply(BranchFlushEvent::finish()),
                   StoryAppendDisposition::replayed,
                   {"translated"});
}

SFH_TEST(story_append_router_rejects_identical_capture_signatures_regardless_of_slot_order) {
    const BranchFlushPlan ambiguous{
        {"common"},
        {
            {
                "root/then",
                {"outer", "leaf"},
                {BranchFlushOutputPart::slot("leaf")},
            },
            {
                "root/otherwise",
                {"leaf", "outer"},
                {BranchFlushOutputPart::slot("outer")},
            },
        },
        128,
    };
    StoryAppendRouter router;
    SFH_REQUIRE(!router.open(ambiguous));
}

SFH_TEST(story_append_router_tracks_nested_read_only_conditions_until_tail_divert_flushes) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));

    require_action(router.apply(BranchFlushEvent::enter_read_only_condition()), StoryAppendDisposition::none);
    require_action(router.apply(BranchFlushEvent::enter_read_only_condition()), StoryAppendDisposition::none);
    SFH_REQUIRE(router.read_only_condition_depth() == 2);
    require_action(router.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::append("C", "c")), StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::tail_divert("done")),
                   StoryAppendDisposition::flushed,
                   {"c/a"});
}

SFH_TEST(story_append_router_replays_complete_capture_for_unknown_tail_exit) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));

    require_action(router.apply(BranchFlushEvent::append("A", "a")),
                   StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::append("C", "c")),
                   StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::tail_divert("unknown-exit")),
                   StoryAppendDisposition::replayed,
                   {"a", "c"});
}

SFH_TEST(story_append_router_replays_original_order_for_unmatched_or_duplicate_capture) {
    StoryAppendRouter unmatched;
    const auto plan = branch_plan();
    SFH_REQUIRE(unmatched.open(plan));
    require_action(unmatched.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(unmatched.apply(BranchFlushEvent::append("unknown", "x")),
                   StoryAppendDisposition::replayed,
                   {"a", "x"});

    StoryAppendRouter duplicate;
    SFH_REQUIRE(duplicate.open(plan));
    require_action(duplicate.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(duplicate.apply(BranchFlushEvent::append("A", "a-again")),
                   StoryAppendDisposition::replayed,
                   {"a", "a-again"});
}

SFH_TEST(story_append_router_preserves_unmatched_empty_append_during_replay) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));
    require_action(router.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::append("unknown", "")),
                   StoryAppendDisposition::replayed,
                   {"a", ""});
}

SFH_TEST(story_append_router_preserves_duplicate_empty_append_during_replay) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));
    require_action(router.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::append("A", "")),
                   StoryAppendDisposition::replayed,
                   {"a", ""});
}

SFH_TEST(story_append_router_owns_captured_slot_identity) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));
    std::string mutable_slot = "A";
    require_action(router.apply(BranchFlushEvent::append(mutable_slot, "a")),
                   StoryAppendDisposition::suppressed);
    mutable_slot[0] = 'X';
    require_action(router.apply(BranchFlushEvent::append("B", "b")),
                   StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::finish()),
                   StoryAppendDisposition::flushed,
                   {"b/a"});
}

SFH_TEST(story_append_router_rejects_mutually_exclusive_branch_capture_with_original_replay) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));
    require_action(router.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::append("B", "b")), StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::append("C", "c")),
                   StoryAppendDisposition::replayed,
                   {"a", "b", "c"});
}

SFH_TEST(story_append_router_replays_missing_capture_and_precommit_output_failures) {
    StoryAppendRouter missing;
    const auto plan = branch_plan();
    SFH_REQUIRE(missing.open(plan));
    require_action(missing.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(missing.apply(BranchFlushEvent::finish()), StoryAppendDisposition::replayed, {"a"});

    StoryAppendRouter allocation_failure;
    SFH_REQUIRE(allocation_failure.open(plan));
    require_action(allocation_failure.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(allocation_failure.apply(BranchFlushEvent::append("B", "b")), StoryAppendDisposition::suppressed);
    require_action(allocation_failure.apply(BranchFlushEvent::finish(false)),
                   StoryAppendDisposition::replayed,
                   {"a", "b"});

    StoryAppendRouter output_limit;
    const auto limited_plan = branch_plan(2);
    SFH_REQUIRE(output_limit.open(limited_plan));
    require_action(output_limit.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(output_limit.apply(BranchFlushEvent::append("B", "b")), StoryAppendDisposition::suppressed);
    require_action(output_limit.apply(BranchFlushEvent::finish()),
                   StoryAppendDisposition::replayed,
                   {"a", "b"});
}

SFH_TEST(story_append_router_passes_appends_through_when_no_window_is_open) {
    StoryAppendRouter router;
    require_action(router.apply(BranchFlushEvent::append("A", "outside")),
                   StoryAppendDisposition::pass_through,
                   {"outside"});
}

SFH_TEST(story_append_router_balances_read_only_condition_depth) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));
    require_action(router.apply(BranchFlushEvent::enter_read_only_condition()), StoryAppendDisposition::none);
    require_action(router.apply(BranchFlushEvent::enter_read_only_condition()), StoryAppendDisposition::none);
    require_action(router.apply(BranchFlushEvent::leave_read_only_condition()), StoryAppendDisposition::none);
    SFH_REQUIRE(router.read_only_condition_depth() == 1);
    require_action(router.apply(BranchFlushEvent::leave_read_only_condition()), StoryAppendDisposition::none);
    SFH_REQUIRE(router.read_only_condition_depth() == 0);
}

SFH_TEST(story_append_router_unmatched_condition_leave_replays_fail_closed) {
    StoryAppendRouter router;
    const auto plan = branch_plan();
    SFH_REQUIRE(router.open(plan));
    require_action(router.apply(BranchFlushEvent::append("A", "a")), StoryAppendDisposition::suppressed);
    require_action(router.apply(BranchFlushEvent::leave_read_only_condition()),
                   StoryAppendDisposition::replayed,
                   {"a"});
    SFH_REQUIRE(!router.in_window());
}

#if defined(SFH_STORY_APPEND_ROUTER_STANDALONE)
int main() {
    std::size_t run_count{};
    for (const auto& test : sfh::test::cases()) {
        test.fn();
        ++run_count;
    }
    std::printf("PASS %zu tests\n", run_count);
    return run_count == 15 ? 0 : 1;
}
#endif
