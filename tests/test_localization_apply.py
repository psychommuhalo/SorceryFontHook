from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from packages.packager.apply import (
    _published_layout_pointers,
    _published_layout_windows,
    _row_for_entry,
    apply_changes,
    pack_obb,
    read_obb,
    run_import,
)
from packages.packager.story_io import Change, join_story, split_story
from packages.packager.core import TranslationRow, load_translation_rows


class LocalizationApplyTests(unittest.TestCase):
    def test_freeblim_literal_edit_preserves_the_native_branch_and_diverts(self):
        path = Path(__file__).resolve().parents[1] / "localization/source/s2_stub/Sorcery2.json"
        document = join_story(json.loads(path.read_bytes()), path.with_suffix(".inkcontent").read_bytes())
        content = document["stitches"]["to_par81"]["stitches"]["freeblim"]["content"]
        before = json.loads(json.dumps(content))
        change = Change("/stitches/to_par81/stitches/freeblim/content/1/then/0", before[1]["then"][0], "这次木箱没有掉落。", 3)
        apply_changes(document, (change,))
        before[1]["then"][0] = change.translation
        self.assertEqual(content, before)
        self.assertEqual((content[1]["then"][4], content[4]), ({"divert": "done"}, {"divert": "crateopts"}))

    def test_exact_empty_original_sentinel_does_not_fallback_to_legacy_row(self) -> None:
        rows = {
            ("body.json", "same", "source"): TranslationRow(
                "body.json", "same", "source", "译文", 3
            )
        }
        entry = {
            "translation_file": "body.json",
            "key": "same",
            "original_sentinel": {"type": "string", "value": ""},
        }

        with self.assertRaises(KeyError):
            _row_for_entry(rows, entry)

    def test_layout_publication_uses_exact_registry_identity_when_keys_repeat(self) -> None:
        entries = (
            {
                "translation_file": "body.json",
                "key": "same-key",
                "original_sentinel": {"type": "string", "value": "first"},
                "target_kind": "concat-layout",
                "json_pointer": "/content/0",
            },
            {
                "translation_file": "body.json",
                "key": "same-key",
                "original_sentinel": {"type": "string", "value": "second"},
                "target_kind": "concat-layout",
                "json_pointer": "/content/1",
            },
        )
        rows = {
            ("body.json", "same-key", "first"): TranslationRow(
                "body.json", "same-key", "first", "", 0
            ),
            ("body.json", "same-key", "second"): TranslationRow(
                "body.json", "same-key", "second", "译文", 3
            ),
        }

        self.assertEqual(
            _published_layout_pointers(entries, rows), frozenset({"/content/1"})
        )

    def test_whitespace_only_published_translation_is_an_explicit_deletion(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            (root / "rows.json").write_text(
                json.dumps(
                    [
                        {"key": "delete", "original": "old", "translation": " \t\u3000", "stage": 3},
                        {"key": "draft", "original": "old", "translation": " ", "stage": 0},
                    ]
                ),
                encoding="utf-8",
            )

            rows = {row.key: row for row in load_translation_rows(root)}

            self.assertEqual(rows["delete"].translation, "")
            self.assertEqual(rows["draft"].translation, " ")

    def test_authored_space_survives_between_cjk_leaves(self) -> None:
        for stage in (0, 1, 3):
            with self.subTest(stage=stage):
                document = ["甲", "and", "乙", " ", "丙"]
                apply_changes(document, (Change("/1", "and", " ", stage),))
                self.assertEqual(document, ["甲", " ", "乙", "丙"])

    def test_glue_before_cycle_keeps_nested_authored_space_at_source_index(self) -> None:
        document = {"round": [{"cycle": [["拿走"]]}, " ", {"cycle": [["骰子"]]}, {"cycle": [["hand"]]}]}
        apply_changes(document, (Change("/round/3/cycle/0/0", "hand", " ", 1),))
        self.assertEqual(document["round"][1], "")
        self.assertEqual(document["round"][3]["cycle"][0][0], " ")

    def test_exact_changes_remove_only_structured_cjk_glue_spaces(self) -> None:
        document = {
            "variables": {"glue": 1},
            "content": ["left", " ", "right", " ", "English", " ", "中文ABC"],
            "inscription": "末  日  降  临",
        }

        apply_changes(
            document,
            (
                Change("/content/0", "left", "中文", 3),
                Change("/content/2", "right", "片段", 3),
            ),
        )

        self.assertEqual(
            document,
            {
                "variables": {"glue": 1},
                "content": ["中文", "片段", " ", "English", " ", "中文ABC"],
                "inscription": "末  日  降  临",
            },
        )

    def test_layout_managed_arrays_preserve_fixed_source_shape(self) -> None:
        dynamic = {"cycle": ["进", "退"]}
        document = {
            "content": ["left", " ", dynamic, ",", "right"],
            "ordinary": ["before", " ", "after"],
        }

        apply_changes(
            document,
            (
                Change("/content/0", "left", "左", 3),
                Change("/content/3", ",", "", 3),
                Change("/content/4", "right", "右", 3),
                Change("/ordinary/0", "before", "前", 3),
                Change("/ordinary/2", "after", "后", 3),
            ),
            layout_managed_pointers=frozenset({"/content"}),
        )

        self.assertEqual(len(document["content"]), 5)
        self.assertEqual(document["content"][2], {"cycle": ["进", "退"]})
        self.assertEqual(document["content"][3], "")
        self.assertEqual(document["content"], ["左", " ", dynamic, "", "右"])
        self.assertEqual(document["ordinary"], ["前", "后"])

    def test_branch_layout_window_preserves_only_its_structural_glue_and_indices(self) -> None:
        document = {
            "content": ["a", " ", "b", " ", "c", " ", "d", " ", "e"]
        }
        windows = _published_layout_windows(
            (
                {
                    "target_kind": "branch-flush-layout",
                    "translation_file": "body.json",
                    "key": "sentence.__template__",
                    "json_pointer": "/content",
                    "window": [3, 7],
                },
            ),
            {
                ("body.json", "sentence.__template__"): TranslationRow(
                    "body.json", "sentence.__template__", "source", "译文", 3
                )
            },
        )

        apply_changes(
            document,
            tuple(
                Change(f"/content/{index}", original, translated, 3)
                for index, original, translated in (
                    (0, "a", "甲"),
                    (2, "b", "乙"),
                    (4, "c", "丙"),
                    (6, "d", "丁"),
                    (8, "e", "戊"),
                )
            ),
            layout_managed_windows=windows,
        )

        self.assertEqual(
            document["content"],
            ["甲", "", "乙", " ", "丙", " ", "丁", "", "戊"],
        )

    def test_story_join_split_round_trip_after_translation(self) -> None:
        first = b'{"content":["first"]}'
        second = b'{"content":["second"]}'
        ink = first + second
        main = {
            "variables": {"x": 1},
            "indexed-content": {
                "filename": "Sorcery1.inkcontent",
                "ranges": {
                    "first": f"0 {len(first)}",
                    "second": f"{len(first)} {len(second)}",
                },
            },
        }
        reference = join_story(main, ink)
        reference["stitches"]["second"]["content"][0] = "第二"

        rebuilt_main, rebuilt_ink = split_story(reference, main["indexed-content"])

        self.assertEqual(join_story(rebuilt_main, rebuilt_ink), reference)
        self.assertEqual(rebuilt_main["indexed-content"]["filename"], "Sorcery1.inkcontent")

    def test_exact_string_and_display_name_changes_keep_identifier(self) -> None:
        document = {"spirits": {"Ape": "old", "Crow": "stay"}}
        changes = (
            Change("/spirits/Ape", "old", "旧描述", 3),
            Change("/spirits/Ape", "Ape", "猿", 3, "display-name"),
            Change("/spirits/Crow", "stay", "ignored", 0),
        )

        apply_changes(document, changes)

        self.assertEqual(document, {"spirits": {"Ape": "旧描述", "Crow": "stay"}})

    def test_display_name_change_rejects_identifier_mismatch(self) -> None:
        document = {"spirits": {"Ape": "old"}}

        with self.assertRaisesRegex(ValueError, "display-name mismatch"):
            apply_changes(
                document,
                (Change("/spirits/Ape", "Wrong", "猿", 3, "display-name"),),
            )

    def test_import_reports_validated_display_names_without_applying_them(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization" / "common"
            source = root / "unpacked" / "common"
            obbs = root / "obbs"
            translations.mkdir(parents=True)
            source.mkdir(parents=True)
            obbs.mkdir()
            (translations / "spirits.csv.json").write_text(
                json.dumps(
                    [
                        {"key": "Ape", "original": "old", "translation": "旧描述", "stage": 3},
                        {"key": "Ape_name", "original": "Ape", "translation": "猿", "stage": 3},
                    ],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            (source / "spirits.json").write_text(
                json.dumps({"spirits": {"Ape": "old"}}), encoding="utf-8"
            )
            (source / "repack_metadata.json").write_text(
                json.dumps(
                    {
                        "extracted_files": [
                            {
                                "name": "spirits.json",
                                "original_name": "spirits.json",
                                "is_compressed": True,
                            }
                        ]
                    }
                ),
                encoding="utf-8",
            )
            pack_obb(
                root / "unpacked" / "common",
                {
                    "extracted_files": [
                        {
                            "name": "spirits.json",
                            "original_name": "spirits.json",
                            "is_compressed": True,
                        }
                    ]
                },
                obbs / "common.obb",
            )

            output = root / "output"
            report = run_import(root / "Localization", root / "unpacked", obbs, output)
            spirits = json.loads(read_obb(output / "common.localized.obb")["spirits.json"])

            self.assertEqual(spirits, {"spirits": {"Ape": "旧描述"}})
            self.assertEqual(report["applied"], 1)
            self.assertEqual(report["display_name_rows"], 1)
            self.assertIn("display_name_rows=1", (output / "localization-import-report.txt").read_text())

    def test_pack_and_read_obb_preserve_complete_file_set(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            tree = root / "tree"
            tree.mkdir()
            (tree / "data.json").write_text('{ "text": "中文" }', encoding="utf-8")
            (tree / "asset.bin").write_bytes(b"asset")
            metadata = {
                "extracted_files": [
                    {
                        "name": "data.json",
                        "original_name": "data.json",
                        "is_compressed": True,
                    },
                    {
                        "name": "asset.bin",
                        "original_name": "asset.bin",
                        "is_compressed": False,
                    },
                ]
            }
            output = root / "localized.obb"

            pack_obb(tree, metadata, output)
            files = read_obb(output)

            self.assertEqual(json.loads(files["data.json"]), {"text": "中文"})
            self.assertEqual(files["asset.bin"], b"asset")
            (tree / "asset.bin").unlink()
            with self.assertRaisesRegex(ValueError, "missing input file"):
                pack_obb(tree, metadata, root / "invalid.obb")


if __name__ == "__main__":
    unittest.main()
