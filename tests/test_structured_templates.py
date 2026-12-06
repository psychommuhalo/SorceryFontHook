from __future__ import annotations

import copy
import json
import re
import unittest
from types import MappingProxyType
from pathlib import Path

import packages.packager.structured_templates as structured_templates
from packages.packager.structured_templates import (
    SlotSpec,
    TemplateSpec,
    _fixed_shape_eligible,
    _nearest_parent_links,
    _slot_name,
    canonical_structure_fingerprint,
    discover_templates,
    render_template_row,
)


MANTICORE_FIRST = [
    [
        {"tag": ["The monster"]},
        " makes a ",
        {"cycle": ["nasty", "vicious"]},
        " ",
        {"cycle": ["swipe", "slash"]},
        " ",
        {"condition": "Dark", "then": "through the gloom", "otherwise": ""},
        " with its ",
        {"cycle": ["fearsome", ""]},
        " claws, but you ",
        {
            "condition": "Six",
            "then": [
                {"random": ["and", "alongside"]},
                " your ",
                {"random": ["copies", "clones", "five copies"]},
            ],
            "otherwise": "",
        },
        " ",
        {"cycle": ["duck", "stay low"]},
        {"sequence": [" and escape real injury", ""]},
        ".",
    ]
]


MANTICORE_SECOND = [
    [
        {"tag": ["The monster"]},
        " ",
        {"cycle": ["whips", "lashes"]},
        " out with its terrible sting, but you leap ",
        {"cycle": ["aside", "back"]},
        " ",
        {"cycle": ["to safety", "out of harm"]},
        ".",
    ]
]


# The user-visible spell failure sentence is a single pure concat under the
# ``spell_goes_wrong`` BuildingBlock.  Keep this small source fixture here so
# its identity and slot contract cannot silently regress when the full source
# snapshot is regenerated.
SPELL_GOES_WRONG_SENTENCE = [
    "<br><br>",
    "The ",
    {"cycle": ["spell", "magic", "wizardry", "enchantment", "sorcery"]},
    " you ",
    {"cycle": ["attempt", "try", "cast", "attempt to weave", "shape", "trace", "try to cast"]},
    " ",
    {"cycle": ["fails", "goes wrong", "falls apart", "is unsuccessful"]},
    ", leaving you ",
    {"cycle": ["weak", "hurt", "drained"]},
    ".",
]


def _spell_goes_wrong_document() -> dict[str, object]:
    return {
        "buildingBlocks": {
            "spell_goes_wrong": [
                {"doFuncs": [{"set": ["stamina", 0]}]},
                {"cycle": [
                    ["unused alternate"],
                    copy.deepcopy(SPELL_GOES_WRONG_SENTENCE),
                ]},
            ]
        }
    }


def _document(*, side_effect: bool = False) -> dict[str, object]:
    first = copy.deepcopy(MANTICORE_FIRST)
    if side_effect:
        first[0].insert(3, {"action": "Analytic"})
    return {
        "situationContent": {
            "playerDefends": {
                "plays": {"monsterLines": {"weak": [first, copy.deepcopy(MANTICORE_SECOND)]}}
            }
        }
    }


class StructuredTemplateTests(unittest.TestCase):
    def test_selector_child_must_match_its_current_parent_slot(self):
        from dataclasses import replace
        from packages.packager.core import ImportValidationError
        from packages.packager.structured_templates import close_source_template_parent_selection

        doc = {"content": [{"sequence": [[{"tag": ["name"]}, " first"], [{"tag": ["name"]}, " second"]]}]}
        parent, first, second = discover_templates("Sorcery1/FightScenes/assassin_extract.csv.json", "s1-fight-assassin", doc)
        for unbound in (replace(first, parent_slot_number=2), replace(first, source_pointer=second.source_pointer)):
            with self.subTest(child=unbound), self.assertRaises(ImportValidationError):
                close_source_template_parent_selection((parent, unbound, second), (unbound,), doc)

    def test_public_discovery_does_not_retain_the_removed_legacy_concat_helper(self):
        """The public walker owns concat classification now.

        This is the consumer contract for deleting the historical module-level
        helper: discovery still produces the same ordinary template while the
        obsolete helper is no longer part of the module implementation.
        """
        self.assertFalse(hasattr(structured_templates, "_is_template_concat"))
        specs = self.discover(_document())
        self.assertEqual(
            [spec.source_pointer for spec in specs],
            [
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/10/then",
                "/situationContent/playerDefends/plays/monsterLines/weak/1/0",
            ],
        )

    def test_fixed_shape_empty_source_slots_is_not_eligible(self):
        self.assertFalse(_fixed_shape_eligible(["literal"], ()))

    maxDiff = None

    def discover(self, document: object) -> tuple:
        return discover_templates(
            "Sorcery1/FightScenes/manticore_extract.csv.json",
            "s1-fight-manticore",
            document,
        )

    def test_discovers_the_two_approved_manticore_sentences_in_source_order(self):
        document = _document()
        specs = self.discover(document)

        self.assertEqual(
            [spec.source_pointer for spec in specs],
            [
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/10/then",
                "/situationContent/playerDefends/plays/monsterLines/weak/1/0",
            ],
        )
        root, child, second = specs
        self.assertEqual(
            root.key,
            "Sorcery1.manticore.situationContent.playerDefends.plays.monsterLines.weak.0.0.__template__",
        )
        self.assertEqual(
            root.layout_id,
            "s1:manticore:situationContent.playerDefends.plays.monsterLines.weak.0.0",
        )
        self.assertEqual(
            root.canonical_original,
            "⟦TheMonster:01⟧ makes a ⟦Nasty:02⟧ ⟦Swipe:03⟧ ⟦ThroughTheGloom:04⟧ with its "
            "⟦Fearsome:05⟧ claws, but you ⟦AndYourCopies:06⟧ ⟦Duck:07⟧⟦AndEscapeRealInjury:08⟧.",
        )
        self.assertEqual([slot.number for slot in root.slots], list(range(1, 9)))
        self.assertEqual(
            [slot.name for slot in root.slots],
            [
                "TheMonster",
                "Nasty",
                "Swipe",
                "ThroughTheGloom",
                "Fearsome",
                "AndYourCopies",
                "Duck",
                "AndEscapeRealInjury",
            ],
        )
        self.assertEqual(
            [slot.behavior for slot in root.slots],
            ["tag", "cycle", "cycle", "condition: Dark", "cycle", "condition: Six", "cycle", "sequence"],
        )
        self.assertEqual(
            [slot.nullable for slot in root.slots],
            [False, False, False, True, True, True, False, True],
        )
        self.assertEqual(
            [slot.source_pointer for slot in root.slots],
            [
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/0",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/2",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/4",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/6",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/8",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/10",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/12",
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/13",
            ],
        )
        self.assertEqual(root.child_layout_ids, (child.layout_id,))
        self.assertEqual(root.source_child_count, 15)
        self.assertEqual(root.source_slot_indices, (0, 2, 4, 6, 8, 10, 12, 13))
        self.assertFalse(root.fixed_shape_eligible)
        self.assertEqual(root.execution_mode, "late-binding")
        self.assertEqual(child.canonical_original, "⟦And:01⟧ your ⟦Copies:02⟧")
        self.assertEqual([slot.name for slot in child.slots], ["And", "Copies"])
        self.assertEqual(child.parent_layout_id, root.layout_id)
        self.assertEqual(child.parent_slot_number, 6)
        self.assertEqual(child.parent_slot_name, "AndYourCopies")
        self.assertEqual(second.canonical_original, "⟦TheMonster:01⟧ ⟦Whips:02⟧ out with its terrible sting, but you leap ⟦Aside:03⟧ ⟦ToSafety:04⟧.")
        self.assertEqual([slot.runtime_path for slot in root.slots], [slot.source_pointer for slot in root.slots])
        self.assertEqual(document, _document())

    def test_classifies_source_shape_capacity_without_reordering_children(self):
        document = {
            "fixed": ["prefix ", {"cycle": ["middle", "center"]}, " suffix"],
            "late": [{"cycle": ["one", "two"]}, {"sequence": ["three", "four"]}, "."],
        }

        fixed, late = self.discover(document)

        self.assertEqual((fixed.source_child_count, fixed.source_slot_indices), (3, (1,)))
        self.assertTrue(fixed.fixed_shape_eligible)
        self.assertEqual(fixed.execution_mode, "fixed-shape-eligible")
        self.assertEqual((late.source_child_count, late.source_slot_indices), (3, (0, 1)))
        self.assertFalse(late.fixed_shape_eligible)
        self.assertEqual(late.execution_mode, "late-binding")

    def test_dynamic_only_concat_has_multiple_exact_direct_slots_and_is_review_only(self):
        document = {
            "content": [
                {"condition": "left", "then": "left branch", "otherwise": ""},
                {"cycle": ["middle one", "middle two"]},
                {"tag": ["right"]},
            ]
        }

        specs = self.discover(document)
        self.assertEqual([spec.source_pointer for spec in specs], ["/content"])
        spec = specs[0]
        self.assertEqual(spec.execution_mode, "dynamic-only")
        self.assertFalse(spec.fixed_shape_eligible)
        self.assertTrue(spec.source_only)
        self.assertEqual(spec.evidence_scope, "source-only")
        self.assertFalse(spec.runtime_probe_evidence_bound)
        self.assertFalse(spec.runtime_publication_claim)
        self.assertEqual(spec.publication, "review-only")
        self.assertTrue(spec.runtime_probe_required)
        self.assertEqual(spec.runtime_probe_status, "probe-required")
        self.assertEqual(spec.source_only_flags["runtime_probe_status"], "probe-required")
        self.assertEqual(spec.source_slot_indices, (0, 1, 2))
        self.assertEqual(
            [(slot.number, slot.source_pointer) for slot in spec.slots],
            [
                (1, "/content/0"),
                (2, "/content/1"),
                (3, "/content/2"),
            ],
        )
        self.assertEqual(
            spec.canonical_original,
            "⟦LeftBranch:01⟧⟦MiddleOne:02⟧⟦Right:03⟧",
        )

        row = render_template_row(spec)
        self.assertEqual(row.original, spec.canonical_original)
        for token in ("⟦LeftBranch:01⟧", "⟦MiddleOne:02⟧", "⟦Right:03⟧"):
            self.assertEqual(spec.canonical_original.count(token), 1)
            self.assertEqual(row.context.count(token), 1)

    def test_dynamic_only_does_not_cross_option_or_return_control_boundaries(self):
        for control in ("option", "return"):
            with self.subTest(control=control):
                document = {
                    "content": [
                        {"cycle": ["before", "before again"]},
                        {control: ["choice or exit"]},
                        {"condition": "after", "then": "after branch", "otherwise": ""},
                    ]
                }
                specs = self.discover(document)
                self.assertNotIn("/content", [spec.source_pointer for spec in specs])

    def test_dynamic_only_does_not_recurse_through_nested_hard_control(self):
        for control in ("option", "return", "func"):
            with self.subTest(control=control):
                document = {
                    "wrapper": {
                        control: {
                            "content": [
                                {"cycle": ["hidden one", "hidden two"]},
                                {"condition": "hidden", "then": "branch", "otherwise": ""},
                            ]
                        }
                    }
                }
                self.assertEqual(self.discover(document), ())

    def test_expression_condition_is_a_source_only_boundary(self):
        document = {
            "content": [
                {
                    "condition": {
                        "cycle": [["hidden ", {"cycle": ["one", "two"]}, "!"]],
                    },
                    "then": ["left ", {"cycle": ["one", "two"]}, "!"],
                    "otherwise": ["right ", {"cycle": ["three", "four"]}, "!"],
                }
            ]
        }

        specs = self.discover(document)

        self.assertEqual(specs, ())

    def test_expression_condition_is_never_an_ordinary_runtime_root(self):
        document = {
            "content": [
                "prefix ",
                {
                    "condition": {"func": "HasRead", "params": [":seen"]},
                    "then": ["left ", {"cycle": ["one", "two"]}, "!"],
                    "otherwise": ["right ", {"random": ["three", "four"]}, "!"],
                },
            ]
        }

        specs = self.discover(document)

        self.assertNotIn("/content", [spec.source_pointer for spec in specs])
        self.assertEqual(specs, ())

    def test_expression_condition_branch_is_not_hidden_by_a_same_level_string(self):
        document = {
            "content": [
                "prefix ",
                {
                    "condition": {"func": "HasRead", "params": [":seen"]},
                    "then": ["left ", {"cycle": ["one", "two"]}, "!"],
                    "otherwise": ["right ", {"cycle": ["three", "four"]}, "!"],
                },
            ]
        }

        specs = self.discover(document)

        self.assertEqual(specs, ())

    def test_building_block_expression_condition_requires_read_only_predicate_and_pure_branches(self):
        def document(predicate, then=None):
            return {
                "buildingBlocks": {
                    "demo": [
                        {
                            "condition": predicate,
                            "then": then
                            if then is not None
                            else [
                                "left ",
                                {"cycle": ["one", "two"]},
                                " and ",
                                {"random": ["three", "four"]},
                                ".",
                            ],
                            "otherwise": [
                                "right ",
                                {"cycle": ["five", "six"]},
                                " and ",
                                {"random": ["seven", "eight"]},
                                ".",
                            ],
                        }
                    ]
                }
            }

        self.assertEqual(
            [spec.source_pointer for spec in self.discover(document(
                {"func": "GreaterThan", "params": [{"get": "stamina"}, 0]}
            ))],
            ["/buildingBlocks/demo/0/then", "/buildingBlocks/demo/0/otherwise"],
        )
        self.assertEqual(
            self.discover(document({"func": "UnknownOrEffectful", "params": []})),
            (),
        )
        self.assertEqual(
            self.discover(document({"set": ["stamina", 0]})),
            (),
        )
        self.assertEqual(
            [
                spec.source_pointer
                for spec in self.discover(
                    document(
                        {"func": "GreaterThan", "params": [{"get": "stamina"}, 0]},
                        then=[
                            {"return": ["hidden ", {"cycle": ["one", "two"]}, "."]}
                        ],
                    )
                )
            ],
            [
                "/buildingBlocks/demo/0/otherwise",
            ],
        )

    def test_return_and_func_are_legal_single_building_block_definitions(self):
        for name, first, second in (
            ("return", "one", "two"),
            ("func", "three", "four"),
        ):
            with self.subTest(name=name):
                document = {
                    "buildingBlocks": {
                        name: ["prefix ", {"cycle": [first, second]}, "."]
                    }
                }

                specs = self.discover(document)

                self.assertEqual(
                    [spec.source_pointer for spec in specs],
                    [f"/buildingBlocks/{name}"],
                )

    def test_building_blocks_named_return_and_func_remain_discoverable_containers(self):
        document = {
            "buildingBlocks": {
                "return": ["prefix ", {"cycle": ["one", "two"]}, "."],
                "func": ["prefix ", {"random": ["three", "four"]}, "."],
            }
        }

        specs = self.discover(document)

        self.assertEqual(
            [spec.source_pointer for spec in specs],
            ["/buildingBlocks/return", "/buildingBlocks/func"],
        )

    def test_malformed_control_mapping_is_a_fail_closed_barrier(self):
        document = {
            "wrapper": {
                "return": ["hidden ", {"cycle": ["one", "two"]}, "."],
                "unexpected": True,
            }
        }

        self.assertEqual(self.discover(document), ())

    def test_mapping_implementations_are_supported_as_ast_nodes(self):
        document = MappingProxyType(
            {
                "content": [
                    "prefix ",
                    MappingProxyType({"cycle": ["one", "two"]}),
                    ".",
                ]
            }
        )

        specs = self.discover(document)

        self.assertEqual([spec.source_pointer for spec in specs], ["/content"])
        self.assertEqual(specs[0].canonical_original, "prefix ⟦One:01⟧.")

    def test_control_keyword_is_a_stitch_name_inside_the_stitches_container(self):
        # ``return`` is a legal stitch name.  The mapping at ``.../stitches``
        # is a named container, not an AST return node, even when it contains
        # only that one entry.
        document = {
            "stitches": {
                "par89": {
                    "stitches": {
                        "return": {
                            "content": [
                                "A ",
                                {"cycle": ["named", "returned"]},
                                ".",
                            ]
                        }
                    }
                }
            }
        }

        specs = self.discover(document)

        self.assertEqual(
            [spec.source_pointer for spec in specs],
            ["/stitches/par89/stitches/return/content"],
        )

    def test_return_control_node_remains_a_hard_barrier_outside_named_stitch_container(self):
        document = {
            "wrapper": {
                "return": [
                    "control result",
                    {"cycle": ["hidden one", "hidden two"]},
                ]
            }
        }

        self.assertEqual(self.discover(document), ())

    def test_a_single_selector_without_literal_has_one_review_only_owner(self):
        specs = self.discover({"content": [{"cycle": ["one", "two"]}]})
        self.assertEqual([spec.source_pointer for spec in specs], ["/content"])
        self.assertEqual(specs[0].source_slot_indices, (0,))
        self.assertTrue(specs[0].source_only)
        self.assertFalse(specs[0].runtime_publication_claim)

    def test_discovers_the_eleven_source_only_dynamic_parents(self):
        cases = {
            "s1/FightScenes/assassin.json": (
                "/situationContent/opening/plays/monsterLines/weak/0/0/2/otherwise",
            ),
            "s1/FightScenes/manticore.json": (
                "/situationContent/monsterLeads/plays/playerLines/strong/0/0",
                "/situationContent/monsterLeads/plays/playerLines/weak/0/0",
                "/situationContent/monsterLeads/plays/playerLines/weak/1/0",
            ),
            "s1/FightScenes/sightmaster.json": (
                "/situationContent/monstersPlan/plays/monsterLines/defend/0/0",
            ),
            "s2/FightScenes/boat_werewolf.json": (
                "/situationContent/playerDefends/formatStrings/0/0/0",
                "/situationContent/monsterLeads/plays/monsterLines/weak/0/0/9/otherwise",
            ),
            "s2/FightScenes/flayer.json": (
                "/situationContent/monstersPlan/plays/monsterLines/weak/0/0/5/then",
            ),
            "s2/FightScenes/ship_slaver.json": (
                "/situationContent/monsterLeads/plays/monsterLines/weak/0/0/5/sequence/0",
            ),
            "s2/FightScenes/vangorn.json": (
                "/situationContent/opening/plays/monsterLines/strong/0/0/4/otherwise",
                "/situationContent/opening/plays/monsterLines/weak/0/0/2/otherwise",
            ),
        }
        source_root = Path(__file__).resolve().parents[1] / "localization" / "source"
        for relative_path, expected_pointers in cases.items():
            with self.subTest(relative_path=relative_path):
                source_document = json.loads(
                    (source_root / relative_path).read_text(encoding="utf-8")
                )
                stem = Path(relative_path).stem
                document_id = f"{relative_path[:2]}-fight-{stem}"
                specs = discover_templates(relative_path, document_id, source_document)
                by_pointer = {spec.source_pointer: spec for spec in specs}
                for pointer in expected_pointers:
                    spec = by_pointer.get(pointer)
                    self.assertIsNotNone(spec, pointer)
                    assert spec is not None
                    self.assertEqual(spec.execution_mode, "dynamic-only")
                    self.assertTrue(spec.source_only)
                    self.assertEqual(spec.publication, "review-only")
                    self.assertTrue(spec.runtime_probe_required)
                    self.assertGreaterEqual(len(spec.slots), 2)
                    self.assertEqual(
                        len({slot.source_pointer for slot in spec.slots}), len(spec.slots)
                    )

    def test_fingerprint_is_deterministic_and_tracks_ast_structure_not_leaf_wording(self):
        first = copy.deepcopy(MANTICORE_FIRST)
        renamed = copy.deepcopy(MANTICORE_FIRST)
        renamed[0][2]["cycle"][0] = "grim"
        reshaped = copy.deepcopy(MANTICORE_FIRST)
        reshaped[0][2]["cycle"].append("cruel")

        fingerprint = canonical_structure_fingerprint(first)
        self.assertRegex(fingerprint, r"^[0-9a-f]{64}$")
        self.assertEqual(fingerprint, canonical_structure_fingerprint(renamed))
        self.assertNotEqual(fingerprint, canonical_structure_fingerprint(reshaped))

        changed_control = copy.deepcopy(MANTICORE_FIRST)
        changed_control[0][6]["condition"] = "Six"
        self.assertNotEqual(fingerprint, canonical_structure_fingerprint(changed_control))

    def test_rendered_row_is_a_draft_with_canonical_context(self):
        spec = self.discover(_document())[0]
        row = render_template_row(spec)

        self.assertEqual(row.relative_path, spec.relative_path)
        self.assertEqual(row.key, spec.key)
        self.assertEqual(row.original, spec.canonical_original)
        self.assertEqual((row.translation, row.stage), ("", 0))
        self.assertIn("例句：", row.context)
        self.assertIn(
            "完整句子：[The monster] makes a {nasty|vicious} {swipe|slash} "
            "{through the gloom|∅} with its {fearsome|∅} claws, but you "
            "{{and|alongside} your {copies|clones|five copies}|∅} "
            "{duck|stay low}{ and escape real injury|∅}.",
            row.context,
        )
        self.assertIn(
            "⟦AndYourCopies:06⟧ = {{and|alongside} your "
            "{copies|clones|five copies}|∅}",
            row.context,
        )
        self.assertNotIn("子模板：", row.context)
        self.assertNotIn(spec.child_layout_ids[0], row.context)

        child = self.discover(_document())[1]
        child_context = render_template_row(child).context
        self.assertNotIn("父模板：", child_context)
        self.assertNotIn("父槽位：", child_context)
        self.assertIn("⟦And:01⟧ = {and|alongside}", child_context)
        self.assertIn("⟦Copies:02⟧ = {copies|clones|five copies}", child_context)
        self.assertIn("完整句子：[The monster] makes a", child_context)

    def test_rejects_a_concat_that_crosses_an_unsupported_side_effect_but_keeps_its_condition_branch(self):
        specs = self.discover(_document(side_effect=True))
        self.assertEqual(
            [spec.source_pointer for spec in specs],
            [
                "/situationContent/playerDefends/plays/monsterLines/weak/0/0/11/then",
                "/situationContent/playerDefends/plays/monsterLines/weak/1/0",
            ],
        )
        self.assertNotIn(
            "/situationContent/playerDefends/plays/monsterLines/weak/0/0",
            [spec.source_pointer for spec in specs],
        )

    def test_barrier_discovers_pure_condition_branches_without_making_the_condition_a_root(self):
        pure_condition = {
            "condition": "flag",
            "then": ["then ", {"cycle": ["one", "two"]}, "."],
            "otherwise": ["else ", {"random": ["three", "four"]}, "."],
        }
        barriers = {
            "doFuncs": {"doFuncs": []},
            "divert": {"divert": "next"},
            "action": {"action": "Analytic"},
            "set": {"set": ["flag", True]},
            "unknown": {"opaque": ["hidden ", {"cycle": ["one", "two"]}, "."]},
            "recursive_building_block": {
                "buildingBlock": "loop",
                "params": {"nested": ["hidden ", {"cycle": ["one", "two"]}, "."]},
            },
        }

        for name, barrier in barriers.items():
            with self.subTest(barrier=name):
                specs = self.discover({"content": ["outer ", barrier, pure_condition]})
                pointers = [spec.source_pointer for spec in specs]

                self.assertEqual(pointers, ["/content/2/then", "/content/2/otherwise"])
                self.assertNotIn("/content", pointers)
                self.assertNotIn("/content/2", pointers)
                self.assertNotIn("/content/1/opaque", pointers)
                self.assertNotIn("/content/1/params/nested", pointers)

    def test_building_block_is_a_hard_barrier_when_generic_walk_reaches_the_invocation(self):
        # A BB nested in a generic mapping used to fall through the generic
        # dict walker and expose render-looking arrays under ``params``.
        document = {
            "wrapper": {
                "buildingBlock": "opaque",
                "params": {
                    "nested": ["hidden ", {"cycle": ["one", "two"]}, "."],
                },
            }
        }

        self.assertEqual(self.discover(document), ())

    def test_explicit_opaque_building_block_does_not_walk_its_params(self):
        document = {
            "content": [
                "before ",
                {
                    "buildingBlock": "opaque",
                    "params": {
                        "nested": ["hidden ", {"cycle": ["one", "two"]}, "."],
                    },
                },
                " after",
            ]
        }
        evidence = {
            "records": [
                {
                    "boundary_kind": "building-block-invocation",
                    "evidence_scope": "source-only",
                    "runtime_probe_evidence_bound": False,
                    "runtime_publication_claim": False,
                    "building_block_pointer": "/content/1",
                    "target": "opaque",
                }
            ]
        }

        specs = discover_templates(
            "Sorcery1/FightScenes/manticore_extract.csv.json",
            "s1-fight-manticore",
            document,
            opaque_building_block_evidence=evidence,
        )

        self.assertEqual([spec.source_pointer for spec in specs], ["/content"])
        self.assertEqual(specs[0].slots[0].source_pointer, "/content/1")
        self.assertNotIn("/content/1/params/nested", [spec.source_pointer for spec in specs])

    def test_barrier_keeps_recursing_into_pure_random_cycle_and_sequence_children(self):
        for behavior in ("random", "cycle", "sequence"):
            with self.subTest(behavior=behavior):
                specs = self.discover(
                    {
                        "content": [
                            "outer ",
                            {"action": "Analytic"},
                            {behavior: [[f"{behavior} ", {"tag": ["value"]}, "."]]},
                        ]
                    }
                )

                self.assertEqual(
                    [spec.source_pointer for spec in specs], [f"/content/2/{behavior}/0"]
                )
                self.assertNotIn("/content", [spec.source_pointer for spec in specs])

    def test_explicit_opaque_building_block_makes_a_complete_source_only_template(self):
        document = {
            "content": [
                "your picture of the ",
                {
                    "buildingBlock": "CapNth",
                    "params": {"__bbCapNth0": {"get": "picture_number"}},
                },
                " Noble",
                {"cycle": [[" of Kharé"], [" of the city"], [""]]},
            ]
        }
        evidence = {
            "records": [
                {
                    "boundary_kind": "building-block-render-window",
                    "evidence_scope": "source-only",
                    "runtime_probe_evidence_bound": False,
                    "runtime_publication_claim": False,
                    "identity": {
                        "building_blocks": [
                            {"source_pointer": "/content/1", "target": "CapNth"}
                        ]
                    },
                }
            ]
        }

        specs = discover_templates(
            "Sorcery2/Sorcery2.csv.json",
            "s2-reference",
            document,
            opaque_building_block_evidence=evidence,
        )

        self.assertEqual([spec.source_pointer for spec in specs], ["/content"])
        spec = specs[0]
        self.assertEqual(
            spec.canonical_original,
            "your picture of the ⟦CapNth:01⟧ Noble⟦OfKhar:02⟧",
        )
        self.assertEqual(
            spec.full_source_sentence,
            "your picture of the {BuildingBlock:CapNth} Noble{ of Kharé| of the city|∅}",
        )
        self.assertEqual(spec.slots[0].source_pointer, "/content/1")
        self.assertEqual(spec.slots[0].source_expression, "{BuildingBlock:CapNth}")
        self.assertEqual(
            spec.source_only_flags,
            {
                "evidence_scope": "source-only",
                "runtime_probe_evidence_bound": False,
                "runtime_publication_claim": False,
                "source_only": True,
                "publication": "review-only",
            },
        )
        row = render_template_row(spec)
        self.assertIn("完整句子：your picture of the {BuildingBlock:CapNth}", row.context)
        self.assertIn("⟦CapNth:01⟧ = {BuildingBlock:CapNth}", row.context)

    def test_user_spell_failure_sentence_is_one_template_with_four_exact_slots(self):
        specs = discover_templates(
            "Sorcery1/Sorcery1_trans.json.json",
            "s1-reference",
            _spell_goes_wrong_document(),
        )

        matching = [
            spec
            for spec in specs
            if spec.source_pointer == "/buildingBlocks/spell_goes_wrong/1/cycle/1"
        ]
        self.assertEqual(len(matching), 1)
        spec = matching[0]
        self.assertEqual(
            spec.canonical_original,
            "<br><br>The ⟦Spell:01⟧ you ⟦Attempt:02⟧ ⟦Fails:03⟧, leaving you ⟦Weak:04⟧.",
        )
        self.assertEqual(
            spec.full_source_sentence,
            "<br><br>The {spell|magic|wizardry|enchantment|sorcery} you "
            "{attempt|try|cast|attempt to weave|shape|trace|try to cast} "
            "{fails|goes wrong|falls apart|is unsuccessful}, leaving you "
            "{weak|hurt|drained}.",
        )
        self.assertEqual(
            [(slot.number, slot.name, slot.source_pointer) for slot in spec.slots],
            [
                (1, "Spell", "/buildingBlocks/spell_goes_wrong/1/cycle/1/2"),
                (2, "Attempt", "/buildingBlocks/spell_goes_wrong/1/cycle/1/4"),
                (3, "Fails", "/buildingBlocks/spell_goes_wrong/1/cycle/1/6"),
                (4, "Weak", "/buildingBlocks/spell_goes_wrong/1/cycle/1/8"),
            ],
        )
        self.assertEqual(spec.source_child_count, 10)
        self.assertEqual(spec.source_slot_indices, (2, 4, 6, 8))
        row = render_template_row(spec)
        self.assertEqual(row.original, spec.canonical_original)
        self.assertEqual(row.context.count("⟦Spell:01⟧"), 1)
        self.assertEqual(row.context.count("⟦Attempt:02⟧"), 1)
        self.assertEqual(row.context.count("⟦Fails:03⟧"), 1)
        self.assertEqual(row.context.count("⟦Weak:04⟧"), 1)
        self.assertNotIn("leaving you =", row.context)

    def test_user_spell_failure_template_keeps_fixed_text_in_skeleton_when_source_changes(self):
        document = _spell_goes_wrong_document()
        sentence = document["buildingBlocks"]["spell_goes_wrong"][1]["cycle"][1]
        sentence[7] = ", leaving the caster "
        sentence.insert(9, " after the backlash")
        spec = next(
            spec
            for spec in discover_templates(
                "Sorcery1/Sorcery1_trans.json.json", "s1-reference", document
            )
            if spec.source_pointer == "/buildingBlocks/spell_goes_wrong/1/cycle/1"
        )

        self.assertEqual(
            spec.canonical_original,
            "<br><br>The ⟦Spell:01⟧ you ⟦Attempt:02⟧ ⟦Fails:03⟧, "
            "leaving the caster ⟦Weak:04⟧ after the backlash.",
        )
        self.assertEqual(
            [slot.name for slot in spec.slots],
            ["Spell", "Attempt", "Fails", "Weak"],
        )
        self.assertEqual(spec.source_slot_indices, (2, 4, 6, 8))
        self.assertIn("leaving the caster", spec.full_source_sentence)
        self.assertIn("after the backlash", spec.full_source_sentence)

    def test_opaque_evidence_supports_multiple_parameterized_calls_in_one_window(self):
        document = {
            "content": [
                "your ",
                {"buildingBlock": "CapNth", "params": {"n": 1}},
                " picture of the ",
                {"buildingBlock": "CapNth", "params": {"n": 2}},
                " Noble",
            ]
        }
        evidence = {
            "records": [
                {
                    "boundary_kind": "building-block-render-window",
                    "evidence_scope": "source-only",
                    "runtime_probe_evidence_bound": False,
                    "runtime_publication_claim": False,
                    "building_blocks": [
                        {"source_pointer": "/content/1", "target": "CapNth"},
                        {"source_pointer": "/content/3", "target": "CapNth"},
                    ],
                }
            ]
        }

        spec = discover_templates(
            "Sorcery2/Sorcery2.csv.json",
            "s2-reference",
            document,
            opaque_building_block_evidence=evidence,
        )[0]

        self.assertEqual(
            spec.canonical_original,
            "your ⟦CapNth:01⟧ picture of the ⟦CapNth:02⟧ Noble",
        )
        self.assertEqual(
            [slot.source_pointer for slot in spec.slots],
            ["/content/1", "/content/3"],
        )
        self.assertEqual(spec.execution_mode, "source-only-opaque")
        self.assertFalse(spec.fixed_shape_eligible)

    def test_opaque_evidence_is_bound_to_exact_pointer_not_target_name(self):
        document = {
            "safe": ["your picture of the ", {"buildingBlock": "CapNth"}, " Noble"],
            "other": ["another picture of the ", {"buildingBlock": "CapNth"}, " Noble"],
        }
        evidence = {
            "records": [
                {
                    "boundary_kind": "building-block-invocation",
                    "evidence_scope": "source-only",
                    "runtime_probe_evidence_bound": False,
                    "runtime_publication_claim": False,
                    "building_block_pointer": "/safe/1",
                    "target": "CapNth",
                }
            ]
        }

        specs = discover_templates(
            "Sorcery2/Sorcery2.csv.json",
            "s2-reference",
            document,
            opaque_building_block_evidence=evidence,
        )

        self.assertEqual([spec.source_pointer for spec in specs], ["/safe"])
        self.assertEqual(specs[0].slots[0].source_pointer, "/safe/1")

    def test_real_your_particular_picture_accepts_explicit_cap_nth_evidence(self):
        source = Path(__file__).resolve().parents[1] / "localization" / "source" / "s2_stub" / "Sorcery2.json"
        document = json.loads(source.read_text(encoding="utf-8"))
        specs = discover_templates(
            "Sorcery2/Sorcery2.csv.json",
            "s2-reference",
            document,
            opaque_building_block_evidence={
                "records": [
                    {
                        "boundary_kind": "render-window-barrier",
                        "evidence_scope": "source-only",
                        "runtime_probe_evidence_bound": False,
                        "runtime_publication_claim": False,
                        "identity": {
                            "building_blocks": [
                                {
                                    "source_pointer": "/buildingBlocks/your_particular_picture/1",
                                    "target": "CapNth",
                                }
                            ]
                        },
                    }
                ]
            },
        )
        spec = next(
            spec for spec in specs
            if spec.source_pointer == "/buildingBlocks/your_particular_picture"
        )

        self.assertEqual(
            spec.canonical_original,
            " your picture of the ⟦CapNth:01⟧ Noble⟦OfKhar:02⟧",
        )
        self.assertEqual(
            spec.full_source_sentence,
            " your picture of the {BuildingBlock:CapNth} Noble{ of Kharé| of the city|∅}",
        )
        self.assertEqual(spec.slots[0].source_pointer, "/buildingBlocks/your_particular_picture/1")
        self.assertEqual(spec.execution_mode, "source-only-opaque")
        self.assertFalse(spec.runtime_publication_claim)
        self.assertEqual(spec.publication, "review-only")

    def test_discovers_real_spell_goes_wrong_sentences_inside_do_funcs_and_divert_barriers(self):
        source_root = Path(__file__).resolve().parents[1] / "localization" / "source"
        expected = [
            "/buildingBlocks/spell_goes_wrong/1/cycle/0",
            "/buildingBlocks/spell_goes_wrong/1/cycle/1",
            "/buildingBlocks/spell_goes_wrong/1/cycle/2",
            "/buildingBlocks/spell_goes_wrong/1/cycle/3",
        ]

        for game, document_id, relative in (
            ("s1", "s1-reference", "Sorcery1/Sorcery1_trans.json.json"),
            ("s2", "s2-reference", "Sorcery2/Sorcery2.csv.json"),
        ):
            document = json.loads(
                (source_root / f"{game}_stub" / f"Sorcery{game[-1]}.json").read_text(encoding="utf-8")
            )
            specs = discover_templates(relative, document_id, document)
            by_pointer = {spec.source_pointer: spec for spec in specs}

            self.assertTrue(set(expected).issubset(by_pointer), game)
            self.assertNotIn("/buildingBlocks/spell_goes_wrong", by_pointer)
            self.assertEqual(
                [by_pointer[pointer].source_pointer for pointer in expected], expected
            )
            self.assertTrue(
                all(by_pointer[pointer].full_source_sentence for pointer in expected)
            )
            self.assertTrue(
                all(len(by_pointer[pointer].slots) > 1 for pointer in expected)
            )

    def test_discovers_real_spell_missing_expression_then_cycle_alternative_with_fixed_skeleton(self):
        from packages.packager.branch_flush import load_story_documents

        source = load_story_documents(Path(__file__).resolve().parents[1] / "localization" / "source")["s2"]
        target = "/buildingBlocks/spell_missing_something/2/then/0/cycle/1"
        specs = discover_templates("Sorcery2/Sorcery2.csv.json", "s2", source)
        by_pointer = {spec.source_pointer: spec for spec in specs}

        self.assertIn(target, by_pointer)
        spec = by_pointer[target]
        self.assertEqual(
            spec.canonical_original,
            "<br><br>The ⟦Spell:01⟧ you are ⟦Casting:02⟧ ⟦Fails:03⟧. "
            "⟦Something:04⟧ which ⟦YouHaveNotGot:05⟧ ⟦IsNeeded:06⟧ for ⟦ThisSpell:07⟧.",
        )
        self.assertEqual(spec.source_child_count, 16)
        self.assertEqual(spec.source_slot_indices, (2, 4, 6, 8, 10, 12, 14))
        self.assertTrue(spec.fixed_shape_eligible)
        # The local fixed skeleton is unchanged; its complete display now
        # inherits the newly materialized selector parent, as all children do.
        self.assertEqual(
            structured_templates._unabstracted(structured_templates.resolve_pointer(source, target)),
            "<br><br>The {spell|sorcery|enchantment|magic|wizardry} you are "
            "{casting|attempting to weave|trying|looking to bring about} "
            "{fails|does not work}. {Something|A focal object|Some item|An item|An object} "
            "which {you have not got|you do not {have|possess|own|carry}} "
            "{is needed|is required|is necessary|must be present|is vital|is of critical importance} "
            "for {this {spell|magic}|it to {work|function}}.",
        )
        selector_parent = by_pointer["/buildingBlocks/spell_missing_something/2/then"]
        self.assertTrue(selector_parent.source_only)
        self.assertEqual(spec.parent_layout_id, selector_parent.layout_id)
        self.assertEqual(spec.parent_slot_number, 1)
        self.assertEqual(spec.full_source_sentence, selector_parent.full_source_sentence)
        self.assertEqual(
            [
                child.source_pointer
                for child in specs
                if child.parent_layout_id == spec.layout_id
            ],
            [
                f"{target}/10/cycle/1",
                f"{target}/14/cycle/0",
                f"{target}/14/cycle/1",
            ],
        )

    def test_real_par89_return_stitch_expression_payload_stays_out_of_runtime_discovery(self):
        from packages.packager.branch_flush import load_story_documents

        source_root = Path(__file__).resolve().parents[1] / "localization" / "source"
        documents = load_story_documents(source_root)
        discovered = {
            game: discover_templates(
                f"Sorcery{game[-1]}/body.json",
                game,
                {"stitches": documents[game]["stitches"]},
            )
            for game in ("s1", "s2")
        }
        specs = discovered["s2"]

        # Expression predicates are executable control data.  Their branch
        # payloads belong to the source-only nested-review route and must not
        # increase the ordinary runtime template stream.
        self.assertEqual(sum(sum(not spec.source_only for spec in items)
                             for items in discovered.values()), 67)
        self.assertEqual(sum(not spec.source_only for spec in specs), 64)
        review_only = [spec for items in discovered.values() for spec in items if spec.source_only]
        self.assertTrue(review_only)
        self.assertTrue(all(spec.execution_mode == "dynamic-only"
                            and spec.source_child_count == 1
                            and spec.source_slot_indices == (0,)
                            and not spec.runtime_publication_claim for spec in review_only))
        self.assertNotIn(
            "/stitches/par89/stitches/opts/content/0/otherwise/0/otherwise/0/then",
            [spec.source_pointer for spec in specs],
        )

    def test_impure_structural_record_does_not_hide_a_safe_sibling_record(self):
        document = {
            "records": [
                {"content": ["unsafe ", {"action": "Analytic"}, {"cycle": ["one", "two"]}]},
                {"content": ["safe ", {"cycle": ["one", "two"]}, "."]},
            ]
        }

        specs = self.discover(document)

        self.assertEqual([spec.source_pointer for spec in specs], ["/records/1/content"])

    def test_slot_name_strips_html_and_punctuation_and_caps_at_four_words(self):
        document = {
            "content": [
                "prefix ",
                {"cycle": ["<b>one, two! three? four; five</b>", "other"]},
                ".",
            ]
        }

        spec = self.discover(document)[0]

        self.assertEqual(spec.slots[0].name, "OneTwoThreeFour")

    def test_slot_name_preserves_the_existing_apostrophe_token_vocabulary(self):
        # Template tokens are persistent translation identities.  Apostrophes
        # have historically separated words here, so changing the tokenizer
        # would invalidate already translated rows and their registry sentinels.
        # This exact one-word representative was already published with the
        # normalized spelling before the surrounding vocabulary was frozen.
        self.assertEqual(_slot_name("I'll"), "Ill")
        self.assertEqual(_slot_name("I'll start with"), "ILlStartWith")
        self.assertEqual(_slot_name("You'll do what I"), "YouLlDoWhat")
        self.assertEqual(_slot_name("I’m"), "IM")
        self.assertEqual(_slot_name("[The monster's]"), "TheMonsterS")
        self.assertEqual(_slot_name("at arm's length"), "AtArmSLength")
        self.assertEqual(_slot_name("Flanker frowns 'This"), "FlankerFrownsThis")
        self.assertEqual(_slot_name("'Seven gold pieces"), "SevenGoldPieces")

    def test_punctuation_only_slots_use_render_boundary_context(self):
        document = {
            "period": [
                "You wait",
                {
                    "condition": "Draw",
                    "then": ". The two of you watch each other patiently.",
                    "otherwise": "",
                },
                {"condition": "PlayerWins", "then": ".", "otherwise": ""},
            ],
            "punctuation": [
                "is ",
                {"cycle": ["fighting for its life", "desperate"]},
                {"cycle": [" -", ":"]},
                " it",
            ],
            "readable_alternative": [
                "wings open ",
                {"sequence": [" - ", "and"]},
                " then you strike",
            ],
        }

        by_pointer = {spec.source_pointer: spec for spec in self.discover(document)}

        self.assertEqual(
            by_pointer["/period"].canonical_original,
            "You wait⟦TheTwoOfYou:01⟧⟦EachOtherPatientlyPeriod:02⟧",
        )
        self.assertEqual(
            by_pointer["/punctuation"].canonical_original,
            "is ⟦FightingForItsLife:01⟧⟦ForItsLifePunctuation:02⟧ it",
        )
        self.assertEqual(
            by_pointer["/readable_alternative"].canonical_original,
            "wings open ⟦DashOrAnd:01⟧ then you strike",
        )
        row = render_template_row(by_pointer["/period"])
        self.assertIn(
            "⟦EachOtherPatientlyPeriod:02⟧ = {.|∅}",
            row.context,
        )

    def test_connects_a_deep_template_through_a_non_template_wrapper(self):
        document = {
            "content": [
                "prefix ",
                {
                    "condition": "outer",
                    "then": [
                        {
                            "condition": "inner",
                            "then": [
                                {"tag": ["left"]},
                                " ",
                                {"tag": ["right"]},
                            ],
                            "otherwise": "",
                        }
                    ],
                    "otherwise": "",
                },
                ".",
            ]
        }

        by_pointer = {spec.source_pointer: spec for spec in self.discover(document)}
        root = by_pointer["/content"]
        wrapper = by_pointer["/content/1/then"]
        child = by_pointer["/content/1/then/0/then"]

        self.assertTrue(wrapper.source_only)
        self.assertEqual(wrapper.parent_layout_id, root.layout_id)
        self.assertEqual(wrapper.parent_slot_number, 1)
        self.assertEqual(child.parent_layout_id, wrapper.layout_id)
        self.assertEqual(child.parent_slot_number, 1)
        self.assertEqual(root.child_layout_ids, (wrapper.layout_id,))
        self.assertEqual(wrapper.child_layout_ids, (child.layout_id,))

    def test_graph_uses_nearest_ancestor_and_pointer_ast_order_for_direct_children(self):
        document = {
            "content": [
                "prefix ",
                "unused ",
                {
                    "condition": "two",
                    "then": [
                        "two ",
                        {
                            "condition": "deep",
                            "then": ["deep ", {"tag": ["child"]}, "."],
                            "otherwise": "",
                        },
                        ".",
                    ],
                    "otherwise": "",
                },
                "three ",
                "four ",
                "five ",
                "six ",
                "seven ",
                "eight ",
                "nine ",
                {
                    "condition": "ten",
                    "then": ["ten ", {"tag": ["child"]}, "."],
                    "otherwise": "",
                },
                ".",
            ]
        }

        specs = {spec.source_pointer: spec for spec in self.discover(document)}
        root = specs["/content"]
        two = specs["/content/2/then"]
        deep = specs["/content/2/then/1/then"]
        ten = specs["/content/10/then"]

        self.assertEqual(root.child_layout_ids, (two.layout_id, ten.layout_id))
        self.assertEqual(deep.parent_layout_id, two.layout_id)
        self.assertEqual(deep.parent_slot_number, 1)

    def test_graph_orders_condition_then_child_before_otherwise_child(self):
        document = {
            "content": [
                "prefix ",
                {
                    "condition": "flag",
                    "then": ["then ", {"cycle": ["one", "two"]}, "."],
                    "otherwise": ["otherwise ", {"cycle": ["three", "four"]}, "."],
                },
                " suffix",
            ]
        }

        specs = {spec.source_pointer: spec for spec in self.discover(document)}
        root = specs["/content"]
        then = specs["/content/1/then"]
        otherwise = specs["/content/1/otherwise"]

        self.assertEqual(root.child_layout_ids, (then.layout_id, otherwise.layout_id))

    def test_locks_the_243_edge_audit_with_eight_real_deep_children(self):
        # The former direct-nested-only graph had 235 links.  These are the
        # eight real children it promoted to roots; reading only their source
        # documents keeps the regression test focused instead of regenerating
        # all discovery routes.
        cases = (
            (
                "s2/FightScenes/boat_werewolf.json",
                "/situationContent/opening/plays/monsterLines/weak/0/0/4/otherwise/0/otherwise",
                "/situationContent/opening/plays/monsterLines/weak/0/0",
                3,
            ),
            (
                "s2/FightScenes/boat_werewolf.json",
                "/situationContent/playerDefends/formatStrings/1/0/0/4/otherwise/0/otherwise",
                "/situationContent/playerDefends/formatStrings/1/0/0",
                3,
            ),
            (
                "s2/FightScenes/deathwraith.json",
                "/situationContent/opening/plays/playerLines/weak/0/0/5/then/0/then",
                "/situationContent/opening/plays/playerLines/weak/0/0",
                3,
            ),
            (
                "s2/FightScenes/first_black_elf.json",
                "/situationContent/opening/plays/playerLines/strong/0/0/3/otherwise/0/otherwise",
                "/situationContent/opening/plays/playerLines/strong/0/0",
                2,
            ),
            (
                "s2/FightScenes/harpy2.json",
                "/situationContent/opening/plays/monsterLines/strong/0/0/0/otherwise/0/otherwise",
                "/situationContent/opening/plays/monsterLines/strong/0/0",
                1,
            ),
            (
                "s2/FightScenes/ogre.json",
                "/situationContent/opening/plays/monsterLines/strong/0/0/2/otherwise/0/then",
                "/situationContent/opening/plays/monsterLines/strong/0/0",
                2,
            ),
            (
                "s1/FightScenes/elvin.json",
                "/situationContent/opening/plays/playerLines/strong/0/0/3/otherwise/0/otherwise",
                "/situationContent/opening/plays/playerLines/strong/0/0",
                2,
            ),
            (
                "s1/FightScenes/manticore.json",
                "/situationContent/opening/formatStrings/0/0/0/0/otherwise/0/then",
                "/situationContent/opening/formatStrings/0/0/0",
                1,
            ),
        )
        self.assertEqual(235 + len(cases), 243)
        source_root = Path(__file__).resolve().parents[1] / "localization" / "source"
        by_file: dict[str, tuple] = {}
        for relative_path, child_pointer, parent_pointer, parent_slot in cases:
            specs = by_file.get(relative_path)
            if specs is None:
                source_document = json.loads((source_root / relative_path).read_text(encoding="utf-8"))
                specs = discover_templates(relative_path, "s1-fight-hierarchy", source_document)
                by_file[relative_path] = specs
            by_pointer = {spec.source_pointer: spec for spec in specs}
            child = by_pointer[child_pointer]
            parent = by_pointer[parent_pointer]
            by_layout = {spec.layout_id: spec for spec in specs}
            current = child
            while current.parent_layout_id != parent.layout_id:
                intermediate = by_layout[current.parent_layout_id]
                self.assertTrue(intermediate.source_only)
                self.assertEqual(intermediate.source_child_count, 1)
                self.assertEqual(intermediate.source_slot_indices, (0,))
                self.assertEqual(current.parent_slot_number, 1)
                self.assertIn(current.layout_id, intermediate.child_layout_ids)
                self.assertTrue(current.source_pointer.startswith(
                    intermediate.slots[0].source_pointer + "/"))
                current = intermediate
            self.assertEqual(current.parent_slot_number, parent_slot)
            self.assertIn(current.layout_id, parent.child_layout_ids)
            self.assertTrue(current.source_pointer.startswith(
                parent.slots[parent_slot - 1].source_pointer + "/"))

    def test_ambiguous_nearest_parent_or_slot_fails_closed(self):
        def spec(layout_id: str, source_pointer: str, slots: tuple[SlotSpec, ...] = ()) -> TemplateSpec:
            return TemplateSpec(
                relative_path="fixture.json",
                key=layout_id,
                source_pointer=source_pointer,
                layout_id=layout_id,
                canonical_original="",
                source_fingerprint="",
                slots=slots,
                child_layout_ids=(),
                source_child_count=0,
                source_slot_indices=(),
                fixed_shape_eligible=False,
                execution_mode="late-binding",
                full_source_sentence="",
                parent_layout_id=None,
                parent_slot_number=None,
                parent_slot_name=None,
            )

        slot = SlotSpec(1, "Value", "/content/0", "/content/0", "tag", False, "value")
        child = spec("child", "/content/0/then")
        duplicate_parent = spec("parent-a", "/content", (slot,))
        competing_parent = spec("parent-b", "/content", (slot,))
        duplicate_slot_parent = spec("parent-c", "/content", (slot, slot))

        self.assertEqual(_nearest_parent_links((duplicate_parent, competing_parent, child)), {})
        self.assertEqual(_nearest_parent_links((duplicate_slot_parent, child)), {})


if __name__ == "__main__":
    unittest.main()
