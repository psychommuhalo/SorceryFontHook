import hashlib
import json
import unittest
from dataclasses import replace
from types import SimpleNamespace

from packages.template_lab.body_boundary_templates import BodySlot, BodyTemplateCandidate, BodyWindowIdentity
from packages.template_lab.body_candidate_graph import build_body_candidate_graph
from packages.packager.core import ImportValidationError
from packages.template_lab.source_facts import analyze_source_facts
from packages.packager.structured_templates import canonical_structure_fingerprint


def candidate(document="s1", pointer="/x", window=(0, 2), *, source="static", children=()):
    identity = BodyWindowIdentity(document, pointer, window, "root")
    slot = BodySlot(1, "tok", f"{pointer}/0", "cycle", False, "{x}")
    return BodyTemplateCandidate(identity, "sequence-window", "sequence", document, "story.json", "k", "o", "e", "a" * 64, "b" * 64, "d" * 64, (slot,), tuple(children))


def candidate_with_slot(document, pointer, window, slot_pointer, *, execution_path="root", children=(), category="sequence"):
    identity = BodyWindowIdentity(document, pointer, tuple(window), execution_path)
    slot = BodySlot(1, "tok", slot_pointer, "cycle", False, "{x}")
    return BodyTemplateCandidate(
        identity, "sequence-window", category, document, "story.json", "k", "o", "e",
        "a" * 64, "b" * 64, "d" * 64, (slot,), tuple(children)
    )


class BodyCandidateGraphTests(unittest.TestCase):
    def test_raw_candidate_identity_must_match_source_facts_window_and_path(self):
        source = {
            "stitches": {
                "demo": {"content": ["fixed ", {"cycle": ["a", "b"]}]}
            },
            "buildingBlocks": {},
        }
        facts = analyze_source_facts(
            source,
            document_id="s1",
            relative_path="Sorcery1/body.json",
        )
        candidate = candidate_with_slot(
            "s1",
            "/stitches/demo/content",
            (0, 1),
            "/stitches/demo/content/0",
            execution_path="root/then",
        )

        with self.assertRaisesRegex(
            ImportValidationError,
            r"source-facts identity mismatch.*window=\[0, 1\].*execution_path=root/then",
        ):
            build_body_candidate_graph(
                {"candidates": (candidate,)},
                {},
                {},
                {},
                source_tree_sha256="d" * 64,
                source_documents={"s1": source},
                source_facts={"s1": facts},
            )

    def test_sequence_view_preserves_nested_and_shared_leaf_ownership(self):
        leaf = candidate_with_slot(
            "s2", "/root/branch/shared/then", (0, 1), "/root/branch/shared/then/0",
            execution_path="root/then", category="nested-review",
        )
        first = candidate_with_slot(
            "s2", "/root", (0, 1), "/root/branch/shared",
            category="render-window", children=(leaf.identity,),
        )
        second = candidate_with_slot(
            "s2", "/root/branch", (0, 1), "/root/branch/shared", execution_path="root/then",
            category="nested-review", children=(leaf.identity,),
        )

        graph = build_body_candidate_graph(
            {}, {},
            {"render_window_templates": (first,), "nested_review_templates": (second, leaf)},
            {}, source_tree_sha256="d" * 64,
        )
        view = graph.sequence_view

        self.assertEqual(view.physical_identities, (first.identity, second.identity, leaf.identity))
        self.assertEqual(view.components, ((first.identity, second.identity, leaf.identity),))
        self.assertEqual(dict(view.edges)[first.identity], (leaf.identity,))
        self.assertEqual(dict(view.edges)[second.identity], (leaf.identity,))
        self.assertEqual(dict(view.edges)[leaf.identity], ())
        self.assertEqual(view.physical_identities.count(leaf.identity), 1)

    def test_physical_order_is_independent_of_discovery_order(self):
        first = candidate("s1", "/a", (0, 1))
        second = candidate("s1", "/b", (0, 1))
        documents = {"s1": {"a": ["x"], "b": ["y"]}}
        forward = build_body_candidate_graph(
            {"candidates": (first, second)}, {}, {}, {},
            source_tree_sha256="d" * 64, source_documents=documents,
        ).sequence_view
        reverse = build_body_candidate_graph(
            {"candidates": (second, first)}, {}, {}, {},
            source_tree_sha256="d" * 64, source_documents=documents,
        ).sequence_view

        expected = (first.identity, second.identity)
        self.assertEqual(forward.physical_identities, expected)
        self.assertEqual(reverse.physical_identities, expected)

    def test_sequence_view_projects_physical_order_from_real_source_ordinals(self):
        child_zero = replace(
            candidate_with_slot("s1", "/root/0", (0, 1), "/root/0/0"),
            source_ordinal=(0, 0),
        )
        child_one = replace(
            candidate_with_slot("s1", "/root/1", (0, 1), "/root/1/0"),
            source_ordinal=(0, 1),
        )
        parent = replace(
            candidate_with_slot(
                "s1", "/root", (0, 2), "/root/1",
                children=(child_zero.identity, child_one.identity),
            ),
            slots=(
                BodySlot(1, "one", "/root/1", "cycle", False, "{one}"),
                BodySlot(2, "zero", "/root/0", "cycle", False, "{zero}"),
            ),
            source_ordinal=(0,),
        )

        graph = build_body_candidate_graph(
            {"candidates": (parent, child_zero, child_one)}, {}, {}, {},
            source_tree_sha256="d" * 64,
        )

        self.assertEqual(
            graph.sequence_view.physical_identities,
            (parent.identity, child_zero.identity, child_one.identity),
        )
        self.assertEqual(
            dict(graph.sequence_view.source_ordinals),
            {
                parent.identity: (0,),
                child_zero.identity: (0, 0),
                child_one.identity: (0, 1),
            },
        )

    def test_equal_source_ordinals_keep_disconnected_components_stable(self):
        candidates = tuple(
            replace(candidate(pointer=f"/component/{name}", window=(0, 1)), source_ordinal=(0,))
            for name in ("a", "b", "m", "z")
        )
        expected = tuple(item.identity for item in candidates)
        for order in (candidates[::-1], candidates[2:] + candidates[:2]):
            graph = build_body_candidate_graph({"candidates": order}, {}, {}, {}, source_tree_sha256="d" * 64)
            self.assertEqual(graph.sequence_view.physical_identities, expected)

    def test_parent_explicitly_referencing_filtered_child_fails_closed(self):
        child = candidate_with_slot(
            "s1", "/root/0", (0, 1), "/root/0/0", category="control-node",
        )
        parent = candidate_with_slot(
            "s1", "/root", (0, 1), "/root/0", children=(child.identity,),
        )

        with self.assertRaises(ImportValidationError):
            build_body_candidate_graph(
                {"candidates": (parent, child)}, {}, {}, {},
                source_tree_sha256="d" * 64,
            )

    def test_roots_follow_joined_source_order_across_classifier_categories(self):
        first = candidate("s1", "/stitches/approach_elvin/content", (0, 1))
        second = candidate("s1", "/stitches/alianna/content", (0, 1))
        documents = {"s1": {"stitches": {
            "approach_elvin": {"content": ["x"]},
            "alianna": {"content": ["y"]},
        }}}
        graph = build_body_candidate_graph(
            {}, {"candidates": (second,)}, {"definition_templates": (first,)}, {},
            source_tree_sha256="d" * 64,
            source_documents=documents,
        )
        self.assertEqual(
            [identity.source_pointer for identity in graph.sequence_view.physical_identities],
            ["/stitches/approach_elvin/content", "/stitches/alianna/content"],
        )

    def test_builds_deterministic_source_only_graph_and_report(self):
        first = candidate("s1", "/x", (0, 2))
        second = candidate("s2", "/y", (0, 1))
        graph = build_body_candidate_graph({"candidates": (first,)}, {"candidates": (second,), "probe_inventory": (1,)}, {"definition_templates": ()}, {"candidates": ()}, source_tree_sha256="d" * 64)
        self.assertEqual(len(graph.records), 2)
        report = graph.to_report()
        self.assertEqual(json.loads(json.dumps(report, ensure_ascii=False)), report)
        self.assertEqual(graph.to_report(), build_body_candidate_graph({"candidates": (first,)}, {"candidates": (second,), "probe_inventory": (1,)}, {"definition_templates": ()}, {"candidates": ()}, source_tree_sha256="d" * 64).to_report())
        self.assertEqual(report["summary"]["records"], 2)

    def test_duplicate_identity_and_slot_conflicts_fail_closed(self):
        same = candidate()
        with self.assertRaises(ValueError):
            build_body_candidate_graph({"candidates": (same,)}, {"candidates": (same,)}, {}, {}, source_tree_sha256="d" * 64)
        overlap = candidate("s1", "/y")
        overlap = BodyTemplateCandidate(overlap.identity, overlap.boundary_kind, overlap.category, overlap.owner, overlap.relative_path, overlap.key, overlap.original, overlap.source_expression, overlap.source_fingerprint, overlap.window_sha256, overlap.source_tree_sha256, (BodySlot(1, "tok", "/x/0", "cycle", False, "{x}"),), overlap.child_identities)
        with self.assertRaises(ValueError):
            build_body_candidate_graph({"candidates": (same,)}, {"candidates": (overlap,)}, {}, {}, source_tree_sha256="d" * 64)

    def test_parent_precedes_explicit_child(self):
        child = candidate("s1", "/x/0/then", (0, 1))
        parent = candidate("s1", "/x", (0, 2), children=(child.identity,))
        graph = build_body_candidate_graph({"candidates": (parent, child)}, {}, {}, {}, source_tree_sha256="d" * 64)
        self.assertEqual(graph.sequence_view.physical_identities, (parent.identity, child.identity))

    def test_overlapping_windows_require_explicit_parent_edge(self):
        left = candidate("s1", "/x", (0, 3))
        right = candidate("s1", "/x", (1, 4))
        with self.assertRaises(ValueError):
            build_body_candidate_graph({"candidates": (left, right)}, {}, {}, {}, source_tree_sha256="d" * 64)

    def test_branch_mapping_is_adapted_to_root_execution_path(self):
        row = {"document": "s1", "source_pointer": "/branch", "window": [0, 1], "original": "hello", "source_expression": "hello", "source_fingerprint": "a" * 64, "window_sha256": "b" * 64, "legacy_identity": ("doc", "/branch", (0, 1))}
        graph = build_body_candidate_graph({}, {}, {}, {"candidates": (row,)}, source_tree_sha256="d" * 64)
        record = graph.records[0]
        self.assertEqual(record.candidate.identity.execution_path, "root")
        self.assertEqual(record.legacy_identity, ("doc", "/branch", (0, 1)))

    def test_branch_parent_precedes_nested_conditional_inferred_from_slot_source(self):
        branch = {
            "document": "s2",
            "source_pointer": "/content",
            "window": [0, 4],
            "slots": [{"absolute_pointer": "/content/3/otherwise/0"}],
        }
        child = candidate_with_slot(
            "s2", "/content/3/otherwise", (0, 1), "/content/3/otherwise/0",
            execution_path="root/otherwise", category="source-only",
        )
        graph = build_body_candidate_graph({}, {"candidates": (child,)}, {}, {"candidates": (branch,)}, source_tree_sha256="d" * 64)
        self.assertEqual(graph.sequence_view.physical_identities, (
            BodyWindowIdentity("s2", "/content", (0, 4), "root"), child.identity,
        ))

    def test_window_offset_conditional_parent_precedes_child(self):
        parent = candidate_with_slot("s1", "/content", (2, 6), "/content/3")
        child = candidate_with_slot(
            "s1", "/content/3/otherwise", (0, 1), "/content/3/otherwise/0",
            execution_path="root/otherwise", category="source-only",
        )
        graph = build_body_candidate_graph({}, {"candidates": (parent, child)}, {}, {}, source_tree_sha256="d" * 64)
        self.assertEqual(graph.sequence_view.physical_identities, (parent.identity, child.identity))

    def test_ambiguous_implicit_parent_fails_closed(self):
        outer = candidate_with_slot("s1", "/root", (0, 4), "/root/3")
        inner = candidate_with_slot("s1", "/root", (1, 5), "/root/3")
        child = candidate_with_slot(
            "s1", "/root/3/5/then", (0, 1), "/root/3/5/then/0",
            execution_path="root/then", category="source-only",
        )
        with self.assertRaises(ValueError):
            build_body_candidate_graph({}, {"candidates": (outer, inner, child)}, {}, {}, source_tree_sha256="d" * 64)

    def test_rootless_self_loop_fails_closed(self):
        loop = candidate("s1", "/loop", (0, 1), children=(BodyWindowIdentity("s1", "/loop", (0, 1), "root"),))
        with self.assertRaises(ValueError):
            build_body_candidate_graph({"candidates": (loop,)}, {}, {}, {}, source_tree_sha256="d" * 64)

    def test_rootless_explicit_cycle_fails_closed(self):
        left_identity = BodyWindowIdentity("s1", "/left", (0, 1), "root")
        right_identity = BodyWindowIdentity("s1", "/right", (0, 1), "root")
        left = candidate("s1", "/left", (0, 1), children=(right_identity,))
        right = candidate("s1", "/right", (0, 1), children=(left_identity,))
        with self.assertRaises(ValueError):
            build_body_candidate_graph({"candidates": (left, right)}, {}, {}, {}, source_tree_sha256="d" * 64)

    def test_branch_token_mismatch_fails_closed_instead_of_infering_edge(self):
        branch = {
            "document": "s2",
            "source_pointer": "/content",
            "window": [0, 4],
            "slots": [{"absolute_pointer": "/content/3/otherwise/0"}],
        }
        mismatched = candidate_with_slot(
            "s2", "/content/3/otherwise", (0, 1), "/content/3/otherwise/0",
            execution_path="root/then", category="source-only",
        )
        with self.assertRaises(ValueError):
            build_body_candidate_graph({}, {"candidates": (mismatched,)}, {}, {"candidates": (branch,)}, source_tree_sha256="d" * 64)

    def test_noncanonical_index_tokens_do_not_infer_edges(self):
        for token in ("01", "١"):
            branch = {
                "document": "s2",
                "source_pointer": "/content",
                "window": [0, 4],
                "slots": [{"absolute_pointer": f"/content/{token}/otherwise/0"}],
            }
            child = candidate_with_slot(
                "s2", f"/content/{token}/otherwise", (0, 1), f"/content/{token}/otherwise/0",
                execution_path="root/otherwise", category="source-only",
            )
            with self.assertRaises(ValueError):
                build_body_candidate_graph({}, {"candidates": (child,)}, {}, {"candidates": (branch,)}, source_tree_sha256="d" * 64)

    def test_mixed_pointer_tokens_have_stable_ordering(self):
        numeric = candidate("s1", "/x/1", (0, 1))
        text = candidate("s1", "/x/a", (0, 1))
        graph = build_body_candidate_graph({"candidates": (text, numeric)}, {}, {}, {}, source_tree_sha256="d" * 64)
        self.assertEqual(graph.sequence_view.physical_identities, (numeric.identity, text.identity))

    def test_resolved_children_are_reported_without_mutating_inputs(self):
        branch = {
            "document": "s2",
            "source_pointer": "/content",
            "window": [0, 4],
            "slots": [{"absolute_pointer": "/content/3/otherwise/0"}],
        }
        child = candidate_with_slot(
            "s2", "/content/3/otherwise", (0, 1), "/content/3/otherwise/0",
            execution_path="root/otherwise", category="source-only",
        )
        graph = build_body_candidate_graph({}, {"candidates": (child,)}, {}, {"candidates": (branch,)}, source_tree_sha256="d" * 64)
        parent_input = graph.records[0].candidate
        self.assertEqual(parent_input.child_identities, ())
        row = next(row for row in graph.to_report()["records"] if row["identity"]["source_pointer"] == "/content")
        self.assertEqual(row["child_identities"], [child.identity.canonical_record])

    def test_explicit_and_implicit_children_merge_uniquely_and_sorted(self):
        explicit = candidate_with_slot("s2", "/content/1/then", (0, 1), "/content/1/then/0", execution_path="root/then", category="source-only")
        inferred = candidate_with_slot("s2", "/content/2/otherwise", (0, 1), "/content/2/otherwise/0", execution_path="root/otherwise", category="source-only")
        parent = candidate_with_slot(
            "s2", "/content", (0, 4), "/content/1/then/0", execution_path="root", children=(explicit.identity,), category="branch"
        )
        parent = BodyTemplateCandidate(
            parent.identity, parent.boundary_kind, parent.category, parent.owner, parent.relative_path, parent.key,
            parent.original, parent.source_expression, parent.source_fingerprint, parent.window_sha256,
            parent.source_tree_sha256,
            (parent.slots[0], BodySlot(2, "tok2", "/content/2/otherwise/0", "cycle", False, "{x}")),
            parent.child_identities,
        )
        graph = build_body_candidate_graph({"candidates": ()}, {"candidates": (explicit, inferred)}, {}, {"candidates": (parent,)}, source_tree_sha256="d" * 64)
        row = next(row for row in graph.to_report()["records"] if row["identity"]["source_pointer"] == "/content")
        self.assertEqual(row["child_identities"], [explicit.identity.canonical_record, inferred.identity.canonical_record])

    def test_implicit_parent_requires_exact_two_token_suffix(self):
        parent = candidate_with_slot("s1", "/content", (0, 4), "/content/3")
        deep_child = candidate_with_slot(
            "s1", "/content/3/foo/otherwise", (0, 1), "/content/3/foo/otherwise/0",
            execution_path="root/otherwise", category="source-only",
        )
        graph = build_body_candidate_graph(
            {}, {"candidates": (deep_child,)}, {}, {"candidates": (parent,)},
            source_tree_sha256="d" * 64,
        )
        parent_row = next(row for row in graph.to_report()["records"] if row["identity"]["source_pointer"] == "/content")
        self.assertEqual(parent_row["child_identities"], [])

    def test_explicit_and_different_implicit_parents_fail_closed(self):
        explicit_parent = candidate_with_slot("s1", "/explicit", (0, 1), "/explicit/0")
        implicit_parent = candidate_with_slot("s1", "/implicit", (0, 4), "/implicit/1")
        child = candidate_with_slot(
            "s1", "/implicit/1/then", (0, 1), "/implicit/1/then/0",
            execution_path="root/then", children=(), category="source-only",
        )
        explicit_parent = BodyTemplateCandidate(
            explicit_parent.identity, explicit_parent.boundary_kind, explicit_parent.category,
            explicit_parent.owner, explicit_parent.relative_path, explicit_parent.key,
            explicit_parent.original, explicit_parent.source_expression, explicit_parent.source_fingerprint,
            explicit_parent.window_sha256, explicit_parent.source_tree_sha256,
            explicit_parent.slots, (child.identity,),
        )
        with self.assertRaises(ValueError):
            build_body_candidate_graph(
                {}, {"candidates": (explicit_parent, implicit_parent, child)}, {}, {},
                source_tree_sha256="d" * 64,
            )

    def test_explicit_and_same_implicit_parent_are_deduplicated(self):
        parent = candidate_with_slot("s1", "/content", (0, 4), "/content/1/then")
        child = candidate_with_slot(
            "s1", "/content/1/then", (0, 1), "/content/1/then/0",
            execution_path="root/then", category="source-only",
        )
        parent = BodyTemplateCandidate(
            parent.identity, parent.boundary_kind, parent.category, parent.owner, parent.relative_path,
            parent.key, parent.original, parent.source_expression, parent.source_fingerprint,
            parent.window_sha256, parent.source_tree_sha256, parent.slots, (child.identity,),
        )
        graph = build_body_candidate_graph(
            {"candidates": (parent,)}, {"candidates": (child,)}, {}, {}, source_tree_sha256="d" * 64
        )
        row = next(row for row in graph.to_report()["records"] if row["identity"]["source_pointer"] == "/content")
        self.assertEqual(row["child_identities"], [child.identity.canonical_record])

    def test_child_order_uses_source_ordinals_for_multi_digit_indices(self):
        child_10 = candidate_with_slot(
            "s1", "/root/10/then", (0, 1), "/root/10/then/0", execution_path="root/then", category="source-only"
        )
        child_2 = candidate_with_slot(
            "s1", "/root/2/then", (0, 1), "/root/2/then/0", execution_path="root/then", category="source-only"
        )
        parent_identity = BodyWindowIdentity("s1", "/root", (0, 11), "root")
        parent = BodyTemplateCandidate(
            parent_identity, "sequence-window", "branch", "s1", "story.json", "k", "o", "e",
            "a" * 64, "b" * 64, "d" * 64,
            (
                BodySlot(1, "tok10", "/root", "cycle", False, "{x}"),
                BodySlot(2, "tok2", "/root/2", "cycle", False, "{x}"),
            ),
            (child_10.identity, child_2.identity),
        )
        graph = build_body_candidate_graph(
            {"candidates": (replace(parent, source_ordinal=(0,)),
                            replace(child_10, source_ordinal=(0, 10)),
                            replace(child_2, source_ordinal=(0, 2)))},
            {}, {}, {}, source_tree_sha256="d" * 64,
        )
        self.assertEqual(
            graph.sequence_view.physical_identities,
            (parent_identity, child_2.identity, child_10.identity),
        )

    def test_render_window_and_nested_same_identity_merge_preserving_child_tree(self):
        child = candidate_with_slot(
            "s2", "/content/0/then", (0, 1), "/content/0/then/0",
            execution_path="root/then", category="nested-review",
        )
        render_root = candidate_with_slot(
            "s2", "/content", (0, 2), "/content/0",
            category="render-window", children=(child.identity,),
        )
        nested_root = BodyTemplateCandidate(
            render_root.identity, "nested-render-window", "nested-review",
            render_root.owner, render_root.relative_path, render_root.key,
            render_root.original, render_root.source_expression,
            render_root.source_fingerprint, render_root.window_sha256,
            render_root.source_tree_sha256, render_root.slots,
            (child.identity,),
        )
        graph = build_body_candidate_graph(
            {}, {},
            {"render_window_templates": (render_root,), "nested_review_templates": (nested_root, child)},
            {}, source_tree_sha256="d" * 64,
        )
        self.assertEqual(len(graph.records), 2)
        root = next(item for item in graph.records if item.candidate.identity == render_root.identity)
        self.assertEqual(root.source_kind, "building-block")
        self.assertEqual(root.candidate.child_identities, (child.identity,))

    def test_condition_and_flattened_branch_views_reproject_fixed_prefix_to_one_skeleton(self):
        """A branch view may expose literal siblings as fake leaves.

        The source AST is the independent authority: the first item is fixed
        text and the second item is one condition leaf.  The conditional
        producer already has that direct slot, while the branch producer has
        flattened the condition's selected text and also fabricated a slot for
        the fixed prefix.  Those two views must collapse to one canonical
        occurrence only after the AST projection proves the same source shape.
        """
        identity = BodyWindowIdentity("s1", "/stitches/leave/content", (1, 3), "root")
        source = {
            "stitches": {
                "leave": {
                    "content": [
                        "prefix is outside",
                        "You creep out of the hut. ",
                        {
                            "condition": {"func": "HasRead", "params": [":x"]},
                            "then": ["The fresh uncharred air outside is a relief."],
                        },
                    ]
                }
            }
        }
        source_window = source["stitches"]["leave"]["content"][1:3]
        source_fingerprint = canonical_structure_fingerprint(source_window)
        window_sha256 = hashlib.sha256(
            json.dumps(source_window, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()
        ).hexdigest()
        conditional = BodyTemplateCandidate(
            identity,
            "conditional-render-window",
            "source-only-draft:condition-literals",
            "s1",
            "Sorcery1/body.json",
            "conditional",
            "You creep out of the hut. ⟦FreshAir:01⟧",
            "You creep out of the hut. {The fresh uncharred air outside is a relief.|}",
            source_fingerprint,
            window_sha256,
            "d" * 64,
            (
                BodySlot(
                    1,
                    "⟦FreshAir:01⟧",
                    "/stitches/leave/content/2",
                    "condition",
                    True,
                    "{The fresh uncharred air outside is a relief.|}",
                ),
            ),
        )
        branch = {
            "document": "s1",
            "source_pointer": "/stitches/leave/content",
            "window": [1, 3],
            "original": "⟦Prefix:01⟧⟦FreshAir:02⟧",
            "source_expression": "You creep out of the hut. The fresh uncharred air outside is a relief.",
            "source_fingerprint": source_fingerprint,
            "window_sha256": window_sha256,
            "slots": [
                {
                    "absolute_pointer": "/stitches/leave/content/1",
                    "token": "⟦Prefix:01⟧",
                    "source_expression": "You creep out of the hut. ",
                },
                {
                    "absolute_pointer": "/stitches/leave/content/2/then/0",
                    "token": "⟦FreshAir:02⟧",
                    "source_expression": "The fresh uncharred air outside is a relief.",
                },
            ],
        }
        graph = build_body_candidate_graph(
            {},
            {"candidates": (conditional,)},
            {},
            {"candidates": (branch,)},
            source_tree_sha256="d" * 64,
            source_documents={"s1": source},
        )
        self.assertEqual(len(graph.records), 1)
        merged = graph.records[0].candidate
        self.assertEqual(merged.original, conditional.original)
        self.assertEqual([slot.absolute_pointer for slot in merged.slots], [
            "/stitches/leave/content/2",
        ])

    def test_alianna_overlap_reprojects_from_canonical_candidate_without_source_document(self):
        """Classifier output keeps the AST projection when callers omit the tree.

        The real registry bridge historically calls the graph with the four
        classifier results only.  The conditional candidate is already the
        canonical SourceFacts projection; the branch view supplies descendant
        witnesses plus a pseudo-slot for the fixed prefix.
        """
        pointer = "/stitches/alianna_down_search_or_go/stitches/leave/content"
        identity = BodyWindowIdentity("s1", pointer, (1, 3), "root")
        conditional = BodyTemplateCandidate(
            identity,
            "conditional-render-window",
            "source-only-draft:condition-literals",
            "s1",
            "Sorcery1/body.json",
            "conditional",
            "You creep out of the hut. ⟦TheFreshUncharredAir:01⟧",
            "You creep out of the hut. {The fresh uncharred air outside is a relief.|}",
            "a" * 64,
            "b" * 64,
            "d" * 64,
            (
                BodySlot(
                    1,
                    "⟦TheFreshUncharredAir:01⟧",
                    f"{pointer}/2",
                    "condition",
                    True,
                    "{The fresh uncharred air outside is a relief.|}",
                ),
            ),
        )
        branch = {
            "document": "s1",
            "source_pointer": pointer,
            "window": [1, 3],
            "relative_path": "Sorcery1/body.json",
            "original": "⟦YouCreepOutOf:01⟧⟦TheFreshUncharredAir:02⟧",
            "source_expression": "You creep out of the hut. The fresh uncharred air outside is a relief.",
            "source_fingerprint": "a" * 64,
            "window_sha256": "b" * 64,
            "slots": [
                {"absolute_pointer": f"{pointer}/1", "token": "⟦YouCreepOutOf:01⟧"},
                {"absolute_pointer": f"{pointer}/2/then/0", "token": "⟦TheFreshUncharredAir:02⟧"},
            ],
        }

        graph = build_body_candidate_graph(
            {},
            {"candidates": (conditional,)},
            {},
            {"candidates": (branch,)},
            source_tree_sha256="d" * 64,
        )

        self.assertEqual(len(graph.records), 1)
        merged = graph.records[0].candidate
        self.assertEqual(merged.original, conditional.original)
        self.assertEqual(merged.source_expression, conditional.source_expression)
        self.assertEqual(merged.slots, conditional.slots)

    def test_nested_source_tree_difference_cannot_be_hidden_by_branch_flattening(self):
        """A flattened branch is not mergeable when the source has a child tree."""
        identity = BodyWindowIdentity("s1", "/stitches/sit/content", (0, 2), "root")
        child_identity = BodyWindowIdentity("s1", "/stitches/sit/content/1/then", (0, 2), "root/then")
        source = {
            "stitches": {
                "sit": {
                    "content": [
                        "fixed ",
                        {
                            "condition": {"func": "HasRead", "params": [":x"]},
                            "then": [
                                {
                                    "condition": {"func": "FlagIsSet", "params": ["seen"]},
                                    "then": ["yes"],
                                    "otherwise": ["no"],
                                },
                                ".",
                            ],
                        },
                    ]
                }
            }
        }
        source_window = source["stitches"]["sit"]["content"][0:2]
        source_fingerprint = canonical_structure_fingerprint(source_window)
        window_sha256 = hashlib.sha256(
            json.dumps(source_window, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()
        ).hexdigest()
        conditional = BodyTemplateCandidate(
            identity,
            "conditional-render-window",
            "source-only-draft:condition-literals",
            "s1",
            "Sorcery1/body.json",
            "conditional",
            "fixed ⟦Outer:01⟧",
            "fixed {nested|}",
            source_fingerprint,
            window_sha256,
            "d" * 64,
            (BodySlot(1, "⟦Outer:01⟧", "/stitches/sit/content/1", "condition", True, "{nested|}"),),
            (child_identity,),
        )
        branch = {
            "document": "s1",
            "source_pointer": "/stitches/sit/content",
            "window": [0, 2],
            "original": "⟦Fixed:01⟧⟦Yes:02⟧⟦No:03⟧⟦Dot:04⟧",
            "source_expression": "fixed yesno.",
            "source_fingerprint": source_fingerprint,
            "window_sha256": window_sha256,
            "slots": [
                {"absolute_pointer": "/stitches/sit/content/0", "token": "⟦Fixed:01⟧"},
                {"absolute_pointer": "/stitches/sit/content/1/then/0/then/0", "token": "⟦Yes:02⟧"},
                {"absolute_pointer": "/stitches/sit/content/1/then/0/otherwise/0", "token": "⟦No:03⟧"},
                {"absolute_pointer": "/stitches/sit/content/1/then/1", "token": "⟦Dot:04⟧"},
            ],
        }
        with self.assertRaisesRegex(ValueError, "nested source tree|child identity conflict|child identity is missing"):
            build_body_candidate_graph(
                {},
                {"candidates": (conditional,)},
                {},
                {"candidates": (branch,)},
                source_tree_sha256="d" * 64,
                source_documents={"s1": source},
            )

    def test_branch_superset_with_fixed_boundary_is_filtered_against_conditional_subwindow(self):
        """A branch overlay may start at a fixed paragraph boundary.

        The conditional classifier's subwindow is the canonical template
        occurrence.  The larger branch observation contributes no new dynamic
        source node and must be filtered before slot ownership sees two roots
        claiming the same condition leaf.
        """
        identity = BodyWindowIdentity("s1", "/stitches/wait/content", (3, 5), "root")
        source = {
            "stitches": {
                "wait": {
                    "content": [
                        "before",
                        "before2",
                        "<br><br>",
                        "Another minute. ",
                        {"condition": {"func": "FlagIsSet", "params": ["x"]}, "then": ["A betrayal."]},
                    ]
                }
            }
        }
        source_window = source["stitches"]["wait"]["content"][3:5]
        source_fingerprint = canonical_structure_fingerprint(source_window)
        window_sha256 = hashlib.sha256(
            json.dumps(source_window, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()
        ).hexdigest()
        conditional = BodyTemplateCandidate(
            identity,
            "conditional-render-window",
            "source-only-draft:condition-literals",
            "s1",
            "Sorcery1/body.json",
            "conditional",
            "Another minute. ⟦Betrayal:01⟧",
            "Another minute. {A betrayal.|}",
            source_fingerprint,
            window_sha256,
            "d" * 64,
            (BodySlot(1, "⟦Betrayal:01⟧", "/stitches/wait/content/5", "condition", True, "{A betrayal.|}"),),
        )
        branch = {
            "document": "s1",
            "source_pointer": "/stitches/wait/content",
            "window": [2, 5],
            "original": "⟦Boundary:01⟧⟦Fixed:02⟧⟦Betrayal:03⟧",
            "source_expression": "<br><br>Another minute. A betrayal.",
            "source_fingerprint": canonical_structure_fingerprint(source["stitches"]["wait"]["content"][2:5]),
            "window_sha256": hashlib.sha256(
                json.dumps(source["stitches"]["wait"]["content"][2:5], ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()
            ).hexdigest(),
            "slots": [
                {"absolute_pointer": "/stitches/wait/content/2", "token": "⟦Boundary:01⟧"},
                {"absolute_pointer": "/stitches/wait/content/3", "token": "⟦Fixed:02⟧"},
                {"absolute_pointer": "/stitches/wait/content/4/then/0", "token": "⟦Betrayal:03⟧"},
            ],
        }
        graph = build_body_candidate_graph(
            {},
            {"candidates": (conditional,)},
            {},
            {"candidates": (branch,)},
            source_tree_sha256="d" * 64,
            source_documents={"s1": source},
        )
        self.assertEqual(len(graph.records), 1)
        self.assertEqual(graph.records[0].candidate.identity, identity)

    def test_branch_overlap_with_conditional_subwindow_is_filtered_without_duplicate_leaf(self):
        """A branch window whose slots are all covered by a conditional view is redundant."""
        source = {
            "stitches": {
                "wait": {
                    "content": [
                        "fixed ",
                        {"condition": {"func": "FlagIsSet", "params": ["x"]}, "then": ["choice"]},
                        ".",
                    ]
                }
            }
        }
        source_window = source["stitches"]["wait"]["content"][0:2]
        fp = canonical_structure_fingerprint(source_window)
        wh = hashlib.sha256(json.dumps(source_window, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        root = BodyWindowIdentity("s1", "/stitches/wait/content", (0, 2), "root")
        conditional = BodyTemplateCandidate(
            root, "conditional-render-window", "source-only-draft:condition-literals", "s1",
            "Sorcery1/body.json", "conditional", "fixed ⟦Choice:01⟧", "fixed {choice|}", fp, wh,
            "d" * 64, (BodySlot(1, "⟦Choice:01⟧", "/stitches/wait/content/1", "condition", True, "{choice|}"),),
        )
        branch = {
            "document": "s1", "source_pointer": "/stitches/wait/content", "window": [0, 3],
            "original": "⟦Fixed:01⟧⟦Choice:02⟧⟦Period:03⟧", "source_expression": "fixed choice.",
            "source_fingerprint": canonical_structure_fingerprint(source["stitches"]["wait"]["content"][0:3]),
            "window_sha256": hashlib.sha256(json.dumps(source["stitches"]["wait"]["content"][0:3], ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()).hexdigest(),
            "slots": [
                {"absolute_pointer": "/stitches/wait/content/0", "token": "⟦Fixed:01⟧"},
                {"absolute_pointer": "/stitches/wait/content/1/then/0", "token": "⟦Choice:02⟧"},
            ],
        }
        graph = build_body_candidate_graph(
            {}, {"candidates": (conditional,)}, {}, {"candidates": (branch,)},
            source_tree_sha256="d" * 64, source_documents={"s1": source},
        )
        self.assertEqual(len(graph.records), 1)
        self.assertEqual(graph.records[0].candidate.original, conditional.original)

    def test_flattened_branch_root_is_filtered_when_conditional_nested_view_owns_same_source(self):
        """A branch adapter without execution-path metadata must not duplicate a nested root."""
        source = {
            "stitches": {
                "nested": {
                    "content": [
                        "fixed ",
                        {"condition": {"func": "FlagIsSet", "params": ["x"]}, "then": ["value"]},
                    ]
                }
            }
        }
        source_window = source["stitches"]["nested"]["content"]
        fp = canonical_structure_fingerprint(source_window)
        wh = hashlib.sha256(json.dumps(source_window, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        conditional = BodyTemplateCandidate(
            BodyWindowIdentity("s1", "/stitches/nested/content", (0, 2), "root/then"),
            "conditional-render-window", "source-only-draft:condition-literals", "s1",
            "Sorcery1/body.json", "nested", "fixed ⟦Value:01⟧", "fixed {value|}", fp, wh,
            "d" * 64,
            (BodySlot(1, "⟦Value:01⟧", "/stitches/nested/content/1", "condition", True, "{value|}"),),
        )
        branch = {
            "document": "s1", "source_pointer": "/stitches/nested/content", "window": [0, 2],
            "original": "⟦Fixed:01⟧⟦Value:02⟧", "source_expression": "fixed value",
            "source_fingerprint": fp, "window_sha256": wh,
            "slots": [
                {"absolute_pointer": "/stitches/nested/content/0", "token": "⟦Fixed:01⟧"},
                {"absolute_pointer": "/stitches/nested/content/1/then/0", "token": "⟦Value:02⟧"},
            ],
        }
        graph = build_body_candidate_graph(
            {}, {"candidates": (conditional,)}, {}, {"candidates": (branch,)},
            source_tree_sha256="d" * 64, source_documents={"s1": source},
        )
        self.assertEqual(len(graph.records), 1)
        self.assertEqual(graph.records[0].candidate.identity.execution_path, "root/then")

    def test_control_and_no_slot_candidates_are_filtered_without_publication(self):
        control = candidate_with_slot("s1", "/control", (0, 1), "/control/0", category="control-node")
        no_slot_identity = BodyWindowIdentity("s1", "/no-slot", (0, 1), "root")
        no_slot = SimpleNamespace(
            identity=no_slot_identity,
            source_tree_sha256="d" * 64,
            slots=(),
            child_identities=(),
        )
        valid = candidate("s1", "/valid", (0, 1))
        graph = build_body_candidate_graph(
            {}, {},
            {"render_window_templates": (control, no_slot, valid)},
            {}, source_tree_sha256="d" * 64,
        )
        self.assertEqual(
            [item.candidate.identity.source_pointer for item in graph.records],
            ["/valid"],
        )
        self.assertEqual(
            tuple(graph.summaries[field] for field in ("publication_rows", "body_publication_rows", "runtime_layouts", "runtime_runnable", "emitted")),
            (0, 0, 0, 0, 0),
        )

    def test_explicit_child_identity_from_other_document_is_rejected(self):
        child = candidate_with_slot(
            "s2", "/x/0", (0, 1), "/x/0/0",
            execution_path="root/then", category="source-only",
        )
        parent = candidate_with_slot(
            "s1", "/x", (0, 1), "/x/0",
            children=(child.identity,), category="branch",
        )
        with self.assertRaises(ImportValidationError):
            build_body_candidate_graph(
                {"candidates": (parent, child)}, {}, {}, {},
                source_tree_sha256="d" * 64,
            )

    def test_explicit_child_identity_from_other_route_is_rejected(self):
        child = replace(
            candidate_with_slot(
                "s1", "/x/0", (0, 1), "/x/0/0",
                execution_path="root/then", category="source-only",
            ),
            relative_path="other.json",
        )
        parent = candidate_with_slot(
            "s1", "/x", (0, 1), "/x/0",
            children=(child.identity,), category="branch",
        )
        with self.assertRaises(ImportValidationError):
            build_body_candidate_graph(
                {"candidates": (parent, child)}, {}, {}, {},
                source_tree_sha256="d" * 64,
            )

    def test_explicit_child_identity_must_match_parent_slot_ancestry(self):
        child = candidate_with_slot(
            "s1", "/foreign/0", (0, 1), "/foreign/0/0",
            execution_path="root/then", category="source-only",
        )
        parent = candidate_with_slot(
            "s1", "/x", (0, 1), "/x/0",
            children=(child.identity,), category="branch",
        )
        with self.assertRaises(ImportValidationError):
            build_body_candidate_graph(
                {"candidates": (parent, child)}, {}, {}, {},
                source_tree_sha256="d" * 64,
            )

    def test_explicit_child_identity_rejects_parent_slot_outside_source_ancestry(self):
        child = candidate_with_slot(
            "s1", "/foreign/0", (0, 1), "/foreign/0/0",
            execution_path="root/then", category="source-only",
        )
        parent = candidate_with_slot(
            "s1", "/x", (0, 1), "/foreign/0",
            children=(child.identity,), category="branch",
        )
        with self.assertRaises(ImportValidationError):
            build_body_candidate_graph(
                {"candidates": (parent, child)}, {}, {}, {},
                source_tree_sha256="d" * 64,
            )


if __name__ == "__main__":
    unittest.main()
