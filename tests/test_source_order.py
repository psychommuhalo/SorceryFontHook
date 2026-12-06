from __future__ import annotations

import unittest
from unittest import mock

from packages.packager.core import ImportValidationError
from packages.packager import source_order
from packages.packager.source_order import (
    direct_render_leaf_pointers,
    source_occurrence_ordinal,
    source_pointer_ordinal,
    source_window_ordinal,
)


class SourceOrderTests(unittest.TestCase):
    def test_reuses_one_structural_index_for_repeated_pointer_queries(self):
        document = {
            "stitches": {
                "intro": {"content": ["before", "after"]},
            },
        }
        with mock.patch.object(
            source_order,
            "_build_source_pointer_index",
            wraps=source_order._build_source_pointer_index,
        ) as build:
            for _ in range(100):
                self.assertEqual(
                    source_pointer_ordinal(document, "/stitches/intro/content/1"),
                    (0, 0, 0, 1),
                )
            self.assertEqual(build.call_count, 1)

    def test_reuses_one_index_and_one_building_block_scan_for_repeated_occurrences(self):
        document = {
            "buildingBlocks": {"named": ["literal", "tail"]},
            "stitches": {
                "intro": {"content": ["before", {"buildingBlock": "named"}]},
            },
        }
        with (
            mock.patch.object(
                source_order,
                "_build_source_pointer_index",
                wraps=source_order._build_source_pointer_index,
            ) as build_index,
            mock.patch.object(
                source_order,
                "_building_block_anchors",
                wraps=source_order._building_block_anchors,
            ) as build_anchors,
        ):
            results = [
                source_occurrence_ordinal(document, "/buildingBlocks/named/1")
                for _ in range(100)
            ]
            self.assertEqual(results[0], results[-1])
            self.assertEqual(build_index.call_count, 1)
            self.assertEqual(build_anchors.call_count, 1)

    def test_uses_mapping_insertion_order_and_array_indices(self):
        document = {
            "first": {"value": "a"},
            "second": ["b", {"value": "c"}],
        }

        self.assertEqual(source_pointer_ordinal(document, "/first/value"), (0, 0))
        self.assertEqual(source_pointer_ordinal(document, "/second/1/value"), (1, 1, 0))

    def test_rejects_malformed_pointer_escape_even_when_mapping_key_exists(self):
        document = {"a~2": "literal key"}

        with self.assertRaisesRegex(ImportValidationError, "invalid source pointer"):
            source_pointer_ordinal(document, "/a~2")

    def test_rejects_noncanonical_array_indexes(self):
        document = ["zero", "one"]

        for pointer in ("/01", "/０", "/1 "):
            with self.subTest(pointer=pointer), self.assertRaisesRegex(
                ImportValidationError, "list pointer token is not an index"
            ):
                source_pointer_ordinal(document, pointer)

    def test_validates_window_shape_without_coercing_booleans(self):
        document = {"content": ["a", "b"]}

        self.assertEqual(
            source_window_ordinal(document, "/content", (1, 2)),
            (0, 1),
        )
        for window in ((True, 2), (1,), (2, 1), [0, "1"]):
            with self.subTest(window=window), self.assertRaisesRegex(
                ImportValidationError, "invalid source window"
            ):
                source_window_ordinal(document, "/content", window)

    def test_window_root_uses_its_start_instead_of_the_container_ordinal(self):
        document = {"content": ["before", "first root", "between", "second root"]}

        first = source_window_ordinal(document, "/content", (1, 2))
        second = source_window_ordinal(document, "/content", (3, 4))

        self.assertEqual(first, source_pointer_ordinal(document, "/content/1"))
        self.assertEqual(second, source_pointer_ordinal(document, "/content/3"))
        self.assertLess(first, second)

    def test_building_block_definition_uses_first_current_story_callsite(self):
        document = {
            "buildingBlocks": {
                "late": ["late"],
                "early": ["early", {"cycle": [["a"], ["b"]]}],
            },
            "stitches": {
                "intro": {
                    "content": [
                        "before",
                        {"buildingBlock": "early"},
                        "after",
                        {"buildingBlock": "late"},
                    ]
                }
            },
        }

        early = source_occurrence_ordinal(document, "/buildingBlocks/early/0")
        late = source_occurrence_ordinal(document, "/buildingBlocks/late/0")
        story_after = source_occurrence_ordinal(document, "/stitches/intro/content/2")

        self.assertLess(early, late)
        self.assertLess(early, story_after)
        self.assertEqual(
            source_occurrence_ordinal(document, "/stitches/intro/content/0"),
            source_pointer_ordinal(document, "/stitches/intro/content/0"),
        )

    def test_building_block_root_window_uses_first_call_and_window_start(self):
        document = {
            "buildingBlocks": {
                "target": ["before", "root start", "root tail"],
            },
            "stitches": {
                "intro": {
                    "content": [
                        "story before",
                        {"buildingBlock": "target"},
                        "story after",
                    ]
                }
            },
        }

        call = source_pointer_ordinal(document, "/stitches/intro/content/1")
        root = source_window_ordinal(document, "/buildingBlocks/target", (1, 3))

        self.assertEqual(root, (*call, 2, 1))
        self.assertEqual(
            root,
            source_occurrence_ordinal(document, "/buildingBlocks/target/1"),
        )
        self.assertLess(root, source_pointer_ordinal(document, "/stitches/intro/content/2"))

    def test_parent_definition_is_anchored_before_its_first_child_at_first_call(self):
        document = {
            "buildingBlocks": {
                "parent": ["parent prefix", {"buildingBlock": "child"}, "parent suffix"],
                "child": ["child text"],
            },
            "stitches": {
                "intro": {
                    "content": ["before", {"buildingBlock": "parent"}, "after"],
                },
            },
        }

        call = source_pointer_ordinal(document, "/stitches/intro/content/1")
        parent = source_occurrence_ordinal(document, "/buildingBlocks/parent")
        parent_first = source_occurrence_ordinal(document, "/buildingBlocks/parent/0")
        child = source_occurrence_ordinal(document, "/buildingBlocks/child")
        parent_last = source_occurrence_ordinal(document, "/buildingBlocks/parent/2")

        self.assertEqual(parent, (*call, 2))
        self.assertLess(parent, parent_first)
        self.assertLess(parent_first, child)
        self.assertLess(child, parent_last)

    def test_same_level_building_blocks_follow_story_calls_even_when_definitions_are_reversed(self):
        document = {
            "buildingBlocks": {
                "late": ["late"],
                "early": ["early"],
            },
            "stitches": {
                "intro": {
                    "content": [
                        "before<br><br>",
                        {"buildingBlock": "early"},
                        "between<br><br>",
                        {"buildingBlock": "late"},
                    ],
                },
            },
        }

        early = source_occurrence_ordinal(document, "/buildingBlocks/early/0")
        late = source_occurrence_ordinal(document, "/buildingBlocks/late/0")
        self.assertLess(early, late)
        self.assertLess(
            source_pointer_ordinal(document, "/stitches/intro/content/1"),
            source_pointer_ordinal(document, "/stitches/intro/content/3"),
        )

    def test_inline_html_breaks_remain_one_literal_and_do_not_create_ordinal_nodes(self):
        document = {
            "stitches": {
                "intro": {
                    "content": [
                        "first<br><br>second",
                        "third",
                    ],
                },
            },
        }

        first = source_pointer_ordinal(document, "/stitches/intro/content/0")
        second = source_pointer_ordinal(document, "/stitches/intro/content/1")
        self.assertEqual(first, (0, 0, 0, 0))
        self.assertEqual(second, (0, 0, 0, 1))
        self.assertEqual(
            source_window_ordinal(document, "/stitches/intro/content", (0, 1)),
            first,
        )

    def test_definition_and_invocation_keep_distinct_ordinals(self):
        document = {
            "buildingBlocks": {
                "parent": [{"buildingBlock": "child"}],
                "child": ["child"],
            },
            "stitches": {
                "intro": {"content": [{"buildingBlock": "parent"}]},
            },
        }

        invocation = source_pointer_ordinal(document, "/stitches/intro/content/0")
        definition = source_occurrence_ordinal(document, "/buildingBlocks/parent")
        nested_definition = source_occurrence_ordinal(document, "/buildingBlocks/child")

        self.assertNotEqual(definition, invocation)
        self.assertEqual(definition, (*invocation, 2))
        self.assertLess(definition, nested_definition)

    def test_nested_building_block_follows_parent_callsite(self):
        document = {
            "buildingBlocks": {
                "parent": ["P", {"buildingBlock": "child"}],
                "child": ["C"],
            },
            "stitches": {"intro": {"content": ["before", {"buildingBlock": "parent"}]}},
        }

        parent = source_occurrence_ordinal(document, "/buildingBlocks/parent/0")
        child = source_occurrence_ordinal(document, "/buildingBlocks/child/0")
        self.assertLess(parent, child)

    def test_nested_call_is_between_parent_owned_literals(self):
        document = {
            "buildingBlocks": {
                "parent": ["before", {"buildingBlock": "child"}, "after"],
                "child": ["nested"],
            },
            "stitches": {
                "intro": {"content": [{"buildingBlock": "parent"}]}
            },
        }

        parent_before = source_occurrence_ordinal(
            document, "/buildingBlocks/parent/0"
        )
        child = source_occurrence_ordinal(document, "/buildingBlocks/child/0")
        parent_after = source_occurrence_ordinal(
            document, "/buildingBlocks/parent/2"
        )
        self.assertLess(parent_before, child)
        self.assertLess(child, parent_after)

    def test_shared_child_uses_earliest_parent_callsite(self):
        document = {
            "buildingBlocks": {
                "parent_a": ["A", {"buildingBlock": "shared_child"}],
                "parent_b": ["B", {"buildingBlock": "shared_child"}],
                "shared_child": ["shared"],
            },
            "stitches": {
                "intro": {
                    "content": [
                        "before",
                        {"buildingBlock": "parent_a"},
                        "between",
                        {"buildingBlock": "parent_b"},
                    ]
                }
            },
        }

        first_parent_call = source_pointer_ordinal(
            document, "/stitches/intro/content/1"
        )
        shared = source_occurrence_ordinal(
            document, "/buildingBlocks/shared_child/0"
        )

        self.assertEqual(shared, (*first_parent_call, 2, 1, 2, 0))

    def test_cycle_with_story_call_anchors_each_reachable_definition_once(self):
        document = {
            "buildingBlocks": {
                "a": ["A", {"buildingBlock": "b"}, "A tail"],
                "b": ["B", {"buildingBlock": "a"}, "B tail"],
            },
            "stitches": {
                "intro": {
                    "content": ["before", {"buildingBlock": "a"}, "after"]
                }
            },
        }

        call = source_pointer_ordinal(document, "/stitches/intro/content/1")
        a = source_occurrence_ordinal(document, "/buildingBlocks/a/0")
        b = source_occurrence_ordinal(document, "/buildingBlocks/b/0")
        a_tail = source_occurrence_ordinal(document, "/buildingBlocks/a/2")

        self.assertEqual(a, (*call, 2, 0))
        self.assertEqual(b, (*call, 2, 1, 2, 0))
        self.assertLess(a, b)
        self.assertLess(b, a_tail)

    def test_cycle_without_story_call_keeps_structural_fallback(self):
        document = {
            "buildingBlocks": {
                "a": ["A", {"buildingBlock": "b"}],
                "b": ["B", {"buildingBlock": "a"}],
            },
            "stitches": {"intro": {"content": ["no block call"]}},
        }

        for pointer in ("/buildingBlocks/a/0", "/buildingBlocks/b/0"):
            with self.subTest(pointer=pointer):
                self.assertEqual(
                    source_occurrence_ordinal(document, pointer),
                    source_pointer_ordinal(document, pointer),
                )

    def test_repeated_direct_calls_choose_the_earliest_story_occurrence(self):
        document = {
            "buildingBlocks": {"target": ["target"]},
            "stitches": {
                "intro": {
                    "content": [
                        "first",
                        {"buildingBlock": "target"},
                        "between",
                        {"buildingBlock": "target"},
                        "last",
                    ]
                }
            },
        }

        first_call = source_pointer_ordinal(document, "/stitches/intro/content/1")
        target = source_occurrence_ordinal(document, "/buildingBlocks/target/0")
        self.assertEqual(target, (*first_call, 2, 0))

    def test_params_and_hard_control_calls_do_not_become_visible_anchors(self):
        document = {
            "buildingBlocks": {
                "param_only": ["parameter"],
                "control_only": ["control"],
                "condition_only": ["predicate"],
                "branch_visible": ["branch"],
                "visible": ["visible"],
            },
            "stitches": {
                "intro": {
                    "content": [
                        {"doFuncs": [{"buildingBlock": "control_only"}]},
                        {
                            "condition": {"buildingBlock": "condition_only"},
                            "then": [{"buildingBlock": "branch_visible"}],
                            "otherwise": [],
                        },
                        {
                            "buildingBlock": "visible",
                            "params": {
                                "value": {"buildingBlock": "param_only"}
                            },
                        },
                        "after",
                    ]
                }
            },
        }

        visible_call = source_pointer_ordinal(
            document, "/stitches/intro/content/2"
        )
        self.assertEqual(
            source_occurrence_ordinal(document, "/buildingBlocks/visible/0"),
            (*visible_call, 2, 0),
        )
        branch_call = source_pointer_ordinal(
            document, "/stitches/intro/content/1/then/0"
        )
        self.assertEqual(
            source_occurrence_ordinal(document, "/buildingBlocks/branch_visible/0"),
            (*branch_call, 2, 0),
        )
        for pointer in (
            "/buildingBlocks/param_only/0",
            "/buildingBlocks/control_only/0",
            "/buildingBlocks/condition_only/0",
        ):
            with self.subTest(pointer=pointer):
                self.assertEqual(
                    source_occurrence_ordinal(document, pointer),
                    source_pointer_ordinal(document, pointer),
                )

    def test_escaped_definition_names_are_resolved_and_ordered(self):
        document = {
            "buildingBlocks": {
                "parent/name": ["parent", {"buildingBlock": "child~name"}],
                "child~name": ["child"],
            },
            "stitches": {
                "intro": {
                    "content": [{"buildingBlock": "parent/name"}]
                }
            },
        }

        parent = source_occurrence_ordinal(document, "/buildingBlocks/parent~1name/0")
        child = source_occurrence_ordinal(document, "/buildingBlocks/child~0name/0")
        self.assertEqual(
            parent,
            (*source_pointer_ordinal(document, "/stitches/intro/content/0"), 2, 0),
        )
        self.assertLess(parent, child)

    def test_direct_render_leaves_stop_at_building_block_invocation(self):
        document = {
            "buildingBlocks": {
                "parent": [
                    "before",
                    {"buildingBlock": "child", "params": {"text": "ignored"}},
                    {"condition": "seen", "then": ["then"], "otherwise": ["else"]},
                    "after",
                ],
                "child": ["nested definition"],
            }
        }
        self.assertEqual(
            direct_render_leaf_pointers(document, "/buildingBlocks/parent"),
            (
                "/buildingBlocks/parent/0",
                "/buildingBlocks/parent/2/then/0",
                "/buildingBlocks/parent/2/otherwise/0",
                "/buildingBlocks/parent/3",
            ),
        )


if __name__ == "__main__":
    unittest.main()
