from __future__ import annotations

import copy
import json
import tempfile
import unittest
from pathlib import Path

from packages.packager.branch_flush import (
    BranchFlushAudit,
    audit_branch_flush,
    branch_flush_template,
    build_branch_flush_inventory,
    classify_branch_flush_window,
    inventory_digest,
    load_story_documents,
    scan_branch_flush_candidates,
)
from packages.packager.core import ImportValidationError
from packages.packager.branch_bindings import _branch_captures
from packages.packager.branch_bindings import branch_flush_template_original


class BranchFlushTests(unittest.TestCase):
    PROJECT_ROOT = Path(__file__).resolve().parents[1]
    SOURCE_ROOT = PROJECT_ROOT / "localization" / "source"
    INVENTORY_PATH = PROJECT_ROOT / "localization" / "body-branch-flush-v1-inventory.json"

    def test_current_ast_is_the_complete_unique_candidate_universe(self):
        documents = load_story_documents(self.SOURCE_ROOT)
        inventory = json.loads(self.INVENTORY_PATH.read_text(encoding="utf-8"))
        candidates = scan_branch_flush_candidates(documents)
        audit = audit_branch_flush(documents, inventory)
        identities = [
            (item.document, item.source_pointer, item.window)
            for item in (*audit.accepted, *audit.excluded)
        ]

        self.assertEqual(sum(audit.coverage.values()), len(candidates))
        self.assertEqual(len(identities), len(candidates))
        self.assertEqual(len(set(identities)), len(candidates))
        fresh = build_branch_flush_inventory(documents, inventory)
        self.assertEqual(fresh["summary"], audit.coverage)
        self.assertIsInstance(audit.inventory_drift, tuple)
        accepted_identities = identities[: len(audit.accepted)]
        excluded_identities = identities[len(audit.accepted) :]
        self.assertEqual(accepted_identities, sorted(accepted_identities))
        self.assertEqual(excluded_identities, sorted(excluded_identities))
        self.assertEqual(
            {(item.document, item.source_pointer, item.window) for item in audit.accepted},
            {
                (raw["document"], raw["source_pointer"], tuple(raw["window"]))
                for raw in fresh["accepted"]
            },
        )

    def test_current_source_matches_frozen_v1_candidate_authority_exactly(self):
        documents = load_story_documents(self.SOURCE_ROOT)
        frozen = json.loads(self.INVENTORY_PATH.read_text(encoding="utf-8"))

        candidates = scan_branch_flush_candidates(documents)
        candidate_identities = {
            (item.document, item.source_pointer, item.window)
            for item in candidates
        }
        frozen_identities = {
            (raw["document"], raw["source_pointer"], tuple(raw["window"]))
            for label in ("accepted", "excluded")
            for raw in frozen[label]
        }
        self.assertEqual(candidate_identities, frozen_identities)

        current = build_branch_flush_inventory(documents, frozen)
        self.assertEqual(current["summary"], frozen["summary"])
        self.assertEqual(
            {
                (raw["document"], raw["source_pointer"], tuple(raw["window"]))
                for raw in current["accepted"]
            },
            {
                (raw["document"], raw["source_pointer"], tuple(raw["window"]))
                for raw in frozen["accepted"]
            },
        )
        self.assertEqual(
            {
                (raw["document"], raw["source_pointer"], tuple(raw["window"]))
                for raw in current["excluded"]
            },
            {
                (raw["document"], raw["source_pointer"], tuple(raw["window"]))
                for raw in frozen["excluded"]
            },
        )

    def test_unknown_and_effectful_controls_cannot_become_frozen_accepted(self):
        controls = (
            ({"func": "Unknown", "params": []}, False, True),
            ({"buildingBlock": "mutating", "params": {}}, False, True),
            ({"get": "state"}, False, False),
            ({"mysteryControl": "next"}, False, False),
            ({"action": "Map", "func": "Unknown"}, True, True),
        )
        for control, is_candidate, is_unsafe in controls:
            with self.subTest(control=control):
                document = {
                    "stitches": {
                        "x": {
                            "content": [
                                "before",
                                {
                                    "condition": control,
                                    "then": ["yes"],
                                    "otherwise": ["no"],
                                },
                            ]
                        }
                    }
                }
                candidates = scan_branch_flush_candidates({"s1": document})
                self.assertEqual(bool(candidates), is_candidate)
                if is_unsafe:
                    with self.assertRaisesRegex(ImportValidationError, "unsafe"):
                        classify_branch_flush_window(document, "/stitches/x/content", [0, 2])

    def test_real_nonzero_windows_keep_absolute_root_and_condition_indices(self):
        documents = load_story_documents(self.SOURCE_ROOT)
        inventory = json.loads(self.INVENTORY_PATH.read_text(encoding="utf-8"))
        audit = audit_branch_flush(documents, inventory)
        accepted = {
            (item.document, item.source_pointer): item for item in audit.accepted
        }

        cases = (
            ("s1", "/stitches/par356/stitches/intro/content", 1),
            ("s1", "/stitches/sendtheruffian/stitches/threat/content", 2),
        )
        for document, pointer, first_index in cases:
            with self.subTest(pointer=pointer):
                paths = [leaf.path for leaf in accepted[(document, pointer)].leaves]
                self.assertEqual(paths[0], f"{pointer}/{first_index}")
                self.assertIn(f"{pointer}/3/then/0", paths)

    def test_real_punctuation_leaf_uses_preceding_visible_text_for_its_token_name(self):
        documents = load_story_documents(self.SOURCE_ROOT)
        inventory = json.loads(self.INVENTORY_PATH.read_text(encoding="utf-8"))
        audit = audit_branch_flush(documents, inventory)
        window = next(
            item
            for item in audit.accepted
            if item.document == "s2"
            and item.source_pointer
            == "/stitches/by_arch_to_barracks/stitches/draw/content"
        )

        original = branch_flush_template_original(window)
        self.assertIn("⟦AndLeaveQuicklyPeriod:07⟧", original)
        self.assertNotIn("⟦ReadableLeaf:07⟧", original)

    def test_old_inventory_drift_is_reported_without_rejecting_current_source(self):
        documents = load_story_documents(self.SOURCE_ROOT)
        inventory = json.loads(self.INVENTORY_PATH.read_text(encoding="utf-8"))
        cases = {}
        duplicate = copy.deepcopy(inventory)
        duplicate["excluded"].insert(1, copy.deepcopy(duplicate["excluded"][0]))
        cases["duplicate"] = duplicate
        missing = copy.deepcopy(inventory)
        missing["excluded"].pop()
        cases["missing"] = missing
        extra = copy.deepcopy(inventory)
        extra_record = copy.deepcopy(extra["excluded"][-1])
        extra_record["document"] = "s3"
        extra["excluded"].append(extra_record)
        cases["extra"] = extra
        fingerprint_drift = copy.deepcopy(inventory)
        fingerprint_drift["excluded"][0]["source_fingerprint"] = "0" * 64
        cases["fingerprint drift"] = fingerprint_drift
        reason_drift = copy.deepcopy(inventory)
        reason_drift["excluded"][0]["reason"] = "invented-reason"
        cases["reason drift"] = reason_drift
        summary_drift = copy.deepcopy(inventory)
        del summary_drift["summary"]
        cases["summary drift"] = summary_drift
        baseline = audit_branch_flush(documents, inventory)
        for name, candidate in cases.items():
            with self.subTest(name=name):
                audit = audit_branch_flush(documents, candidate)
                self.assertEqual(audit.accepted, baseline.accepted)
                self.assertEqual(audit.excluded, baseline.excluded)
                self.assertIsInstance(audit.inventory_drift, tuple)

    def test_audit_exposes_current_and_frozen_inventory_digests(self):
        documents = load_story_documents(self.SOURCE_ROOT)
        frozen = json.loads(self.INVENTORY_PATH.read_text(encoding="utf-8"))
        current = build_branch_flush_inventory(documents, frozen)

        audit = audit_branch_flush(documents, frozen)

        self.assertEqual(audit.current_inventory_digest, inventory_digest(current))
        self.assertEqual(audit.frozen_inventory_digest, inventory_digest(frozen))
        self.assertIn("digest", audit.inventory_drift)
        self.assertEqual(
            audit.inventory_diagnostic,
            {
                "current_digest": inventory_digest(current),
                "frozen_digest": inventory_digest(frozen),
                "matched": False,
            },
        )

        source_only = audit_branch_flush(documents)
        self.assertEqual(source_only.current_inventory_digest, inventory_digest(build_branch_flush_inventory(documents)))
        self.assertIsNone(source_only.frozen_inventory_digest)
        self.assertIsNone(source_only.inventory_diagnostic["matched"])

    def test_verification_status_requires_exact_inventory_diagnostics(self):
        documents = load_story_documents(self.SOURCE_ROOT)
        frozen = json.loads(self.INVENTORY_PATH.read_text(encoding="utf-8"))
        current = build_branch_flush_inventory(documents, frozen)

        verified = audit_branch_flush(documents, current)

        self.assertEqual(verified.verification_status, "verified")
        self.assertTrue(verified.verification_passed)

        mutations = {}
        reason_drift = copy.deepcopy(current)
        reason_drift["excluded"][0]["reason"] = "invented-reason"
        mutations["excluded reason"] = reason_drift

        excluded_fingerprint_drift = copy.deepcopy(current)
        excluded_fingerprint_drift["excluded"][0]["source_fingerprint"] = "0" * 64
        mutations["excluded source fingerprint"] = excluded_fingerprint_drift

        accepted_fingerprint_drift = copy.deepcopy(current)
        accepted_fingerprint_drift["accepted"][0]["source_fingerprint"] = "0" * 64
        mutations["accepted source fingerprint"] = accepted_fingerprint_drift

        identity_drift = copy.deepcopy(current)
        identity_drift["excluded"][0]["document"] = "s3"
        mutations["identity"] = identity_drift

        classification_drift = copy.deepcopy(current)
        classification_drift["accepted"][0]["reason"] = "classified-as-excluded"
        classification_drift["excluded"].append(classification_drift["accepted"].pop(0))
        mutations["classification"] = classification_drift

        count_drift = copy.deepcopy(current)
        count_drift["excluded"].pop()
        mutations["count"] = count_drift

        for name, candidate in mutations.items():
            with self.subTest(name=name):
                audit = audit_branch_flush(documents, candidate)
                self.assertEqual(audit.verification_status, "unresolved")
                self.assertFalse(audit.verification_passed)

    def test_verification_status_is_fail_closed_when_inventory_digests_disagree(self):
        audit = BranchFlushAudit(
            accepted=(),
            excluded=(),
            inventory_drift=(),
            current_inventory_digest="current",
            frozen_inventory_digest="frozen",
        )

        self.assertEqual(audit.verification_status, "unresolved")
        self.assertFalse(audit.verification_passed)

    def test_missing_frozen_reason_or_fingerprint_is_unresolved(self):
        documents = load_story_documents(self.SOURCE_ROOT)
        frozen = json.loads(self.INVENTORY_PATH.read_text(encoding="utf-8"))
        current = build_branch_flush_inventory(documents, frozen)

        missing_reason = copy.deepcopy(current)
        del missing_reason["excluded"][0]["reason"]
        missing_fingerprint = copy.deepcopy(current)
        del missing_fingerprint["excluded"][0]["source_fingerprint"]

        for name, candidate in (
            ("missing reason", missing_reason),
            ("missing fingerprint", missing_fingerprint),
        ):
            with self.subTest(name=name):
                audit = audit_branch_flush(documents, candidate)
                self.assertEqual(audit.verification_status, "unresolved")
                self.assertFalse(audit.verification_passed)

    def test_story_loader_never_falls_back_to_a_sibling_reference_ast(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            source = root / "localization" / "source"
            source.mkdir(parents=True)
            sibling = root / "unpacked" / "s1_stub"
            sibling.mkdir(parents=True)
            (sibling / "Sorcery1Reference.json").write_text("{}", encoding="utf-8")

            with self.assertRaisesRegex(Exception, "Sorcery1.json"):
                load_story_documents(source)

    def test_accepts_nested_read_only_condition_and_exposes_only_leaf_tokens(self):
        document = {
            "stitches": {
                "by_arch_to_barracks": {
                    "stitches": {
                        "draw": {
                            "content": [
                                "You ",
                                {
                                    "condition": {"func": "FlagIsSet", "params": ["seen"]},
                                    "then": ["draw ", {"condition": {"get": "brave"}, "then": ["now"]}],
                                    "otherwise": ["wait"],
                                },
                                ".",
                            ]
                        }
                    }
                }
            }
        }
        window = classify_branch_flush_window(
            document, "/stitches/by_arch_to_barracks/stitches/draw/content", [0, 3]
        )
        template = branch_flush_template(window)
        self.assertTrue(template.original.startswith("⟦You:01⟧"))
        self.assertNotIn("FlagIsSet", template.original)
        self.assertNotIn("divert", template.original)

    def test_rejects_mutation_non_tail_divert_unknown_and_recursive_building_blocks(self):
        cases = {
            "action": {"action": "Map"},
            "doFuncs": {"doFuncs": []},
            "set": {"set": ["x", 1]},
            "return": {"return": 1},
            "option": {"option": "go"},
            "non-tail divert": [{"divert": "next"}, "text"],
            "unknown function": {"condition": {"func": "NotFrozen", "params": []}, "then": ["text"]},
            "recursive building block": {"condition": {"buildingBlock": "loop", "params": {}}, "then": ["text"]},
        }
        for name, node in cases.items():
            with self.subTest(name=name):
                content = node if isinstance(node, list) else ["before", node, "after"]
                document = {"stitches": {"x": {"content": content}}, "buildingBlocks": {"loop": [{"return": {"buildingBlock": "loop", "params": {}}}]}}
                with self.assertRaisesRegex(Exception, "unsafe"):
                    classify_branch_flush_window(document, "/stitches/x/content", [0, len(content)])

    def test_conditions_require_expression_mappings_and_exact_get_shape(self):
        cases = {
            "scalar predicate": "state",
            "empty predicate": {},
            "get mixed with set": {"get": "state", "set": ["state", True]},
            "unknown predicate mapping": {"unknown": "state"},
            "building block mixed with set": {
                "buildingBlock": "pure",
                "params": {},
                "set": ["state", True],
            },
        }
        for name, predicate in cases.items():
            with self.subTest(name=name):
                document = {
                    "stitches": {
                        "x": {
                            "content": [
                                "before",
                                {"condition": predicate, "then": ["yes"], "otherwise": ["no"]},
                                "after",
                            ]
                        }
                    },
                    "buildingBlocks": {
                        "pure": [{"return": {"func": "NotEquals", "params": [{"get": "state"}, 0]}}]
                    },
                }
                with self.assertRaisesRegex(Exception, "unsafe"):
                    classify_branch_flush_window(document, "/stitches/x/content", [0, 3])

    def test_read_only_building_block_condition_accepts_mapping_values_and_not_equals(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before",
                        {
                            "condition": {
                                "buildingBlock": "pure",
                                "params": {"value": {"get": "state"}},
                            },
                            "then": ["yes"],
                            "otherwise": ["no"],
                        },
                        "after",
                    ]
                }
            },
            "buildingBlocks": {
                "pure": [{"return": {"func": "NotEquals", "params": [{"get": "value"}, 0]}}]
            },
        }

        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 3])

        self.assertEqual([leaf.text for leaf in window.leaves], ["before", "yes", "no", "after"])

    def test_named_building_block_parameters_are_checked_by_values_only(self):
        """Parameter names are Ink bindings, not expression nodes."""
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before",
                        {
                            "condition": {
                                "buildingBlock": "pure",
                                "params": {"set": {"get": "state"}},
                            },
                            "then": ["yes"],
                            "otherwise": ["no"],
                        },
                        "after",
                    ]
                }
            },
            "buildingBlocks": {
                "pure": [{"return": {"func": "NotEquals", "params": [{"get": "value"}, 0]}}]
            },
        }

        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 3])

        self.assertEqual([leaf.text for leaf in window.leaves], ["before", "yes", "no", "after"])

    def test_tail_divert_is_locked_exit_not_a_leaf_token(self):
        document = {"stitches": {"x": {"content": ["hello", {"divert": "done"}]}}}
        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 2])
        self.assertEqual(window.tail_diverts, ("done",))
        self.assertEqual([leaf.text for leaf in window.leaves], ["hello"])
        self.assertEqual(window.branch_paths, ("root",))

    def test_leafless_tail_divert_branch_stays_in_frontier_without_a_leaf(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before",
                        {
                            "condition": {"get": "flag"},
                            "then": [{"divert": "left-exit"}],
                            "otherwise": ["fallback", {"divert": "right-exit"}],
                        },
                    ]
                }
            }
        }

        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 2])

        self.assertEqual([leaf.text for leaf in window.leaves], ["before", "fallback"])
        self.assertEqual(
            window.branch_paths,
            ("root", "root/otherwise", "root/then"),
        )
        self.assertEqual(
            [(item.branch, item.destination) for item in window.branch_tail_diverts],
            [
                ("root/then", "left-exit"),
                ("root/otherwise", "right-exit"),
            ],
        )

    def test_br_literal_is_a_leaf_boundary_and_never_a_control_node(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before",
                        {
                            "condition": {"get": "flag"},
                            "then": ["<br><br>", {"divert": "done"}],
                            "otherwise": ["fallback"],
                        },
                    ]
                }
            }
        }

        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 2])

        self.assertEqual(
            [(leaf.branch, leaf.text) for leaf in window.leaves],
            [("root", "before"), ("root/then", "<br><br>"), ("root/otherwise", "fallback")],
        )
        self.assertEqual(window.branch_paths, ("root", "root/otherwise", "root/then"))
        self.assertEqual(window.branch_tail_diverts[0].branch, "root/then")

    def test_read_only_variable_branch_keeps_following_strings_in_the_same_window(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before ",
                        {
                            "condition": {"get": "visible"},
                            "then": ["yes"],
                            "otherwise": ["no"],
                        },
                        " after",
                    ]
                }
            }
        }

        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 3])

        self.assertEqual(
            [leaf.text for leaf in window.leaves],
            ["before ", "yes", "no", " after"],
        )
        self.assertEqual(window.branch_paths, ("root", "root/otherwise", "root/then"))

    def test_following_sibling_cannot_cross_a_nested_tail_divert(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before ",
                        {
                            "condition": {"get": "outer"},
                            "then": [
                                "chosen",
                                {"divert": "left-exit"},
                            ],
                            "otherwise": ["fallback"],
                        },
                        " after",
                    ]
                }
            }
        }

        with self.assertRaisesRegex(ImportValidationError, "unsafe"):
            classify_branch_flush_window(document, "/stitches/x/content", [0, 3])

    def test_nested_tail_divert_cannot_be_hidden_before_a_branch_sibling(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before ",
                        {
                            "condition": {"get": "outer"},
                            "then": [
                                "outer ",
                                {
                                    "condition": {"get": "inner"},
                                    "then": ["left", {"divert": "left-exit"}],
                                    "otherwise": ["right"],
                                },
                                "after",
                            ],
                            "otherwise": ["fallback"],
                        },
                    ]
                }
            }
        }

        with self.assertRaisesRegex(ImportValidationError, "unsafe"):
            classify_branch_flush_window(document, "/stitches/x/content", [0, 2])

    def test_nested_terminal_branches_keep_only_their_source_tail_diverts(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "common",
                        {
                            "condition": {"get": "outer"},
                            "then": ["left", {"divert": "left-exit"}],
                            "otherwise": [
                                "outer-else",
                                {
                                    "condition": {"get": "inner"},
                                    "then": ["inner", {"divert": "inner-exit"}],
                                    "otherwise": ["no-exit"],
                                },
                            ],
                        },
                    ]
                }
            }
        }

        window = classify_branch_flush_window(
            document, "/stitches/x/content", [0, 2]
        )

        self.assertEqual(
            [
                (item.branch, item.path, item.destination)
                for item in window.branch_tail_diverts
            ],
            [
                (
                    "root/then",
                    "/stitches/x/content/1/then/1",
                    "left-exit",
                ),
                (
                    "root/otherwise/then",
                    "/stitches/x/content/1/otherwise/1/then/1",
                    "inner-exit",
                ),
            ],
        )
        branches = {
            item["branch"]: item["tail_diverts"]
            for item in _branch_captures(window)
        }
        self.assertEqual(
            branches["root/then"],
            [
                {
                    "path": "/stitches/x/content/1/then/1",
                    "destination": "left-exit",
                }
            ],
        )
        self.assertEqual(
            branches["root/otherwise/then"],
            [
                {
                    "path": "/stitches/x/content/1/otherwise/1/then/1",
                    "destination": "inner-exit",
                }
            ],
        )
        self.assertEqual(branches["root/otherwise/otherwise"], [])

    def test_empty_branches_are_declared_without_creating_empty_leaf_slots(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before",
                        {
                            "condition": {"get": "flag"},
                            "then": [],
                            "otherwise": ["after"],
                        },
                    ]
                }
            }
        }

        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 2])

        self.assertEqual([leaf.text for leaf in window.leaves], ["before", "after"])
        self.assertEqual(window.branch_paths, ("root", "root/otherwise", "root/then"))
        self.assertNotIn("", [leaf.text for leaf in window.leaves])
        self.assertEqual(
            branch_flush_template(window).original,
            "⟦Before:01⟧⟦After:02⟧",
        )
        captures = _branch_captures(window)
        self.assertEqual(
            {item["branch"] for item in captures},
            {"root/otherwise", "root/then"},
        )

    def test_empty_string_branch_is_metadata_only_and_never_a_slot(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before",
                        {
                            "condition": {"get": "flag"},
                            "then": [""],
                            "otherwise": ["after"],
                        },
                    ]
                }
            }
        }

        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 2])

        self.assertEqual([leaf.text for leaf in window.leaves], ["before", "after"])
        self.assertEqual(window.branch_paths, ("root", "root/otherwise", "root/then"))
        self.assertEqual(
            [capture["branch"] for capture in _branch_captures(window)],
            ["root/otherwise", "root/then"],
        )

    def test_candidate_scan_uses_only_the_four_frozen_control_keys(self):
        controls = (
            ("action", {"action": "Map"}, True),
            ("divert", {"divert": "next"}, True),
            ("doFuncs", {"doFuncs": []}, True),
            ("return", {"return": 1}, True),
            ("set", {"set": ["flag", True]}, False),
            ("option", {"option": "next"}, False),
            ("control", {"control": "next"}, False),
            ("get", {"get": "flag"}, False),
            ("func", {"func": "Unknown", "params": []}, False),
            ("buildingBlock", {"buildingBlock": "pure", "params": {}}, False),
            ("unknown", {"mysteryControl": "next"}, False),
        )
        for name, control, expected in controls:
            with self.subTest(name=name):
                document = {
                    "stitches": {
                        "x": {
                            "content": [
                                "before",
                                {
                                    "condition": control,
                                    "then": ["yes"],
                                    "otherwise": ["no"],
                                },
                            ]
                        }
                    }
                }
                candidates = scan_branch_flush_candidates({"s1": document})
                expected_candidates = [("/stitches/x/content", (0, 2))] if expected else []
                self.assertEqual(
                    [(item.source_pointer, item.window) for item in candidates],
                    expected_candidates,
                )

    def test_leafless_tail_divert_is_provable_from_an_inherited_capture(self):
        document = {
            "stitches": {
                "x": {
                    "content": [
                        "before",
                        {
                            "condition": {"get": "flag"},
                            "then": [{"divert": "left-exit"}],
                            "otherwise": ["fallback", {"divert": "right-exit"}],
                        },
                    ]
                }
            }
        }

        window = classify_branch_flush_window(document, "/stitches/x/content", [0, 2])
        captures = _branch_captures(window)

        self.assertEqual(
            [(item["branch"], item["tail_diverts"]) for item in captures],
            [
                ("root/otherwise", [{"path": "/stitches/x/content/1/otherwise/1", "destination": "right-exit"}]),
                ("root/then", [{"path": "/stitches/x/content/1/then/0", "destination": "left-exit"}]),
            ],
        )


if __name__ == "__main__":
    unittest.main()
