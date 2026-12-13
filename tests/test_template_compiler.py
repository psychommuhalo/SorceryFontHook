from __future__ import annotations

import copy
import hashlib
import json
import sys
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path
from unittest.mock import patch

from packages.packager import build_paratranz_registry
from packages.packager.branch_flush import (
    BranchFlushAudit,
    BranchFlushWindow,
    BranchLeaf,
    branch_flush_template,
)
from packages.packager.core import ImportValidationError
from packages.packager.apply import apply_changes
from packages.packager.fixed_template_projection import bind_fixed_templates, project_fixed_templates
from packages.packager.release_lock import release_localization_identity
from packages.packager.review_only import review_only_entry_for_row
from packages.packager.registry_v3 import (
    build_registry_v3,
    rebuild_registry_v3_for_snapshot,
)
from packages.packager.branch_bindings import branch_flush_template_key
from packages.packager.core import (
    TranslationRow,
    TranslationSnapshot,
    _snapshot_digest,
    load_translation_snapshot,
)
from packages.packager.structured_templates import SlotSpec, discover_templates
from packages.packager.story_io import Change
from packages.packager.preview_text import (
    PunctuationRules,
    apply_punctuation_rules,
    diagnose_preview_text,
    compose_runtime_fragments,
    load_punctuation_rules,
)
from packages.packager.render_inventory import (
    BRANCH_FLUSH_V1_CONTRACT_ID,
    CONCAT_V2_CONTRACT_ID,
)
from packages.packager.template_compiler import (
    MAX_DEPENDENCY_DEPTH,
    CompiledLayout,
    EmissionReceipt,
    LayoutOperation,
    TemplateCompilation,
    compile_publication_groups,
    parse_template_operations,
    write_runtime_layouts,
    _uses_translation,
    _validate_dependency_depth,
)


RELATIVE = "Sorcery1/FightScenes/fixture_extract.csv.json"
SHARED_RUNTIME_FIXTURE = Path(__file__).parent / "fixtures" / "task6_runtime_layouts"


def _slot(number: int, name: str) -> SlotSpec:
    pointer = f"/content/{number}"
    return SlotSpec(number, name, pointer, pointer, "cycle", False, name.lower())


def _mark_fixture_backend_supported(registry: dict) -> None:
    """Unit fixtures declare their synthetic runtime observation explicitly."""
    for entry in registry.get("entries", []):
        if entry.get("target_kind") not in {"concat-layout", "branch-flush-layout"}:
            continue
        backend = "branch-flush-v1" if entry["target_kind"] == "branch-flush-layout" else "concat-v2"
        entry["backend_evidence"] = {
            "backend": backend,
            "contract_id": (
                BRANCH_FLUSH_V1_CONTRACT_ID
                if backend == "branch-flush-v1"
                else CONCAT_V2_CONTRACT_ID
            ),
            "status": "supported",
            "reason": "test-exact-runtime-observation",
        }
    for entry in registry.get("branch_flush_windows", []):
        entry["backend_evidence"] = {
            "backend": "branch-flush-v1",
            "contract_id": BRANCH_FLUSH_V1_CONTRACT_ID,
            "status": "supported",
            "reason": "test-exact-runtime-observation",
        }


class TemplateCompilerTests(unittest.TestCase):
    def test_fixed_template_projects_exact_literals_without_leaf_rows(self):
        route = 'Sorcery2/Sorcery2.csv.json'
        pointer = '/stitches/test/content'
        token = '⟦Person:01⟧'
        condition = {'condition': 'ok', 'then': ['friend']}
        content = ['Hello ', condition, 'Hello ', ' again.', '<br><br>']
        source = {'stitches': {'test': {'content': content}, 'other': {'content': ['Hello ']}}}
        sources = [{'token': token, 'source_pointer': f'{pointer}/1'}]
        context = (f'Source owner: s2\nSource pointer: {pointer}\nSource window: [0, 5]\n'
                   f'Source execution path: root\nTemplate slot sources: {json.dumps(sources)}')
        row = TranslationRow(route, 's2.stitches.test.content.0-5.root.__body_template__',
                             f'Hello {token}Hello  again.<br><br>', f'你好{token}再见<br><br>', 3, context)
        snapshot = TranslationSnapshot((row,), (route,), '')
        registry, warnings = bind_fixed_templates(snapshot, {
            'entries': [], 'review_only_entries': [review_only_entry_for_row(row)],
        }, {'s2-reference': source})
        self.assertEqual(warnings, [])
        writes = project_fixed_templates(snapshot, registry)['s2-reference']
        self.assertEqual(writes, (
            Change(f'{pointer}/0', 'Hello ', '你好', 3),
            Change(f'{pointer}/2', 'Hello ', '再见', 3),
            Change(f'{pointer}/3', ' again.', '', 3),
        ))
        apply_changes(source, writes)
        self.assertEqual(content, ['你好', condition, '再见', '', '<br><br>'])
        self.assertEqual(source['stitches']['other']['content'], ['Hello '])

        invalid = replace(snapshot, rows=(replace(row, translation=f'你好{token}再见'),))
        diagnostics = []
        self.assertEqual(project_fixed_templates(invalid, registry, diagnostics=diagnostics), {})
        self.assertEqual([warning['identity'] for warning in diagnostics], [row.exact_identity])

    def test_release_lock_reads_migrated_templates_and_ignores_legacy_tree(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            template = root / '模版句' / 'story.json'
            legacy = root / '完整句' / 'story.json'
            for path in (template, legacy):
                path.parent.mkdir()
            row = dict(key='line', original='Original', translation='回填译文', stage=3)
            template.write_text(json.dumps([row]), encoding='utf-8')
            legacy.write_text('[]', encoding='utf-8')
            registry = root / 'registry.json'
            registry.write_text(json.dumps(dict(
                translation_paths=['story.json'], shadowed_entries=[], entries=[dict(
                    translation_file='story.json', key='line', original_sentinel=dict(
                        type='string', value='Original', utf8_sha256=hashlib.sha256(b'Original').hexdigest(),
                    ),
                )],
            )), encoding='utf-8')
            first = release_localization_identity(root, registry)
            self.assertEqual(first.paths, ('story.json',))
            legacy.write_text(json.dumps([dict(row, translation='旧译文')]), encoding='utf-8')
            self.assertEqual(release_localization_identity(root, registry), first)
            template.write_text(json.dumps([dict(row, translation='更新的译文')]), encoding='utf-8')
            self.assertNotEqual(release_localization_identity(root, registry).digest, first.digest)

    def test_fight_preview_emits_valid_draft_and_reports_invalid_template(self):
        route = "Sorcery2/FightScenes/demo_extract.csv.json"
        document = "s2-fight-demo"
        rows = [
            dict(key="Sorcery2.demo.good.__template__", original="Look ⟦Up:01⟧", translation="看⟦Up:01⟧", stage=0),
            dict(key="Sorcery2.demo.good.1.cycle.0", original="up", translation="上面", stage=0),
            dict(key="Sorcery2.demo.bad.__template__", original="See ⟦Wolf:01⟧", translation="看见[wolf]", stage=1),
            dict(key="Sorcery2.demo.bad.1.tag.0", original="wolf", translation="狼", stage=1),
        ]
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sources = root / "source"
            source = sources / "s2/FightScenes/demo.json"
            source.parent.mkdir(parents=True)
            source.write_text(json.dumps({
                "good": ["Look ", {"cycle": ["up"]}],
                "bad": ["See ", {"tag": ["wolf"]}],
            }), encoding="utf-8")
            translations = root / "translations"
            path = translations / route
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            prior = {
                "schema": "sorcery-localization-import-manifest/v3",
                "containers": [dict(id="s2-data", source_obb="s2.obb", source_tree="s2")],
            }
            snapshot = load_translation_snapshot(translations, allowlist=(route,))
            with patch("packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS", (route,)):
                registry = rebuild_registry_v3_for_snapshot(snapshot, sources, prior, preview_templates=True)
                strict = rebuild_registry_v3_for_snapshot(snapshot, sources, registry)
            self.assertEqual(compile_publication_groups(snapshot, strict, sources).layouts, ())
            entries = [entry for entry in registry["entries"] if entry.get("target_kind") == "concat-layout"]
            self.assertEqual(len(entries), 2)
            compilation = compile_publication_groups(snapshot, registry, sources, preview_templates=True)
            self.assertEqual([item.runtime_path for item in compilation.layouts], [f"{document}/good"])
            issue, = compilation.preview_issues
            self.assertEqual(issue.exact_identity[1], rows[2]["key"])
            self.assertEqual(compilation.skipped_groups, (issue.publication_group,))
            receipt = write_runtime_layouts(root / "runtime-layouts.json", compilation, "a" * 64)
            self.assertEqual(len(receipt.emitted_layouts.layouts), 1)
            self.assertEqual(json.loads(path.read_bytes()), rows)

    def test_draft_compares_original_slot_text_after_native_whitespace_trim(self):
        for original, translation, stage, expected in (
            ("⟦Anyone:01⟧", "⟦Anyone:01⟧", 0, False),
            ("\t⟦Anyone:01⟧ ", "\u00a0⟦Anyone:01⟧\u3000", 0, False),
            ("⟦Anyone:01⟧", "\u3000有人⟦Anyone:01⟧\t", 0, True),
            ("one two", "one  two", 0, True),
            ("one", "one\u001c", 0, True),
            (" ", " ", 0, True),
            ("⟦Anyone:01⟧", "⟦Anyone:01⟧", 1, True),
        ):
            with self.subTest(original=original, translation=translation, stage=stage):
                row = TranslationRow(RELATIVE, "example.__template__", original, translation, stage)
                self.assertEqual(_uses_translation(row, preview_templates=True), expected)
                self.assertEqual(row.translation, translation)

    def test_registry_v3_compiles_one_template_into_terminal_branch_outputs(self):
        relative = "Sorcery1/Sorcery1_Localization.csv.json"
        template_original = "⟦Before:01⟧<br><br>⟦Left:02⟧⟦Right:03⟧"

        def sentinel(value):
            return {
                "type": "string",
                "value": value,
                "utf8_sha256": hashlib.sha256(value.encode("utf-8")).hexdigest(),
            }

        captures = [
            {"kind": "slot", "slot": 1, "path": "/content/0", "branch": "root", "occurrences": 1},
            {"kind": "literal", "value": "<br><br>", "path": "/content/1/then/0", "branch": "root/then", "occurrences": 1},
            {"kind": "slot", "slot": 2, "path": "/content/1/then/1", "branch": "root/then", "occurrences": 1},
            {"kind": "slot", "slot": 3, "path": "/content/1/otherwise/0", "branch": "root/otherwise", "occurrences": 1},
        ]
        branch = {
            "backend": "branch-flush-v1",
            "translation_file": relative,
            "key": "__branch_flush_v1__.fixture.__template__",
            "document": "s1-reference",
            "json_pointer": "/content",
            "source_pointer": "/content",
            "original_sentinel": sentinel(template_original),
            "target_kind": "branch-flush-layout",
            "layout_id": "branch-flush-v1:s1:fixture",
            "publication_group": "branch-flush-v1:s1:fixture",
            "parent_runtime_path": "s1/content",
            "window": [0, 2],
            "source_fingerprint": "a" * 64,
            "captures": captures,
            "branch_captures": [
                {
                    "branch": "root/otherwise",
                    "captures": [captures[0], captures[3]],
                    "tail_diverts": [
                        {"path": "/content/1/otherwise/1", "destination": "right-exit"}
                    ],
                },
                {
                    "branch": "root/then",
                    "captures": [captures[0], captures[1], captures[2]],
                    "tail_diverts": [
                        {"path": "/content/1/then/2", "destination": "left-exit"}
                    ],
                },
            ],
            "branch_paths": ["root", "root/otherwise", "root/then"],
            "hook_contract_id": "sorcery-branch-flush-hook-contract/v1",
            "backend_evidence": {
                "backend": "branch-flush-v1",
                "contract_id": BRANCH_FLUSH_V1_CONTRACT_ID,
                "status": "supported",
                "reason": "test-exact-runtime-observation",
            },
        }
        leaf_specs = (
            ("leaf.before", "/content/0", "Before ", "之前"),
            ("leaf.left", "/content/1/then/1", "left", "左"),
            ("leaf.right", "/content/1/otherwise/0", "right", "右"),
        )
        entries = [branch]
        rows = [
            {
                "key": branch["key"],
                "original": template_original,
                "translation": "⟦Right:03⟧⟦Left:02⟧，⟦Before:01⟧",
                "stage": 3,
            }
        ]
        for key, pointer, original, translation in leaf_specs:
            entries.append(
                {
                    "translation_file": relative,
                    "key": key,
                    "document": "s1-reference",
                    "json_pointer": pointer,
                    "original_sentinel": sentinel(original),
                    "target_kind": "string",
                    "publication_group": branch["publication_group"],
                }
            )
            rows.append(
                {
                    "key": key,
                    "original": original,
                    "translation": translation,
                    "stage": 3,
                }
            )
        registry = {
            "schema": "sorcery-localization-import-manifest/v3",
            "translation_paths": [relative],
            "documents": [],
            "entries": entries,
            "template_owned": [],
            "shadowed_entries": [],
            "branch_flush_windows": [branch],
        }
        # Fingerprint is optional diagnostics; the structural identity in the
        # pointer/window/capture schema is sufficient for this isolated ABI
        # fixture.
        branch.pop("source_fingerprint")

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            path = root / "Localization" / relative
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            snapshot = load_translation_snapshot(root / "Localization", allowlist=(relative,))
            compilation = compile_publication_groups(snapshot, registry, root)
            for row in rows:
                row["stage"] = 0
            path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            drafts = load_translation_snapshot(root / "Localization", allowlist=(relative,))
            self.assertEqual(compile_publication_groups(drafts, registry, root).branch_layouts, ())
            self.assertEqual(compile_publication_groups(drafts, registry, root, preview_templates=True), compilation)
            rows[0]["translation"] += "⟦Left:02⟧"
            path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            drafts = load_translation_snapshot(root / "Localization", allowlist=(relative,))
            invalid = compile_publication_groups(drafts, registry, root, preview_templates=True)
            self.assertEqual(invalid.branch_layouts, ())
            self.assertEqual(invalid.preview_issues[0].reason, "duplicate template token: ⟦Left:02⟧")
            output = root / "runtime-layouts.json"
            receipt = write_runtime_layouts(output, compilation, "b" * 64)
            runtime = json.loads(output.read_text(encoding="utf-8"))

        self.assertEqual(runtime["schema_version"], 3)
        self.assertIsInstance(receipt, EmissionReceipt)
        self.assertEqual(receipt.emitted_layouts, compilation.emitted_layouts)
        emitted = receipt.emitted_layouts.layouts[0]
        self.assertEqual(
            (emitted.layout_id, emitted.backend, emitted.document_id, emitted.source_pointer, emitted.window, emitted.source_fingerprint),
            ("branch-flush-v1:s1:fixture", "branch-flush-v1", "s1", "/content", (0, 2), ""),
        )
        self.assertEqual(len(runtime["layouts"]), 1)
        layout = runtime["layouts"][0]
        self.assertEqual(layout["backend"], "branch-flush-v1")
        self.assertEqual(
            [capture["id"] for capture in layout["captures"]],
            [item["path"] for item in captures],
        )
        otherwise, then = layout["branches"]
        self.assertEqual(
            otherwise["tail_diverts"],
            [{"path": "/content/1/otherwise/1", "destination": "right-exit"}],
        )
        self.assertEqual(
            then["tail_diverts"],
            [{"path": "/content/1/then/2", "destination": "left-exit"}],
        )
        self.assertEqual(
            otherwise["operations"],
            [
                {"kind": "slot", "capture": "/content/1/otherwise/0"},
                {"kind": "literal", "text": "，"},
                {"kind": "slot", "capture": "/content/0"},
            ],
        )
        self.assertEqual(
            then["operations"],
            [
                {"kind": "slot", "capture": "/content/1/then/1"},
                {"kind": "literal", "text": "，"},
                {"kind": "slot", "capture": "/content/0"},
            ],
        )
        self.assertIn("/content/1/then/0", then["required_captures"])
        self.assertNotIn(
            "/content/1/then/0",
            [operation.get("capture") for operation in then["operations"]],
        )

    def test_registry_v3_rejects_overlapping_branch_flush_windows(self):
        relative = "Sorcery1/Sorcery1_Localization.csv.json"

        def sentinel(value):
            return {
                "type": "string",
                "value": value,
                "utf8_sha256": hashlib.sha256(value.encode("utf-8")).hexdigest(),
            }

        captures = [
            {"kind": "slot", "slot": 1, "path": "/content/0", "branch": "root", "occurrences": 1},
            {"kind": "slot", "slot": 2, "path": "/content/1", "branch": "root", "occurrences": 1},
        ]
        first = {
            "backend": "branch-flush-v1",
            "translation_file": relative,
            "key": "__branch_flush_v1__.first.__template__",
            "document": "s1-reference",
            "json_pointer": "/content",
            "source_pointer": "/content",
            "original_sentinel": sentinel("⟦First:01⟧⟦Second:02⟧"),
            "target_kind": "branch-flush-layout",
            "layout_id": "branch-flush-v1:s1:first",
            "publication_group": "branch-flush-v1:s1:first",
            "parent_runtime_path": "s1/content",
            "window": [0, 2],
            "source_fingerprint": "a" * 64,
            "captures": captures,
            "branch_captures": [{
                "branch": "root",
                "captures": captures,
                "tail_diverts": [],
            }],
            "branch_paths": ["root"],
            "hook_contract_id": "sorcery-branch-flush-hook-contract/v1",
            "backend_evidence": {
                "backend": "branch-flush-v1",
                "contract_id": BRANCH_FLUSH_V1_CONTRACT_ID,
                "status": "supported",
                "reason": "test-exact-runtime-observation",
            },
        }
        second = copy.deepcopy(first)
        second.update({
            "key": "__branch_flush_v1__.second.__template__",
            "layout_id": "branch-flush-v1:s1:second",
            "publication_group": "branch-flush-v1:s1:second",
            "window": [1, 3],
            "source_fingerprint": "b" * 64,
        })
        leaves = [
            {
                "translation_file": relative,
                "key": "leaf.first",
                "document": "s1-reference",
                "json_pointer": "/content/0",
                "original_sentinel": sentinel("first"),
                "target_kind": "string",
                "publication_group": first["publication_group"],
            },
            {
                "translation_file": relative,
                "key": "leaf.second",
                "document": "s1-reference",
                "json_pointer": "/content/1",
                "original_sentinel": sentinel("second"),
                "target_kind": "string",
                "publication_group": first["publication_group"],
            },
        ]
        registry = {
            "schema": "sorcery-localization-import-manifest/v3",
            "translation_paths": [relative],
            "documents": [],
            "entries": [first, second, *leaves],
            "template_owned": [],
            "shadowed_entries": [],
            "branch_flush_windows": [first, second],
        }
        rows = [
            {
                "key": branch["key"],
                "original": "⟦First:01⟧⟦Second:02⟧",
                "translation": "⟦First:01⟧⟦Second:02⟧",
                "stage": 3,
            }
            for branch in (first, second)
        ]
        rows.extend([
            {"key": "leaf.first", "original": "first", "translation": "甲", "stage": 3},
            {"key": "leaf.second", "original": "second", "translation": "乙", "stage": 3},
        ])

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            path = root / "Localization" / relative
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            snapshot = load_translation_snapshot(root / "Localization", allowlist=(relative,))

            for window in ([1, 3], [0, 3]):
                with self.subTest(window=window), self.assertRaisesRegex(
                    ImportValidationError, "overlapping branch-flush windows"
                ):
                    second["window"] = window
                    compile_publication_groups(snapshot, registry, root)

    def test_registry_v3_rejects_noncanonical_branch_capture_slots_before_group_eligibility(self):
        relative = "Sorcery1/Sorcery1_Localization.csv.json"

        def sentinel(value):
            return {
                "type": "string",
                "value": value,
                "utf8_sha256": hashlib.sha256(value.encode("utf-8")).hexdigest(),
            }

        for slots in ((2, 1), (1, 3)):
            with self.subTest(slots=slots), tempfile.TemporaryDirectory() as temp_dir:
                captures = [
                    {"kind": "slot", "slot": slots[0], "path": "/content/0", "occurrences": 1},
                    {"kind": "literal", "value": " ", "path": "/content/1", "occurrences": 1},
                    {"kind": "slot", "slot": slots[1], "path": "/content/2", "occurrences": 1},
                ]
                branch = {
                    "backend": "branch-flush-v1",
                    "translation_file": relative,
                    "key": "__branch_flush_v1__.invalid.__template__",
                    "original_sentinel": sentinel("⟦First:01⟧ ⟦Second:02⟧"),
                    "target_kind": "branch-flush-layout",
                    "layout_id": "branch-flush-v1:s1:invalid",
                    "publication_group": "branch-flush-v1:s1:invalid",
                    "captures": captures,
                    "backend_evidence": {
                        "backend": "branch-flush-v1",
                        "contract_id": BRANCH_FLUSH_V1_CONTRACT_ID,
                        "status": "probe-required",
                        "reason": "test-unobserved-runtime",
                    },
                }
                registry = {
                    "schema": "sorcery-localization-import-manifest/v3",
                    "translation_paths": [relative],
                    "documents": [],
                    "entries": [branch],
                    "template_owned": [],
                    "shadowed_entries": [],
                    "branch_flush_windows": [branch],
                }
                root = Path(temp_dir)
                path = root / "Localization" / relative
                path.parent.mkdir(parents=True)
                path.write_text(
                    json.dumps([{
                        "key": branch["key"],
                        "original": "⟦First:01⟧ ⟦Second:02⟧",
                        "translation": "⟦First:01⟧ ⟦Second:02⟧",
                        "stage": 0,
                    }], ensure_ascii=False),
                    encoding="utf-8",
                )
                snapshot = load_translation_snapshot(
                    root / "Localization", allowlist=(relative,)
                )

                with self.assertRaisesRegex(
                    ImportValidationError, "branch-flush slot capture order"
                ):
                    compile_publication_groups(snapshot, registry, root)

    def test_preview_text_removes_only_cjk_whitespace_at_fragment_seams(self):
        rules = PunctuationRules(
            enabled=True,
            max_passes=64,
            cjk_only=True,
            ignore_spaces_between=True,
            repeat_until_stable=True,
            remove_cjk_interword_spaces=True,
            replacements=(("!!", "！"),),
        )

        actual = compose_runtime_fragments(
            ("内 部 \t", "  黑豹", " English ", " 狼"), rules
        )

        self.assertEqual(actual, "内 部黑豹 English  狼")

    def test_preview_text_loads_and_applies_runtime_rules_to_stability(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            path = Path(temp_dir) / "defaults/mods/SorceryFontHook.ini"
            path.parent.mkdir(parents=True)
            path.write_text(
                "[punctuation]\n"
                "enabled=on\n"
                "max_passes=64\n"
                "cjk_only=on\n"
                "ignore_spaces_between=on\n"
                "repeat_until_stable=on\n"
                "remove_cjk_interword_spaces=on\n"
                "[punctuation_replace]\n"
                "!!=！\n"
                "！，=！\n",
                encoding="utf-8",
            )

            rules = load_punctuation_rules(Path(temp_dir))
            player = Path(temp_dir) / "mods/SorceryFontHook.ini"
            player.parent.mkdir()
            player.write_text(path.read_text(encoding="utf-8").replace("enabled=on", "enabled=off"), encoding="utf-8")
            self.assertFalse(load_punctuation_rules(Path(temp_dir)).enabled)
            player.write_text("[settings]\n[replace]\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "punctuation rules"):
                load_punctuation_rules(Path(temp_dir))

        self.assertEqual(apply_punctuation_rules("好!!，", rules), "好！")
        self.assertEqual(apply_punctuation_rules("wow!!", rules), "wow!!")

    def test_preview_text_rules_fail_closed_when_missing_or_invalid(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            with self.assertRaisesRegex(ValueError, "punctuation rules"):
                load_punctuation_rules(root / "missing.ini")
            invalid = root / "invalid.ini"
            invalid.write_text(
                "[settings]\nenabled=on\n[replace]\n!!=！\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "punctuation rules"):
                load_punctuation_rules(invalid)

    def test_preview_text_release_rules_cover_tagged_chinese_and_collisions(self):
        rules = load_punctuation_rules()
        for source, expected in (
            ("<i>刺客</i>..", "<i>刺客</i>。"),
            ("<i>他</i>,.", "<i>他</i>。"),
            ("<i>……，</i>。", "<i>……。</i>"),
            ("<i>……。</i>。", "<i>……。</i>"),
            ("<i>他，</i><b>”。</b>", "<i>他。</i><b>”</b>"),
            ("他，\u3000\u00a0。", "他。"),
            ("他！.她？。他！？她？！", "他！她？他！？她？！"),
            ("她，、他说；。他——。", "她，他说。他——"),
            ("他。<br>。他。<t>。他。<p>。", "他。<br>。他。<t>。他。<p>。"),
            ("<i title='刺客..'>English</i>..", "<i title='刺客..'>English</i>.."),
        ):
            with self.subTest(source=source):
                self.assertEqual(apply_punctuation_rules(source, rules), expected)

    def test_preview_diagnostics_share_inline_tag_and_spacing_rules(self):
        diagnostics = diagnose_preview_text('<i title="。。">他。</i>。好！\u3000。再见。<br>。', load_punctuation_rules())
        self.assertEqual(diagnostics["duplicate_punctuation"], ["。</i>。", "！\u3000。"])

    def test_preview_text_rule_limit_accepts_192_and_logs_larger_tables(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            path = Path(temp_dir) / "punctuation.ini"
            config = (
                "[punctuation]\nenabled=on\nmax_passes=64\ncjk_only=on\n"
                "ignore_spaces_between=on\nrepeat_until_stable=on\n[punctuation_replace]\n"
                + "".join(f"{number}=。\n" for number in range(100, 292))
            )
            path.write_text(config, encoding="utf-8")
            self.assertEqual(len(load_punctuation_rules(path).replacements), 192)
            path.write_text(config + "292=。\n", encoding="utf-8")
            with self.assertLogs("packages.packager.preview_text", "WARNING") as messages:
                with self.assertRaisesRegex(ValueError, "punctuation rules"):
                    load_punctuation_rules(path)
            self.assertIn("exceed limit 192", messages.output[0])

    def _compile_shared_runtime_fixture(self, mutate=None, *, preview_templates=False):
        registry_bytes = (
            (SHARED_RUNTIME_FIXTURE / "registry.json").read_bytes().rstrip(b"\r\n")
            + b"\n"
        )
        registry = json.loads(registry_bytes)
        _mark_fixture_backend_supported(registry)
        if mutate is not None:
            mutate(registry)
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            fixture_rows = (SHARED_RUNTIME_FIXTURE / "translations.json").read_bytes()
            for relative in registry["translation_paths"]:
                path = translations / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(
                    fixture_rows
                    if relative == "Sorcery1/FightScenes/manticore_extract.csv.json"
                    else b"[]"
                )
            source = root / "unpacked" / "s1" / "FightScenes" / "manticore.json"
            source.parent.mkdir(parents=True)
            source.write_bytes(
                (SHARED_RUNTIME_FIXTURE / "source.json").read_bytes().rstrip(b"\r\n")
            )
            snapshot = load_translation_snapshot(
                translations, allowlist=tuple(registry["translation_paths"])
            )
            return (
                compile_publication_groups(snapshot, registry, root / "unpacked", preview_templates=preview_templates),
                registry_bytes,
            )

    def test_preview_backend_evidence_requires_explicit_opt_in_even_for_positive_stages(self):
        def mark_preview(registry):
            registry["preview_templates"] = True
            for entry in registry["entries"]:
                if entry.get("target_kind") == "concat-layout":
                    entry["backend_evidence"]["reason"] = "preview-structurally-validated-fight-scene"

        strict, _ = self._compile_shared_runtime_fixture(mark_preview)
        preview, _ = self._compile_shared_runtime_fixture(mark_preview, preview_templates=True)
        self.assertEqual(strict.layouts, ())
        self.assertTrue(preview.layouts)
        self.assertEqual(strict.skipped_groups, preview.publication_groups)

    def test_shared_native_runtime_fixture_accepts_wrapper_captures_byte_identically(self):
        compilation, registry_bytes = self._compile_shared_runtime_fixture()
        with tempfile.TemporaryDirectory() as temp_dir:
            output = Path(temp_dir) / "runtime-layouts.json"
            write_runtime_layouts(
                output, compilation, hashlib.sha256(registry_bytes).hexdigest()
            )
            actual = output.read_bytes()

        expected = (
            (SHARED_RUNTIME_FIXTURE / "runtime-layouts.json")
            .read_bytes()
            .rstrip(b"\r\n")
        )
        expected_hash = (
            (SHARED_RUNTIME_FIXTURE / "runtime-layouts.sha256")
            .read_text(encoding="ascii")
            .strip()
        )
        self.assertEqual(actual, expected)
        self.assertEqual(hashlib.sha256(actual).hexdigest(), expected_hash)

    def test_shared_runtime_fixture_rejects_non_direct_capture_paths(self):
        cases = (
            ("wrong sibling", "s1-fight-manticore/content/0"),
            ("deep descendant", "s1-fight-manticore/content/1/then/1"),
            ("nonexistent child", "s1-fight-manticore/content/9"),
        )
        for name, runtime_path in cases:
            def mutate(registry, runtime_path=runtime_path):
                registry["entries"][0]["captures"][0]["runtime_path"] = runtime_path

            with self.subTest(name=name), self.assertRaisesRegex(
                ValueError, "capture map"
            ):
                self._compile_shared_runtime_fixture(mutate)
            with self.subTest(name=name, preview=True), self.assertRaisesRegex(ImportValidationError, "capture map"):
                self._compile_shared_runtime_fixture(mutate, preview_templates=True)

    def test_shared_runtime_fixture_rejects_dependency_mismatch(self):
        def mutate(registry):
            registry["entries"][0]["dependencies"] = []

        with self.assertRaisesRegex(ValueError, "template dependencies"):
            self._compile_shared_runtime_fixture(mutate)

    def test_shared_runtime_fixture_accepts_concat_root_runtime_path_from_source_identity(self):
        compilation, _registry_bytes = self._compile_shared_runtime_fixture()

        self.assertEqual(len(compilation.layouts), 2)
        self.assertEqual(
            compilation.layouts[0].runtime_path,
            "s1-fight-manticore/content",
        )
        self.assertEqual(
            compilation.layouts[1].runtime_path,
            "s1-fight-manticore/content/1/then",
        )

    def test_shared_runtime_fixture_rejects_concat_root_runtime_path_not_from_source_identity(self):
        def mutate(registry):
            registry["entries"][0]["runtime_path"] = (
                "s1-fight-manticore/content/0"
            )

        with self.assertRaisesRegex(
            ValueError, "concat runtime path differs from source identity"
        ):
            self._compile_shared_runtime_fixture(mutate)

    def test_registry_builder_uses_configured_branch_inventory(self):
        counts = {
            "legacy_leaf_rows": 0,
            "legacy_active_leaf_targets": 0,
            "template_owned_rows": 0,
            "shadowed_aliases": 0,
            "template_rows": 0,
            "publication_groups": 0,
            "v2_active_leaf_targets": 0,
            "v3_active_targets": 0,
            "physical_files": 0,
            "branch_flush_windows": 7,
            "branch_flush_excluded": 378,
        }
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            source = root / "localization" / "source"
            source.mkdir(parents=True)
            inventory = source.parent / "body-branch-flush-v1-inventory.json"
            inventory.write_text(
                json.dumps({"schema_version": 1, "summary": {"accepted": 7, "excluded": 348}}),
                encoding="utf-8",
            )
            registry = {
                "schema": "sorcery-localization-import-manifest/v3",
                "counts": counts,
            }
            base = [
                "build_paratranz_registry.py",
                "--translations-root", str(root / "translations"),
                "--source-root", str(source),
                "--obb-root", str(root / "obbs"),
                "--output", str(root / "registry.json"),
            ]
            with (
                patch.object(build_paratranz_registry, "build_registry_v3", return_value=registry) as build_v3,
                patch.object(build_paratranz_registry, "load_story_documents", return_value={"s1": {}, "s2": {}}) as load,
                patch.object(build_paratranz_registry, "canonical_json_bytes", wraps=build_paratranz_registry.canonical_json_bytes) as encode,
                patch.object(sys, "argv", base),
            ):
                self.assertEqual(build_paratranz_registry.main(), 0)
                encode.assert_called_once_with(registry)
                self.assertEqual(json.loads((root / "registry.json").read_bytes()), registry)
                build_v3.assert_called_once()
                load.assert_called_once_with(source)

    def test_registry_v3_rejects_overlapping_windows_and_missing_leaf_entry(self):
        leaf = BranchLeaf("/stitches/foo/content/0", "text", "root")
        first = BranchFlushWindow(
            "s1", "/stitches/foo/content", (0, 2), "a" * 64,
            (leaf,), (), ("root",),
        )
        overlap = BranchFlushWindow(
            "s1", "/stitches/foo/content", (1, 3), "b" * 64,
            (BranchLeaf("/stitches/foo/content/1", "other", "root"),), (), ("root",),
        )
        empty_base = {
            "schema": "sorcery-localization-import-manifest/v3",
            "entries": [],
            "template_owned": [],
            "shadowed_entries": [],
            "counts": {"publication_groups": 0, "v2_active_targets": 0},
        }
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            with patch(
                "packages.packager.registry_v3.audit_branch_flush",
                return_value=BranchFlushAudit((first, overlap), ()),
            ), patch("packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS", ()), self.assertRaisesRegex(ImportValidationError, "overlap"):
                build_registry_v3(
                    root, root, root,
                    frozen_inventory={}, story_documents={"s1": {}},
                    snapshot=TranslationSnapshot((), (), _snapshot_digest((), ())),
                )

            relative = "Sorcery1/Sorcery1_Localization.csv.json"
            path = root / relative
            path.parent.mkdir(parents=True)
            path.write_text(
                json.dumps(
                    [
                        {
                            "key": branch_flush_template_key(first),
                            "original": branch_flush_template(first).original,
                            "translation": "",
                            "stage": 0,
                        }
                    ],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            with (
                patch(
                    "packages.packager.registry_v3.audit_branch_flush",
                    return_value=BranchFlushAudit((first,), ()),
                ),
                patch(
                    "packages.packager.registry_v3._build_registry_entries",
                    return_value=empty_base,
                ),
                patch(
                    "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                    (relative,),
                ),
                self.assertRaisesRegex(ImportValidationError, "leaf.*missing"),
            ):
                build_registry_v3(
                    root, root, root,
                    frozen_inventory={}, story_documents={"s1": {}},
                )

    def test_parser_accepts_arbitrary_slot_order_and_emits_tagged_operations(self):
        slots = (_slot(1, "First"), _slot(2, "Second"))

        operations = parse_template_operations("先⟦Second:02⟧，后⟦First:01⟧。", slots)

        self.assertEqual(
            operations,
            (
                LayoutOperation(kind="literal", text="先"),
                LayoutOperation(kind="slot", slot=2),
                LayoutOperation(kind="literal", text="，后"),
                LayoutOperation(kind="slot", slot=1),
                LayoutOperation(kind="literal", text="。"),
            ),
        )

    def test_spell_failure_template_requires_each_of_four_slots_once_and_allows_reordering(self):
        slots = (
            _slot(1, "Spell"),
            _slot(2, "Attempt"),
            _slot(3, "Fails"),
            _slot(4, "Weak"),
        )
        operations = parse_template_operations(
            "失效：⟦Weak:04⟧；固定结构⟦Fails:03⟧。⟦Spell:01⟧⟦Attempt:02⟧",
            slots,
        )

        self.assertEqual(
            [(operation.kind, operation.text, operation.slot) for operation in operations],
            [
                ("literal", "失效：", None),
                ("slot", None, 4),
                ("literal", "；固定结构", None),
                ("slot", None, 3),
                ("literal", "。", None),
                ("slot", None, 1),
                ("slot", None, 2),
            ],
        )

        for invalid in (
            "⟦Weak:04⟧⟦Fails:03⟧⟦Spell:01⟧",
            "⟦Weak:04⟧⟦Fails:03⟧⟦Spell:01⟧⟦Attempt:02⟧⟦Attempt:02⟧",
        ):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(
                ValueError, "missing template token|duplicate template token"
            ):
                parse_template_operations(invalid, slots)

    def test_parser_accepts_a_long_expression_with_postpositive_optional_clause(self):
        """Long fixed text may move around slots, while an optional slot stays explicit."""
        optional = SlotSpec(
            2,
            "OptionalClause",
            "/content/2",
            "/content/2",
            "condition: HasClause",
            True,
            "afterwards",
        )
        slots = (_slot(1, "Lead"), optional, _slot(3, "Tail"))
        long_prefix = "前置说明。" * 40_000
        text = (
            long_prefix
            + "⟦Tail:03⟧；"
            + "⟦Lead:01⟧"
            + "，然后是后置可选从句：⟦OptionalClause:02⟧。"
        )
        self.assertGreater(len(text.encode("utf-8")), 512 * 1024)

        operations = parse_template_operations(text, slots)

        self.assertEqual(
            [operation.slot for operation in operations if operation.kind == "slot"],
            [3, 1, 2],
        )
        self.assertEqual(operations[0].kind, "literal")
        self.assertEqual(operations[0].text, long_prefix)
        self.assertEqual(operations[-1].kind, "literal")
        self.assertEqual(operations[-1].text, "。")

    def test_parser_requires_postpositive_optional_clause_token_even_when_runtime_value_may_be_empty(self):
        optional = SlotSpec(
            1,
            "OptionalClause",
            "/content/0",
            "/content/0",
            "condition: HasClause",
            True,
            "afterwards",
        )

        with self.assertRaisesRegex(ValueError, "missing template token"):
            parse_template_operations("前文。", (optional,))

        operations = parse_template_operations(
            "前文。⟦OptionalClause:01⟧。", (optional,)
        )
        self.assertEqual(
            operations,
            (
                LayoutOperation(kind="literal", text="前文。"),
                LayoutOperation(kind="slot", slot=1),
                LayoutOperation(kind="literal", text="。"),
            ),
        )

    def test_parser_rejects_missing_duplicate_unknown_and_damaged_tokens(self):
        slots = (_slot(1, "First"), _slot(2, "Second"))
        invalid = {
            "missing": "⟦First:01⟧",
            "duplicate": "⟦First:01⟧⟦First:01⟧⟦Second:02⟧",
            "unknown": "⟦First:01⟧⟦Other:02⟧",
            "damaged": "⟦First:01⟧⟦Second:02",
            "reserved": "⟦First:01⟧ literal ⟧ ⟦Second:02⟧",
        }
        for label, text in invalid.items():
            with self.subTest(label=label), self.assertRaisesRegex(
                ValueError, "token|delimiter"
            ):
                parse_template_operations(text, slots)

    def test_registry_v3_classifies_parent_groups_captures_and_template_owned_glue(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)

            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                first = build_registry_v3(translations, sources, obbs)
                second = build_registry_v3(translations, sources, obbs)

        self.assertEqual(first, second)
        self.assertEqual(first["schema"], "sorcery-localization-import-manifest/v3")
        self.assertEqual(first["translation_paths"], [RELATIVE])
        self.assertEqual(
            first["counts"],
            {
                "legacy_leaf_rows": 6,
                "legacy_active_leaf_targets": 6,
                "template_owned_rows": 3,
                "shadowed_aliases": 0,
                "template_rows": 2,
                "publication_groups": 1,
                "v3_active_targets": 5,
                "branch_flush_template_rows": 0,
                "branch_flush_windows": 0,
                "branch_flush_excluded": 0,
                "physical_files": 1,
            },
        )
        templates = {
            entry["layout_id"]: entry
            for entry in first["entries"]
            if entry.get("target_kind") == "concat-layout"
        }
        parent, child = specs
        self.assertEqual(templates[parent.layout_id]["dependencies"], [child.layout_id])
        self.assertEqual(templates[child.layout_id]["parent_layout_id"], parent.layout_id)
        self.assertEqual(
            templates[parent.layout_id]["captures"],
            [
                {
                    "slot": 1,
                    "runtime_path": "s1-fight-fixture" + parent.slots[0].runtime_path,
                }
            ],
        )
        self.assertEqual(
            {entry["json_pointer"] for entry in first["template_owned"]},
            {"/content/0", "/content/1/then/0", "/content/2"},
        )
        self.assertTrue(
            all(entry["reason"] == "template-owned" for entry in first["template_owned"])
        )
        otherwise = next(entry for entry in first["entries"] if ".else." in entry["key"])
        self.assertEqual(otherwise["json_pointer"], "/content/1/otherwise/0")
        self.assertIn(".else.", otherwise["key"])
        document = first["documents"][0]
        container = first["containers"][0]
        self.assertEqual(
            templates[parent.layout_id]["source_document_sha256"], document["source_sha256"]
        )
        self.assertEqual(
            templates[parent.layout_id]["source_obb_sha256"], container["source_obb_sha256"]
        )

    def test_registry_v3_routes_source_only_templates_to_review_without_runtime_layouts(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            document = {
                "source_only": [
                    {"cycle": ["one", "two"]},
                    {"tag": ["red", "blue"]},
                ],
                "normal": [
                    "Before ",
                    {"cycle": ["one", "two"]},
                    ".",
                ],
            }
            source_path = sources / "s1" / "FightScenes" / "fixture.json"
            source_path.parent.mkdir(parents=True)
            source_path.write_text(json.dumps(document), encoding="utf-8")
            specs = discover_templates(RELATIVE, "s1-fight-fixture", document)
            source_only, normal = (
                next(spec for spec in specs if spec.source_pointer == "/source_only"),
                next(spec for spec in specs if spec.source_pointer == "/normal"),
            )
            rows = [
                {
                    "key": source_only.key,
                    "original": source_only.canonical_original,
                    "translation": source_only.canonical_original,
                    "stage": 3,
                },
                {
                    "key": normal.key,
                    "original": normal.canonical_original,
                    "translation": normal.canonical_original.replace("Before ", "前缀 ").replace(".", "。"),
                    "stage": 3,
                },
                {"key": "Sorcery1.fixture.source_only.0.cycle.0", "original": "one", "translation": "一", "stage": 3},
                {"key": "Sorcery1.fixture.source_only.0.cycle.1", "original": "two", "translation": "二", "stage": 3},
                {"key": "Sorcery1.fixture.source_only.1.tag.0", "original": "red", "translation": "红", "stage": 3},
                {"key": "Sorcery1.fixture.source_only.1.tag.1", "original": "blue", "translation": "蓝", "stage": 3},
                {"key": "Sorcery1.fixture.normal.0", "original": "Before ", "translation": "前缀 ", "stage": 3},
                {"key": "Sorcery1.fixture.normal.1.cycle.0", "original": "one", "translation": "一", "stage": 3},
                {"key": "Sorcery1.fixture.normal.1.cycle.1", "original": "two", "translation": "二", "stage": 3},
                {"key": "Sorcery1.fixture.normal.2", "original": ".", "translation": "。", "stage": 3},
            ]
            translation_path = translations / RELATIVE
            translation_path.parent.mkdir(parents=True)
            translation_path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            obbs.mkdir()
            (obbs / "s1.obb").write_bytes(b"fixture-obb")

            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ), patch(
                "packages.packager.registry_v3.backend_evidence_for_layout",
                return_value={
                    "backend": "concat-v2",
                    "contract_id": CONCAT_V2_CONTRACT_ID,
                    "status": "supported",
                    "reason": "mock-supported",
                },
            ):
                registry = build_registry_v3(translations, sources, obbs)
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))
            compilation = compile_publication_groups(snapshot, registry, sources)

        self.assertEqual(
            [entry.get("target_kind") for entry in registry["entries"]].count("concat-layout"),
            1,
        )
        self.assertEqual(
            [entry["key"] for entry in registry["review_only_entries"]],
            [source_only.key],
        )
        self.assertEqual(len(compilation.layouts), 1)
        self.assertEqual(compilation.layouts[0].layout_id, normal.layout_id)
        self.assertEqual(compilation.publication_groups, (normal.layout_id,))

    def test_compiler_rejects_forged_concat_entry_for_source_only_discovery(self):
        """Registry metadata cannot promote a dynamic-only source into runtime."""

        document = {
            "content": [
                {"cycle": ["one", "two"]},
                {"tag": ["red", "blue"]},
            ]
        }
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            source_path = sources / "s1" / "FightScenes" / "fixture.json"
            source_path.parent.mkdir(parents=True)
            source_path.write_text(json.dumps(document), encoding="utf-8")
            source_only = discover_templates(
                RELATIVE, "s1-fight-fixture", document
            )[0]
            rows = [
                {
                    "key": source_only.key,
                    "original": source_only.canonical_original,
                    "translation": source_only.canonical_original,
                    "stage": 3,
                },
                {
                    "key": "Sorcery1.fixture.content.0.cycle.0",
                    "original": "one",
                    "translation": "一",
                    "stage": 3,
                },
                {
                    "key": "Sorcery1.fixture.content.0.cycle.1",
                    "original": "two",
                    "translation": "二",
                    "stage": 3,
                },
                {
                    "key": "Sorcery1.fixture.content.1.tag.0",
                    "original": "red",
                    "translation": "红",
                    "stage": 3,
                },
                {
                    "key": "Sorcery1.fixture.content.1.tag.1",
                    "original": "blue",
                    "translation": "蓝",
                    "stage": 3,
                },
            ]
            translation_path = translations / RELATIVE
            translation_path.parent.mkdir(parents=True)
            translation_path.write_text(
                json.dumps(rows, ensure_ascii=False), encoding="utf-8"
            )
            obbs.mkdir()
            (obbs / "s1.obb").write_bytes(b"fixture-obb")

            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)

            review_entry = registry["review_only_entries"].pop()
            registry["counts"]["review_only_rows"] = 0
            document_record = registry["documents"][0]
            container_record = registry["containers"][0]
            registry["entries"].append(
                {
                    **review_entry,
                    "target_kind": "concat-layout",
                    "document": document_record["id"],
                    "json_pointer": source_only.source_pointer,
                    "layout_id": source_only.layout_id,
                    "runtime_path": document_record["id"] + source_only.source_pointer,
                    "publication_group": source_only.layout_id,
                    "parent_layout_id": None,
                    "dependencies": [],
                    "captures": [
                        {
                            "slot": slot.number,
                            "runtime_path": document_record["id"] + slot.runtime_path,
                        }
                        for slot in source_only.slots
                    ],
                    "source_fingerprint": source_only.source_fingerprint,
                    "source_document_sha256": document_record["source_sha256"],
                    "source_obb_sha256": container_record["source_obb_sha256"],
                    "adapter": document_record["adapter"],
                    "adapter_version": document_record["adapter_version"],
                    "backend_evidence": {
                        "backend": "concat-v2",
                        "contract_id": CONCAT_V2_CONTRACT_ID,
                        "status": "supported",
                        "reason": "test-forged-metadata",
                    },
                }
            )
            snapshot = load_translation_snapshot(
                translations, allowlist=(RELATIVE,)
            )

            with self.assertRaisesRegex(
                ImportValidationError,
                "non-publishable source template in publication entries",
            ):
                compile_publication_groups(snapshot, registry, sources)

    def test_registry_v3_keeps_direct_story_key_and_records_shadowed_l_alias(self):
        relative = "Sorcery1/Sorcery1_trans.json.json"
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            path = translations / relative
            path.parent.mkdir(parents=True)
            path.write_text(
                json.dumps(
                    [
                        {"key": "L0_0", "original": "hello", "translation": "旧", "stage": 3},
                        {"key": "intro.0", "original": "hello", "translation": "新", "stage": 3},
                    ],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            story = sources / "s1_stub"
            story.mkdir(parents=True)
            (story / "Sorcery1Reference.json").write_text(
                json.dumps({"stitches": {"intro": {"content": ["hello"]}}}),
                encoding="utf-8",
            )
            (story / "Sorcery1.json").write_text(
                json.dumps({"indexed-content": {"ranges": {"intro": "0 1"}}}),
                encoding="utf-8",
            )
            obbs.mkdir()
            (obbs / "s1_stub.obb").write_bytes(b"story")

            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (relative,),
            ):
                registry = build_registry_v3(translations, sources, obbs)

        self.assertEqual([entry["key"] for entry in registry["entries"]], ["intro.0"])
        self.assertEqual(registry["shadowed"], [f"{relative}::L0_0"])
        self.assertEqual(registry["counts"]["legacy_active_leaf_targets"], 1)

    def test_registry_v3_attaches_deep_layout_through_condition_only_wrappers(self):
        relative = "Sorcery1/FightScenes/deep_extract.csv.json"
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            document = {
                "content": [
                    "root ",
                    {
                        "condition": "Outer",
                        "then": "outer",
                        "otherwise": [
                            {
                                "condition": "Inner",
                                "then": "inner",
                                "otherwise": [
                                    "child ", {"cycle": ["one", "two"]}
                                ],
                            }
                        ],
                    },
                    ".",
                ]
            }
            source_path = sources / "s1" / "FightScenes" / "deep.json"
            source_path.parent.mkdir(parents=True)
            source_path.write_text(json.dumps(document), encoding="utf-8")
            parent, wrapper, child = discover_templates(relative, "s1-fight-deep", document)
            self.assertEqual(wrapper.source_pointer, "/content/1/otherwise")
            self.assertEqual(wrapper.parent_layout_id, parent.layout_id)
            self.assertEqual(child.source_pointer, "/content/1/otherwise/0/otherwise")
            self.assertEqual(child.parent_layout_id, wrapper.layout_id)
            rows = [
                {
                    "key": spec.key,
                    "original": spec.canonical_original,
                    "translation": spec.canonical_original,
                    "stage": 0,
                }
                for spec in (parent, wrapper, child)
            ]
            rows.extend(
                [
                    {"key": "Sorcery1.deep.content.0", "original": "root ", "translation": "根", "stage": 0},
                    {"key": "Sorcery1.deep.content.1.then", "original": "outer", "translation": "外", "stage": 0},
                    {"key": "Sorcery1.deep.content.1.else.0.then", "original": "inner", "translation": "内", "stage": 0},
                    {"key": "Sorcery1.deep.content.1.else.0.else.0", "original": "child ", "translation": "子", "stage": 0},
                    {"key": "Sorcery1.deep.content.1.else.0.else.1.cycle.0", "original": "one", "translation": "甲", "stage": 0},
                    {"key": "Sorcery1.deep.content.1.else.0.else.1.cycle.1", "original": "two", "translation": "乙", "stage": 0},
                    {"key": "Sorcery1.deep.content.2", "original": ".", "translation": "。", "stage": 0},
                ]
            )
            translation_path = translations / relative
            translation_path.parent.mkdir(parents=True)
            translation_path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            obbs.mkdir()
            (obbs / "s1.obb").write_bytes(b"deep")

            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (relative,),
            ):
                registry = build_registry_v3(translations, sources, obbs)

        templates = {
            entry["layout_id"]: entry
            for entry in registry["entries"]
            if entry.get("target_kind") == "concat-layout"
        }
        self.assertEqual(templates[parent.layout_id]["dependencies"], [child.layout_id])
        self.assertEqual(
            templates[child.layout_id]["publication_group"], parent.layout_id
        )

    def test_compiler_emits_exact_runtime_schema_previews_and_identical_bytes(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))

            compilation = compile_publication_groups(snapshot, registry, sources)

            self.assertIsInstance(compilation, TemplateCompilation)
            self.assertEqual(compilation.publication_groups, (specs[0].layout_id,))
            self.assertEqual(compilation.skipped_groups, ())
            self.assertEqual(len(compilation.layouts), 2)
            self.assertTrue(all(isinstance(layout, CompiledLayout) for layout in compilation.layouts))
            layouts = {layout.layout_id: layout for layout in compilation.layouts}
            parent, child = specs
            self.assertEqual(layouts[parent.layout_id].dependencies, (child.layout_id,))
            self.assertEqual(
                layouts[parent.layout_id].operations,
                (
                    LayoutOperation(kind="literal", text="根"),
                    LayoutOperation(kind="slot", slot=1),
                    LayoutOperation(kind="literal", text="."),
                ),
            )
            previews = {preview.layout_id: preview for preview in compilation.previews}
            self.assertEqual(previews[child.layout_id].representative, "子甲")
            self.assertEqual(previews[parent.layout_id].representative, "根子甲.")
            self.assertEqual(previews[parent.layout_id].empty, "根.")
            self.assertEqual(
                previews[parent.layout_id].samples,
                ("根子甲.", "根.", "根子乙."),
            )

            first_path = root / "first.json"
            second_path = root / "second.json"
            digest = "a" * 64
            write_runtime_layouts(first_path, compilation, digest)
            write_runtime_layouts(second_path, compilation, digest)
            self.assertEqual(first_path.read_bytes(), second_path.read_bytes())
            encoded = json.loads(first_path.read_text(encoding="utf-8"))

        self.assertEqual(set(encoded), {"schema_version", "registry_sha256", "layouts"})
        self.assertEqual(encoded["schema_version"], 3)
        self.assertEqual(encoded["registry_sha256"], "a" * 64)
        self.assertEqual(
            set(encoded["layouts"][0]),
            {"backend", "layout_id", "runtime_path", "source_fingerprint", "captures", "operations", "dependencies"},
        )
        self.assertTrue(
            all(set(capture) == {"slot", "runtime_path"} for layout in encoded["layouts"] for capture in layout["captures"])
        )
        self.assertTrue(
            all(
                set(operation)
                == ({"kind", "text"} if operation["kind"] == "literal" else {"kind", "slot"})
                for layout in encoded["layouts"]
                for operation in layout["operations"]
            )
        )

    def test_compiler_applies_punctuation_once_per_preview_root_not_nested_layout(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))

            with patch(
                "packages.packager.template_compiler.apply_punctuation_rules",
                side_effect=lambda text, rules: f"<{text}>",
            ):
                compilation = compile_publication_groups(snapshot, registry, sources)

        previews = {preview.layout_id: preview for preview in compilation.previews}
        parent, child = specs
        self.assertEqual(previews[child.layout_id].representative, "<子甲>")
        self.assertEqual(previews[parent.layout_id].representative, "<根子甲.>")

    def test_compiler_fails_closed_without_explicit_punctuation_rules(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            missing = Path(temp_dir) / "missing.ini"
            with patch(
                "packages.packager.preview_text.PUNCTUATION_RULES_PATH",
                missing,
            ), self.assertRaisesRegex(ValueError, "punctuation rules"):
                self._compile_shared_runtime_fixture()

    def test_compiler_keeps_mixed_stage_atomic_group_as_draft(self):
        second_relative = "Sorcery1/FightScenes/second_extract.csv.json"
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            second_document = {
                "content": ["second ", {"cycle": ["one", "two"]}, "!"],
            }
            second_source = sources / "s1" / "FightScenes" / "second.json"
            second_source.write_text(json.dumps(second_document), encoding="utf-8")
            second_spec = discover_templates(
                second_relative, "s1-fight-second", second_document
            )[0]
            second_path = translations / second_relative
            second_path.parent.mkdir(parents=True, exist_ok=True)
            second_path.write_text(
                json.dumps(
                    [{
                        "key": second_spec.key,
                        "original": second_spec.canonical_original,
                        "translation": second_spec.canonical_original,
                        "stage": 3,
                    }, {
                        "key": "Sorcery1.second.content.0",
                        "original": "second ",
                        "translation": "第二",
                        "stage": 3,
                    }],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE, second_relative),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            path = translations / RELATIVE
            rows = json.loads(path.read_text(encoding="utf-8"))
            next(row for row in rows if row["key"] == specs[1].key)["stage"] = 0
            next(row for row in rows if row["original"] == "one")["stage"] = 0
            path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            snapshot = load_translation_snapshot(
                translations, allowlist=(RELATIVE, second_relative)
            )

            compilation = compile_publication_groups(snapshot, registry, sources)

            registry["preview_templates"] = True
            for entry in registry["entries"]:
                if entry.get("publication_group") == specs[0].layout_id and "backend_evidence" in entry:
                    entry["backend_evidence"]["reason"] = "preview-structurally-validated-fight-scene"
            preview = compile_publication_groups(snapshot, registry, sources, preview_templates=True)
            self.assertEqual(set(preview.publication_groups), {specs[0].layout_id, second_spec.layout_id})
            self.assertEqual(preview.preview_issues, ())
            self.assertTrue(any("子甲" in item.representative for item in preview.previews))
            self.assertEqual(compile_publication_groups(snapshot, registry, sources), compilation)

            leaf = next(row for row in rows if row["original"] == "one")
            previous = leaf["translation"]
            leaf["translation"] = " "
            parent = next(row for row in rows if row["key"] == specs[0].key)
            parent["translation"] = parent["translation"].removesuffix(".") + "后"
            path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            spaced = load_translation_snapshot(translations, allowlist=snapshot.relative_paths)
            rendered = compile_publication_groups(spaced, registry, sources, preview_templates=True)
            self.assertIn("根子 后", [item.representative for item in rendered.previews])
            leaf["translation"] = previous

            child = next(row for row in rows if row["key"] == specs[1].key)
            for stage, text, reason in (
                (0, "", None), (0, " \t", None), (-1, child["original"], None),
                (0, child["original"], None), (0, "\u3000" + child["original"] + "\t", None),
                (0, "漏槽", "missing template token"), (1, "⟦", "reserved template delimiter"),
                (0, " ", "missing template token"),
                (0, "⟦Unknown:01⟧", "unknown template token"),
            ):
                with self.subTest(stage=stage, text=text):
                    child.update(stage=stage, translation=text)
                    path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
                    altered = load_translation_snapshot(translations, allowlist=snapshot.relative_paths)
                    result = compile_publication_groups(altered, registry, sources, preview_templates=True)
                    self.assertEqual(result.publication_groups, (second_spec.layout_id,))
                    self.assertEqual(result.skipped_groups, (specs[0].layout_id,))
                    self.assertEqual(result.emitted_layouts, compilation.emitted_layouts)
                    if reason:
                        issue, = result.preview_issues
                        self.assertEqual(issue.exact_identity, (RELATIVE, child["key"], child["original"]))
                        self.assertEqual((issue.publication_group, issue.layout_id), (specs[0].layout_id, specs[1].layout_id))
                        self.assertIn(reason, issue.reason)
                    else:
                        self.assertEqual(result.preview_issues, ())

            registry["preview_templates"] = "true"
            with self.assertRaisesRegex(ImportValidationError, "preview_templates must be a boolean"):
                compile_publication_groups(snapshot, registry, sources, preview_templates=True)

        self.assertEqual(compilation.publication_groups, (second_spec.layout_id,))
        self.assertEqual(compilation.skipped_groups, (specs[0].layout_id,))
        self.assertEqual(
            tuple(layout.layout_id for layout in compilation.layouts),
            (second_spec.layout_id,),
        )

    def test_compiler_keeps_mixed_parent_child_backend_evidence_atomic(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            entries = {
                entry["layout_id"]: entry
                for entry in registry["entries"]
                if entry.get("target_kind") == "concat-layout"
            }
            entries[specs[0].layout_id]["backend_evidence"] = {
                "backend": "concat-v2",
                "contract_id": CONCAT_V2_CONTRACT_ID,
                "status": "supported",
                "reason": "test-exact-runtime-observation",
            }
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))

            compilation = compile_publication_groups(snapshot, registry, sources)

        self.assertEqual(compilation.publication_groups, ())
        self.assertEqual(compilation.skipped_groups, (specs[0].layout_id,))
        self.assertEqual(compilation.layouts, ())

    def test_compiler_rejects_malformed_backend_evidence_before_stage_zero_skip(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            layout = next(
                entry for entry in registry["entries"]
                if entry.get("layout_id") == specs[0].layout_id
            )
            layout["backend_evidence"] = {}
            rows_path = translations / RELATIVE
            rows = json.loads(rows_path.read_text(encoding="utf-8"))
            next(row for row in rows if row["key"] == specs[0].key)["stage"] = 0
            rows_path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))

            with self.assertRaisesRegex(ImportValidationError, "backend evidence"):
                compile_publication_groups(snapshot, registry, sources)
            with self.assertRaisesRegex(ImportValidationError, "backend evidence"):
                compile_publication_groups(snapshot, registry, sources, preview_templates=True)

    def test_compiler_rejects_nonempty_wrong_backend_contract_id(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            layout = next(
                entry for entry in registry["entries"]
                if entry.get("layout_id") == specs[0].layout_id
            )
            layout["backend_evidence"]["contract_id"] = "nonempty-but-wrong-contract"
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))

            with self.assertRaisesRegex(ImportValidationError, "backend evidence"):
                compile_publication_groups(snapshot, registry, sources)

    def test_compiler_rejects_conflicting_selected_canonical_route_owners(self):
        first = "Sorcery1/Sorcery1_Localization.csv.json"
        second = "Sorcery1/Sorcery1_trans.json.json"
        document = {
            "stitches": {
                "intro": {"content": ["Before ", {"cycle": ["left", "right"]}, "."]},
            }
        }
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            source_path = sources / "s1_stub" / "Sorcery1Reference.json"
            source_path.parent.mkdir(parents=True)
            source_bytes = json.dumps(document, ensure_ascii=False).encode("utf-8")
            source_path.write_bytes(source_bytes)
            first_spec = discover_templates(first, "s1-reference", document)[0]
            second_spec = discover_templates(second, "s1-reference", document)[0]

            def sentinel(value):
                return {
                    "type": "string",
                    "value": value,
                    "utf8_sha256": hashlib.sha256(value.encode("utf-8")).hexdigest(),
                }

            def entry_for(spec):
                return {
                    "translation_file": spec.relative_path,
                    "key": spec.key,
                    "document": "s1-reference",
                    "json_pointer": spec.source_pointer,
                    "original_sentinel": sentinel(spec.canonical_original),
                    "target_kind": "concat-layout",
                    "layout_id": spec.layout_id,
                    "runtime_path": "s1-reference" + spec.source_pointer,
                    "publication_group": spec.layout_id,
                    "parent_layout_id": None,
                    "dependencies": [],
                    "captures": [
                        {
                            "slot": slot.number,
                            "runtime_path": "s1-reference" + slot.runtime_path,
                        }
                        for slot in spec.slots
                    ],
                    "source_fingerprint": spec.source_fingerprint,
                }

            for spec in (first_spec, second_spec):
                path = translations / spec.relative_path
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(
                    json.dumps(
                        [{
                            "key": spec.key,
                            "original": spec.canonical_original,
                            "translation": spec.canonical_original,
                            "stage": 3,
                        }],
                        ensure_ascii=False,
                    ),
                    encoding="utf-8",
                )
            registry = {
                "schema": "sorcery-localization-import-manifest/v3",
                "translation_paths": [first, second],
                "branch_flush_windows": [],
                "documents": [{
                    "id": "s1-reference",
                    "source_sha256": hashlib.sha256(source_bytes).hexdigest(),
                }],
                "entries": [entry_for(first_spec), entry_for(second_spec)],
                "template_owned": [],
                "shadowed_entries": [],
            }
            snapshot = load_translation_snapshot(translations, allowlist=(first, second))

            with self.assertRaisesRegex(ImportValidationError, "conflicting selected source layout"):
                compile_publication_groups(snapshot, registry, sources)

    def test_compiler_rejects_capture_path_not_derived_from_its_document_and_slot(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            tampered = copy.deepcopy(registry)
            parent = next(
                entry
                for entry in tampered["entries"]
                if entry.get("layout_id") == specs[0].layout_id
            )
            parent["captures"][0]["runtime_path"] = "s1-fight-other/content/1"
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))

            with self.assertRaisesRegex(ValueError, "capture map"):
                compile_publication_groups(snapshot, tampered, sources)

    def test_compiler_uses_current_source_fingerprint_as_diagnostics_only(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            source_path = sources / "s1" / "FightScenes" / "fixture.json"
            document = json.loads(source_path.read_text(encoding="utf-8"))
            document["content"][1]["then"][1]["cycle"].append("three")
            source_path.write_text(json.dumps(document), encoding="utf-8")
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))
            current_spec = discover_templates(
                RELATIVE,
                "s1-fight-fixture",
                document,
            )[0]

            compilation = compile_publication_groups(snapshot, registry, sources)

        self.assertEqual(compilation.publication_groups, (current_spec.layout_id,))
        self.assertEqual(compilation.skipped_groups, ())
        # The registry's old fingerprint is not a compatibility gate.  The
        # current structural value is refreshed only for the native diagnostic
        # field; exact identity, pointer, and slot topology remain validated.
        self.assertEqual(
            compilation.layouts[0].source_fingerprint,
            current_spec.source_fingerprint,
        )

    def test_compiler_ignores_whole_document_sha_when_structure_is_unchanged(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            source_path = sources / "s1" / "FightScenes" / "fixture.json"
            document = json.loads(source_path.read_text(encoding="utf-8"))
            source_path.write_text(
                json.dumps(document, ensure_ascii=False, indent=2),
                encoding="utf-8",
            )
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))

            compilation = compile_publication_groups(snapshot, registry, sources)

        self.assertEqual(
            compilation.publication_groups,
            (specs[0].layout_id,),
        )

    def test_previews_translate_and_correlate_condition_random_and_sequence_branches(self):
        relative = "Sorcery1/FightScenes/preview_extract.csv.json"
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            document = {
                "content": [
                    {"condition": "Shared", "then": "left", "otherwise": ""},
                    " + ",
                    {"condition": "Shared", "then": "right", "otherwise": ""},
                    " / ",
                    {"random": ["random0", "random1"]},
                    " / ",
                    {"sequence": ["seq0", "seq1", "seq2"]},
                    " / ",
                    {"sequence": ["phase0", "phase1", "phase2"]},
                ]
            }
            source_path = sources / "s1" / "FightScenes" / "preview.json"
            source_path.parent.mkdir(parents=True)
            source_path.write_text(json.dumps(document), encoding="utf-8")
            spec = discover_templates(relative, "s1-fight-preview", document)[0]
            tokens = [f"⟦{slot.name}:{slot.number:02d}⟧" for slot in spec.slots]
            rows = [
                {
                    "key": spec.key,
                    "original": spec.canonical_original,
                    "translation": f"{tokens[0]}+{tokens[1]}/{tokens[2]}/{tokens[3]}/{tokens[4]}",
                    "stage": 3,
                },
                {"key": "Sorcery1.preview.content.0.then", "original": "left", "translation": "左", "stage": 3},
                {"key": "Sorcery1.preview.content.0.else", "original": "", "translation": "", "stage": 3},
                {"key": "Sorcery1.preview.content.1", "original": " + ", "translation": "+", "stage": 3},
                {"key": "Sorcery1.preview.content.2.then", "original": "right", "translation": "右", "stage": 3},
                {"key": "Sorcery1.preview.content.2.else", "original": "", "translation": "", "stage": 3},
                {"key": "Sorcery1.preview.content.3", "original": " / ", "translation": "/", "stage": 3},
                {"key": "Sorcery1.preview.content.4.random.0", "original": "random0", "translation": "随甲", "stage": 3},
                {"key": "Sorcery1.preview.content.4.random.1", "original": "random1", "translation": "随乙", "stage": 3},
                {"key": "Sorcery1.preview.content.5", "original": " / ", "translation": "/", "stage": 3},
                {"key": "Sorcery1.preview.content.6.sequence.0", "original": "seq0", "translation": "序一", "stage": 3},
                {"key": "Sorcery1.preview.content.6.sequence.1", "original": "seq1", "translation": "序二", "stage": 3},
                {"key": "Sorcery1.preview.content.6.sequence.2", "original": "seq2", "translation": "序三", "stage": 3},
                {"key": "Sorcery1.preview.content.7", "original": " / ", "translation": "/", "stage": 3},
                {"key": "Sorcery1.preview.content.8.sequence.0", "original": "phase0", "translation": "阶一", "stage": 3},
                {"key": "Sorcery1.preview.content.8.sequence.1", "original": "phase1", "translation": "阶二", "stage": 3},
                {"key": "Sorcery1.preview.content.8.sequence.2", "original": "phase2", "translation": "阶三", "stage": 3},
            ]
            translation_path = translations / relative
            translation_path.parent.mkdir(parents=True)
            translation_path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            obbs.mkdir()
            (obbs / "s1.obb").write_bytes(b"preview")
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (relative,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            snapshot = load_translation_snapshot(translations, allowlist=(relative,))

            first = compile_publication_groups(snapshot, registry, sources).previews[0]
            second = compile_publication_groups(snapshot, registry, sources).previews[0]

        self.assertEqual(first, second)
        self.assertEqual(first.representative, "左+右/随甲/序一/阶一")
        self.assertEqual(first.empty, "+/随甲/序一/阶一")
        self.assertEqual(
            first.samples,
            (
                "左+右/随甲/序一/阶一",
                "+/随甲/序一/阶一",
                "左+右/随乙/序一/阶一",
                "左+右/随甲/序二/阶二",
                "左+右/随甲/序三/阶三",
            ),
        )
        self.assertLessEqual(len(first.samples), 64)
        for sample in first.samples:
            self.assertEqual("左" in sample, "右" in sample)
            phases = [
                (f"序{number}" in sample, f"阶{number}" in sample)
                for number in ("一", "二", "三")
            ]
            self.assertTrue(all(left == right for left, right in phases))

    def test_parser_enforces_slot_and_template_output_limits(self):
        too_many = tuple(_slot(index, f"Slot{index}") for index in range(1, 66))
        with self.assertRaisesRegex(ValueError, "limit"):
            parse_template_operations("", too_many)
        with self.assertRaisesRegex(ValueError, "limit"):
            parse_template_operations("文" * (1024 * 1024), ())

    def test_dependency_validation_bounds_long_chains_and_cycles_before_descent(self):
        length = 2_000

        def layouts(*, cycle: bool) -> dict[str, CompiledLayout]:
            result = {}
            for index in range(length):
                dependency = (
                    (str(index + 1),)
                    if index + 1 < length
                    else (("0",) if cycle else ())
                )
                result[str(index)] = CompiledLayout(
                    layout_id=str(index),
                    runtime_path=f"/layout/{index}",
                    source_fingerprint="a" * 64,
                    captures=(),
                    operations=(),
                    dependencies=dependency,
                )
            return result

        for cycle in (False, True):
            with self.subTest(cycle=cycle), self.assertRaisesRegex(
                ValueError, "dependency (depth|cycle)"
            ):
                _validate_dependency_depth(layouts(cycle=cycle))
        self.assertLess(MAX_DEPENDENCY_DEPTH, length)

    @staticmethod
    def _fixed_literal_proof(
        text: str, *, key: str = "removed.fixed", digest: str | None = None
    ) -> dict[str, object]:
        return {
            "translation_file": RELATIVE,
            "key": key,
            "original_sentinel": {
                "type": "string",
                "value": "fixed",
                "utf8_sha256": hashlib.sha256(b"fixed").hexdigest(),
            },
            "translation": text,
            "translation_utf8_sha256": (
                digest
                if digest is not None
                else hashlib.sha256(text.encode("utf-8")).hexdigest()
            ),
            "stage": 3,
            "evidence": "existing-template-static-bytes",
            "proof_version": "sorcery-fixed-literal-content-conservation/v1",
        }

    def test_legacy_fixed_literal_metadata_does_not_gate_a_group(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            parent, child = specs
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            layouts = {
                entry["layout_id"]: entry
                for entry in registry["entries"]
                if entry.get("target_kind") == "concat-layout"
            }
            layouts[parent.layout_id]["publication_group"] = "bad-proof"
            layouts[child.layout_id]["publication_group"] = "independent-good"
            for entry in registry["entries"]:
                if entry.get("target_kind", "string") == "string":
                    entry["publication_group"] = "bad-proof"
            layouts[parent.layout_id]["absorbed_fixed_literals"] = [
                self._fixed_literal_proof("missing")
            ]
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))
            compilation = compile_publication_groups(snapshot, registry, sources)

        self.assertEqual(compilation.publication_groups, ("bad-proof", "independent-good"))
        self.assertEqual(compilation.skipped_groups, ())

    def test_compiler_rejects_unknown_tokens_despite_legacy_literal_metadata(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations, sources, obbs, specs = self._write_layout_fixture(root)
            parent, _child = specs
            rows_path = translations / RELATIVE
            rows = json.loads(rows_path.read_text(encoding="utf-8"))
            parent_row = next(row for row in rows if row["key"] == parent.key)
            parent_row["translation"] = parent_row["translation"].replace(
                f"⟦{parent.slots[0].name}:01⟧", "⟦Broken:01⟧"
            )
            rows_path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            with patch(
                "packages.packager.registry_v3.AUTHORITATIVE_TRANSLATION_PATHS",
                (RELATIVE,),
            ):
                registry = build_registry_v3(translations, sources, obbs)
            _mark_fixture_backend_supported(registry)
            layout = next(
                entry for entry in registry["entries"]
                if entry.get("layout_id") == parent.layout_id
            )
            layout["absorbed_fixed_literals"] = [self._fixed_literal_proof("missing")]
            snapshot = load_translation_snapshot(translations, allowlist=(RELATIVE,))

            with self.assertRaisesRegex(ImportValidationError, "unknown template token"):
                compile_publication_groups(snapshot, registry, sources)

    @staticmethod
    def _write_layout_fixture(
        root: Path,
    ) -> tuple[Path, Path, Path, tuple]:
        translations = root / "Localization"
        sources = root / "unpacked"
        obbs = root / "obbs"
        document = {
            "content": [
                "root ",
                {
                    "condition": "Flag",
                    "then": ["child ", {"cycle": ["one", "two"]}],
                    "otherwise": [""],
                },
                ".",
            ]
        }
        source_path = sources / "s1" / "FightScenes" / "fixture.json"
        source_path.parent.mkdir(parents=True)
        source_path.write_text(json.dumps(document), encoding="utf-8")
        specs = discover_templates(RELATIVE, "s1-fight-fixture", document)
        parent, child = specs
        rows = [
            {
                "key": parent.key,
                "original": parent.canonical_original,
                "translation": parent.canonical_original.replace("root ", "根", 1),
                "stage": 3,
            },
            {
                "key": child.key,
                "original": child.canonical_original,
                "translation": child.canonical_original.replace("child ", "子", 1),
                "stage": 3,
            },
            {"key": "Sorcery1.fixture.content.0", "original": "root ", "translation": "根", "stage": 3},
            {"key": "Sorcery1.fixture.content.1.then.0", "original": "child ", "translation": "子", "stage": 3},
            {"key": "Sorcery1.fixture.content.1.then.1.cycle.0", "original": "one", "translation": "甲", "stage": 3},
            {"key": "Sorcery1.fixture.content.1.then.1.cycle.1", "original": "two", "translation": "乙", "stage": 3},
            {"key": "Sorcery1.fixture.content.1.else.0", "original": "", "translation": "", "stage": 3},
            {"key": "Sorcery1.fixture.content.2", "original": ".", "translation": "。", "stage": 3},
        ]
        path = translations / RELATIVE
        path.parent.mkdir(parents=True)
        path.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
        obbs.mkdir()
        (obbs / "s1.obb").write_bytes(b"fixture-obb")
        return translations, sources, obbs, specs


if __name__ == "__main__":
    unittest.main()
