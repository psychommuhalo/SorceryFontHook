from __future__ import annotations

import unittest

from packages.packager.primitives import ImportValidationError, resolve_pointer
from packages.packager.render_inventory import _unregistered_document_candidates
from packages.packager.source_window_ir import (
    SourceWindowIR,
    execution_path,
    visible_expression,
    walk_source,
)


class SourceWindowIRTests(unittest.TestCase):
    def test_window_keeps_absolute_pointers_and_empty_literal_segments(self):
        path = "/stitches/a~1b~0c"
        source = {"stitches": {"a/b~c": ["skip", {"tag": ["A"]}, " ", "", {"cycle": ["B"]}]}}
        window = SourceWindowIR.from_document(source, path, (1, 5))
        self.assertEqual(window.window, (1, 5))
        self.assertEqual([item.index for item in window.items], [1, 2, 3, 4])
        self.assertEqual([item.json_pointer for item in window.items], [f"{path}/{index}" for index in range(1, 5)])
        self.assertEqual(
            [[(item.json_pointer, item.value) for item in run] for run in window.literal_segments],
            [[], [(f"{path}/2", " "), (f"{path}/3", "")], []],
        )
        for item in window.items:
            self.assertIs(resolve_pointer(source, item.json_pointer), item.value)

    def test_window_rejects_invalid_bounds_and_stale_coordinates(self):
        source = {"text": ["literal"], "scalar": "literal"}
        for pointer, bounds in (
            ("/text", (False, 1)), ("/text", (0, 0)), ("/text", (0, 2)),
            ("/scalar", (0, 1)), ("/missing", (0, 1)), ("/text~2", (0, 1)),
        ):
            with self.subTest(pointer=pointer, bounds=bounds), self.assertRaises(ImportValidationError):
                SourceWindowIR.from_document(source, pointer, bounds)

    def test_traversal_and_execution_path_distinguish_mapping_names_from_indices(self):
        source = {"1": {"otherwise": "no", "condition": {"get": "x"}, "then": [{"cycle": ["yes"]}]}}
        nodes = list(walk_source(source))
        self.assertEqual([node.json_pointer for node in nodes[:4]], ["", "/1", "/1/otherwise", "/1/condition"])
        self.assertEqual(nodes[-1].path, ("1", "then", 0, "cycle", 0))
        self.assertEqual(nodes[-1].ordinal, (0, 2, 0, 0, 0))
        self.assertEqual(execution_path(source, nodes[-1].json_pointer), "root/then/cycle/0")
        with self.assertRaises(ImportValidationError):
            execution_path(source, "/1/then/00")

    def test_expression_styles_preserve_empty_arms_tags_and_opaque_nodes(self):
        source = ["X", {"condition": "flag", "then": ["", {"tag": ["", "A"]}]}, {"buildingBlock": "B"}]
        self.assertEqual(visible_expression(source), "X{[∅|A]|}")
        self.assertEqual(visible_expression(source, representative=True), "X[A]")
        self.assertEqual(
            visible_expression(source, ("stitches", "x"), empty_condition_arm="∅", opaque_text=lambda node, path:
                               "{BuildingBlock:B}" if path == ("stitches", "x", 2) else None),
            "X{[∅|A]|∅}{BuildingBlock:B}",
        )
        self.assertEqual(visible_expression({"condition": {"get": "x"}, "then": "yes"}), "{yes|}")
        self.assertEqual(visible_expression({"condition": {"get": "x"}, "then": "yes"},
                                            expression_conditions=False), "")

    def test_inventory_distinguishes_array_slots_from_mapping_children(self):
        source = {"array": ["lead", {"tag": ["A"]}], "map": {"0": {"tag": ["B"]}}, "a/b~": [{"cycle": [], "extra": "C"}]}
        candidates = _unregistered_document_candidates("story", source, "draft", set())
        self.assertEqual(
            [(item.source_pointer, item.primary_reason) for item in candidates],
            [("/array", "single-direct-dynamic-node"), ("/map/0", "standalone-known-dynamic-object"),
             ("/a~1b~0", "barrier-unknown-node")],
        )
