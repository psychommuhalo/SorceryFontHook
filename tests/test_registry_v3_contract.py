from __future__ import annotations

import json
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from packages.packager.branch_bindings import branch_flush_leaf_bindings, branch_flush_template_key, branch_flush_template_original
from packages.packager.branch_flush import audit_branch_flush, build_branch_flush_inventory
from packages.packager.core import ImportValidationError, TranslationRow, TranslationSnapshot, load_translation_snapshot
from packages.packager.registry_v3 import HOOK_CONTRACT, build_registry_v3, registry_branch_flush_windows
from packages.packager.template_compiler import build_coverage_report
from packages.packager.structured_templates import discover_templates
from packages.packager.template_compiler import compile_publication_groups, write_runtime_layouts


class RegistryV3HookContractTests(unittest.TestCase):
    def test_contract_matches_the_five_hook_runtime_abi(self):
        methods = {
            (item["owner_class"], item["selector"]): item
            for item in HOOK_CONTRACT["methods"]
        }
        self.assertEqual(
            {
                key: item["type_encoding"]
                for key, item in methods.items()
            },
            {
                ("INKArrayContentElement", "evaluateInChunk:"): "v12@0:4@8",
                ("INKLiteralValueContentElement", "evaluateInChunk:"): "v12@0:4@8",
                ("INKConditionContentElement", "evaluateInChunk:"): "v12@0:4@8",
                ("INKDivertContentElement", "evaluateInChunk:"): "v12@0:4@8",
                ("INKStoryChunk", "appendString:"): "v12@0:4@8",
            },
        )
        self.assertTrue(all("implementation_rva" not in item for item in methods.values()))
        self.assertTrue(all(item["hooked"] for item in methods.values()))
        self.assertTrue(
            all(item["direct_owner_required"] for item in methods.values())
        )
        self.assertTrue(
            methods[("INKStoryChunk", "appendString:")][
                "unique_swizzle_owner_required"
            ]
        )
        self.assertEqual(
            HOOK_CONTRACT["activation"],
            {"atomic_five_hook_transaction": True, "fail_closed": True},
        )

    def test_contract_uses_only_the_proven_array_private_ivar(self):
        self.assertEqual(
            HOOK_CONTRACT["introspection"]["ivars"],
            [
                {
                    "owner_class": "INKArrayContentElement",
                    "owner_superclass": "INKContentElement",
                    "name": "_contentArray",
                    "type_encoding": "@",
                    "relative_offset": 0,
                    "runtime_offset": 4,
                    "owner_instance_size": 8,
                    "direct_owner_required": True,
                }
            ],
        )

    def test_contract_contains_every_getter_used_by_the_runtime_gate(self):
        accessors = {
            (item["owner_class"], item["selector"]): item
            for item in HOOK_CONTRACT["introspection"]["accessors"]
        }
        self.assertTrue(all("implementation_rva" not in item for item in accessors.values()))
        self.assertTrue(
            accessors[("INKStoryChunk", "currentEvaluatedString")][
                "stable_result_identity_during_capture"
            ]
        )
        self.assertEqual(
            accessors[("INKStoryChunk", "currentEvaluatedString")][
                "result_kind_of_class"
            ],
            "NSMutableString",
        )

    def test_v3_rejects_a_supplied_snapshot_without_all_authoritative_paths(self):
        with TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "translations"
            source = root / "source"
            obbs = root / "obbs"
            translations.mkdir()
            source.mkdir()
            obbs.mkdir()
            snapshot = TranslationSnapshot((), ("not-authoritative.json",), "b" * 64)

            with self.assertRaisesRegex(ValueError, "authoritative.*paths"):
                build_registry_v3(
                    translations, source, obbs, snapshot=snapshot
                )


class RegistryV3RegenerationTests(unittest.TestCase):
    route = "Sorcery2/Sorcery2.csv.json"

    def test_branch_provenance_uses_nested_window_position(self):
        inner = {"condition": {"get": "inner"}, "then": ["Yes", {"divert": "next"}], "otherwise": ["No"]}
        outer = {"condition": {"get": "outer"}, "then": ["Before", inner]}
        documents = {"s2": {"stitches": {"entry": {"content": [outer]}}}}
        inventory = build_branch_flush_inventory(documents)
        window, = audit_branch_flush(documents, inventory).accepted
        rows = (TranslationRow(self.route, branch_flush_template_key(window),
                               branch_flush_template_original(window), "", 0),)
        snapshot = TranslationSnapshot(rows, (self.route,), "fixture")
        leaf_entries = [
            {"document": "s2-reference", "json_pointer": binding.path,
             "translation_file": self.route, "key": binding.path,
             "original_sentinel": {"value": binding.text}}
            for binding in branch_flush_leaf_bindings(window)
        ]
        with patch("packages.packager.registry_v3.load_translation_snapshot", return_value=snapshot), \
             patch("packages.packager.registry_v3._build_registry_entries",
                   return_value={"entries": leaf_entries, "counts": {"publication_groups": 0}}):
            registry = build_registry_v3(Path("."), Path("."), None,
                                         frozen_inventory=inventory, story_documents=documents)

        self.assertNotIn("branch_flush_windows", registry)
        record, = registry_branch_flush_windows(registry)
        self.assertEqual(registry["counts"]["branch_flush_windows"], 1)
        self.assertEqual(record["execution_path"], "root/then")
        self.assertEqual(record["source_ordinal"], [0, 0, 0, 0, 1, 0])

    def test_runtime_dependencies_skip_review_wrapper_but_captures_stay_direct(self):
        route = "Sorcery1/FightScenes/deep_extract.csv.json"
        document_id = "s1-fight-deep"
        inner = {"condition": "Inner", "then": "inner", "otherwise": ["child ", {"cycle": ["one", "two"]}]}
        document = {"content": ["root ", {"condition": "Outer", "then": "outer", "otherwise": [inner]}, "."]}
        parent, wrapper, child = discover_templates(route, document_id, document)
        rows = [{"key": spec.key, "original": spec.canonical_original, "translation": translated, "stage": 3}
                for spec, translated in ((parent, "根⟦Outer:01⟧."), (wrapper, "⟦Inner:01⟧"), (child, "⟦One:01⟧子"))]
        rows.append({"key": "Sorcery1.deep.content.0", "original": "root ", "translation": "根", "stage": 3})
        supported = {(document_id, spec.source_pointer, spec.source_fingerprint) for spec in (parent, child)}
        with TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            source = root / "source/s1/FightScenes/deep.json"
            translations = root / "translations" / route
            for path, payload in ((source, document), (translations, rows)):
                path.parent.mkdir(parents=True)
                path.write_text(json.dumps(payload, ensure_ascii=False), encoding="utf-8")
            (root / "s1.obb").write_bytes(b"deep")
            with patch("packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS", (route,)), \
                 patch("packages.packager.render_inventory._CONFIRMED_CONCAT_V2_IDENTITIES", supported):
                registry = build_registry_v3(root / "translations", root / "source", root)
            snapshot = load_translation_snapshot(root / "translations", allowlist=(route,))
            compilation = compile_publication_groups(snapshot, registry, root / "source")
            output = root / "runtime.json"
            write_runtime_layouts(output, compilation, "a" * 64)
            runtime = json.loads(output.read_text(encoding="utf-8"))

        self.assertEqual([entry["key"] for entry in registry["review_only_entries"]], [wrapper.key])
        self.assertEqual([entry["key"] for entry in registry["template_owned"]], ["Sorcery1.deep.content.0"])
        self.assertNotIn("branch_flush_windows", registry)
        self.assertNotIn("v2_active_leaf_targets", registry["counts"])
        self.assertNotIn("v2_active_targets", registry["counts"])
        report = build_coverage_report(snapshot.rows, registry)
        self.assertTrue(report["valid"])
        self.assertEqual((report["v2_active_leaf_targets"], report["v2_active_targets"]), (0, 2))
        registered = {entry["layout_id"]: entry for entry in registry["entries"] if "layout_id" in entry}
        self.assertEqual(registered[child.layout_id]["parent_layout_id"], parent.layout_id)
        self.assertEqual(runtime["schema_version"], 3)
        layouts = {item["layout_id"]: item for item in runtime["layouts"]}
        self.assertEqual(set(layouts), {parent.layout_id, child.layout_id})
        slot = {"kind": "slot", "slot": 1}
        for layout_id, pointer, dependencies, operations in (
            (parent.layout_id, "/content/1", [child.layout_id], [{"kind": "literal", "text": "根"}, slot, {"kind": "literal", "text": "."}]),
            (child.layout_id, "/content/1/otherwise/0/otherwise/1", [], [slot, {"kind": "literal", "text": "子"}]),
        ):
            with self.subTest(layout_id=layout_id):
                for record in (registered[layout_id], layouts[layout_id]):
                    self.assertEqual(record["dependencies"], dependencies)
                    self.assertEqual(record["captures"], [{"slot": 1, "runtime_path": document_id + pointer}])
                self.assertEqual(layouts[layout_id]["backend"], "concat-v2")
                self.assertEqual(layouts[layout_id]["operations"], operations)


if __name__ == "__main__":
    unittest.main()
