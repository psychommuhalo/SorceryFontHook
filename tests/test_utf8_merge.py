from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

from packages.template_lab.utf8_merge import (
    Utf8MergeError,
    merge_utf8_translations,
    sanitize_context,
)


def _row(key: str, original: str, translation: str, *, stage: int = 0, context: str | None = None) -> dict[str, object]:
    row: dict[str, object] = {
        "key": key,
        "original": original,
        "translation": translation,
        "stage": stage,
    }
    if context is not None:
        row["context"] = context
    return row


class Utf8MergeTests(unittest.TestCase):
    def test_authority_sources_are_strictly_mutually_exclusive_at_direct_api(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            complete.mkdir()
            template.mkdir()
            with self.assertRaisesRegex(Utf8MergeError, "only one of"):
                merge_utf8_translations(
                    complete,
                    template,
                    registry_path=root / "registry.json",
                    template_snapshot=SimpleNamespace(rows=()),
                    expected_identities=(),
                )

    def _write_registry(
        self,
        path: Path,
        rows: list[dict[str, object]],
        *,
        route: str = "Sorcery2/Sorcery2.csv.json",
    ) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(
            json.dumps(
                {
                    "schema": "sorcery-localization-import-manifest/v3",
                    "entries": [
                        {
                            "translation_file": route,
                            "key": row["key"],
                            "original_sentinel": {
                                "type": "string",
                                "value": row["original"],
                            },
                        }
                        for row in rows
                    ],
                    "template_owned": [],
                    "shadowed_entries": [],
                    "review_only_entries": [],
                },
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )

    def test_exact_identity_complete_chinese_wins_and_fills_empty_template(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "完整句"
            template = root / "模版句"
            route = "Sorcery1/FightScenes/spell.csv"
            complete_path = complete / route
            template_path = template / f"{route}.json"
            complete_path.parent.mkdir(parents=True)
            template_path.parent.mkdir(parents=True)
            complete_rows = [
                _row("Spell", "The spell fails.", "法术失败。", stage=1),
                _row("Old", "An exact sentence.", "完整句最新译文。", stage=1),
            ]
            template_rows = [
                _row("Spell", "The spell fails.", "", stage=0),
                _row("Old", "An exact sentence.", "模板旧译。", stage=3),
            ]
            complete_path.write_bytes(
                b"\xef\xbb\xbfSpell,The spell fails.,\xe6\xb3\x95\xe6\x9c\xaf\xe5\xa4\xb1\xe8\xb4\xa5\xe3\x80\x82\n"
                b"Old,An exact sentence.,\xe5\xae\x8c\xe6\x95\xb4\xe5\x8f\xa5\xe6\x9c\x80\xe6\x96\xb0\xe8\xaf\x91\xe6\x96\x87\xe3\x80\x82\n"
            )
            template_path.write_text(
                json.dumps(template_rows, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertEqual(result.backfilled, 1)
            self.assertEqual(result.complete_wins, 1)
            rows = result.routes[0].rows
            self.assertEqual([row["translation"] for row in rows], ["法术失败。", "完整句最新译文。"])
            self.assertEqual(result.conflicts, ())

    def test_exact_original_is_required_and_no_fuzzy_overwrite_occurs(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "sentences.csv"
            (complete / route).parent.mkdir(parents=True)
            (template / f"{route}.json").parent.mkdir(parents=True)
            (complete / route).write_text("same,Same text with one space,中文\n", encoding="utf-8")
            (template / f"{route}.json").write_text(
                json.dumps([_row("same", "Same  text with two spaces", "旧译", stage=3)], ensure_ascii=False),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertEqual(result.routes[0].rows[0]["translation"], "旧译")
            unmatched = next(
                item for item in result.conflicts if item.kind == "unmatched_complete_identity"
            )
            self.assertEqual(unmatched.route, "sentences.csv.json")
            self.assertTrue(any(item.kind == "unmatched_template_identity" for item in result.conflicts))

    def test_template_only_route_sanitizes_context_and_reports_cleanup(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            route = "only.json"
            complete.mkdir()
            template.mkdir()
            context = (
                "完整句子：Mix ⟦法术:01⟧ 中文，。<br>\r\n"
                "BuildingBlocks:\r\n"
                "⟦块⟧ -> 中文目标 @ /content/0"
            )
            (template / route).write_text(
                json.dumps(
                    [_row("root", "Mix", "旧译", stage=3, context=context)],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template, output_dir=output)

            self.assertEqual(result.routes[0].context_cleaned, 1)
            self.assertEqual(result.context_cleaned, 1)
            expected = (
                "完整句子：Mix ⟦法术:01⟧ <br>\r\n"
                "BuildingBlocks:\r\n"
                "⟦块⟧ ->  @ /content/0"
            )
            self.assertEqual(result.routes[0].rows[0]["context"], expected)
            written = json.loads((output / route).read_text(encoding="utf-8"))
            self.assertEqual(written[0]["context"], expected)

    def test_context_removes_accidental_chinese_payload_but_keeps_metadata_labels(self) -> None:
        context = (
            "例句：The ⟦Spell:01⟧ fails.\r\n"
            "完整句子：The 法术 ⟦Spell:01⟧ fails，留下中文固定结构。\r\n"
            "包含叶子：\r\n"
            "⟦Spell:01⟧ = {spell|法术，}\r\n"
        )

        cleaned = sanitize_context(context)

        self.assertIn("完整句子：", cleaned or "")
        self.assertIn("包含叶子：", cleaned or "")
        self.assertIn("The  ⟦Spell:01⟧ fails", cleaned or "")
        self.assertNotIn("，", cleaned or "")
        self.assertNotIn("法术", cleaned or "")
        self.assertNotIn("中文固定结构", cleaned or "")
        self.assertIn("⟦Spell:01⟧ = {spell|∅}", cleaned or "")
        self.assertIn("\r\n", cleaned or "")
        self.assertNotIn("\n", (cleaned or "").replace("\r\n", ""))

    def test_context_removes_building_block_payload_but_keeps_token_arrow_pointer_html_and_brackets(self) -> None:
        context = (
            "BuildingBlocks:\r"
            "⟦块⟧ -> 中文目标 @ /content/0/stitches/1\r"
            "⟦叶⟧ = 【中文叶】<br>\r"
            "完整句子：<br><br>中文固定结构【保留括号】"
        )

        self.assertEqual(
            sanitize_context(context),
            "BuildingBlocks:\r⟦块⟧ ->  @ /content/0/stitches/1\r"
            "⟦叶⟧ = 【】<br>\r完整句子：<br><br>【】",
        )

    def test_context_keeps_chinese_token_label_inside_mixed_sentence_payload(self) -> None:
        context = "完整句子：Mix ⟦法术:01⟧ and 中文，。<br>"

        self.assertEqual(
            sanitize_context(context),
            "完整句子：Mix ⟦法术:01⟧ and <br>",
        )

    def test_context_marks_fully_empty_optional_choice_without_rewriting_nonempty_choice(self) -> None:
        context = (
            "Slots:\n"
            "⟦Empty:01⟧ = {|}\n"
            "⟦EmptySpaced:01⟧ = { | }\n"
            "⟦EmptyMany:02⟧ = {|||}\n"
            "⟦EmptyManySpaced:02⟧ = {  ||\t}\n"
            "⟦Nested:02⟧ = {{|}|}\n"
            "⟦Optional:03⟧ = {word|}\n"
        )

        cleaned = sanitize_context(context)

        self.assertEqual(
            cleaned,
            "Slots:\n"
            "⟦Empty:01⟧ = ∅\n"
            "⟦EmptySpaced:01⟧ = ∅\n"
            "⟦EmptyMany:02⟧ = ∅\n"
            "⟦EmptyManySpaced:02⟧ = ∅\n"
            "⟦Nested:02⟧ = {∅|∅}\n"
            "⟦Optional:03⟧ = {word|∅}\n",
        )
        self.assertNotIn("{|}", cleaned or "")

    def test_context_marks_each_empty_arm_in_balanced_nested_choices(self) -> None:
        context = (
            "完整句子：'{You seem to remember the basics|Good, good|You seem uncertain},' "
            "the Sergeant says{, breathlessly| with a smile|}. "
            "'{|Excellent|}' {nested {{|inside}|text}|tail}.\n"
        )

        self.assertEqual(
            sanitize_context(context),
            "完整句子：'{You seem to remember the basics|Good, good|You seem uncertain},' "
            "the Sergeant says{, breathlessly| with a smile|∅}. "
            "'{∅|Excellent|∅}' {nested {{∅|inside}|text}|tail}.\n",
        )

    def test_context_preserves_nonempty_arms_and_unbalanced_suffix(self) -> None:
        context = "完整句子：{ left |{nested|choice}| right } trailing {unfinished|text"

        self.assertEqual(
            sanitize_context(context),
            context,
        )

    def test_fullwidth_punctuation_translation_wins_template_value(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "story.csv"
            (complete / route).parent.mkdir(parents=True)
            (template / f"{route}.json").parent.mkdir(parents=True)
            (complete / route).write_text(
                "empty,Source empty,。\n"
                "stale,Source stale，,，\n"
                "space,Source space,　\n"
                "ascii-space,Source ascii space, \n"
                "ascii-comma,Source ascii comma,\",\"\n",
                encoding="utf-8",
            )
            (template / f"{route}.json").write_text(
                json.dumps(
                    [
                        _row("empty", "Source empty", "", stage=0),
                        _row("stale", "Source stale，", "旧", stage=3),
                        _row("space", "Source space", "旧空格", stage=3),
                        _row("ascii-space", "Source ascii space", "旧空格", stage=3),
                        _row("ascii-comma", "Source ascii comma", "旧逗号", stage=3),
                    ],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertEqual(
                [row["translation"] for row in result.routes[0].rows],
                ["。", "，", "旧空格", " ", ","],
            )
            self.assertEqual((result.backfilled, result.complete_wins), (1, 3))

    def test_positive_stage_empty_is_explicit_delete_but_stage_zero_empty_is_untranslated(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "story.json"
            (complete / route).parent.mkdir(parents=True)
            (template / route).parent.mkdir(parents=True)
            (complete / route).write_text(
                json.dumps(
                    [
                        _row("delete", "Delete me", "", stage=3),
                        _row("untranslated", "Keep me", "", stage=0),
                    ],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            (template / route).write_text(
                json.dumps(
                    [
                        _row("delete", "Delete me", "旧译", stage=3),
                        _row("untranslated", "Keep me", "保留", stage=3),
                    ],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertEqual(
                [row["translation"] for row in result.routes[0].rows], ["", "保留"]
            )
            self.assertEqual(result.complete_wins, 1)

    def test_json_rows_reject_transport_fields_instead_of_copying_them_to_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            (complete / "story.csv").parent.mkdir(parents=True)
            (template / "story.csv.json").parent.mkdir(parents=True)
            (complete / "story.csv").write_text("k,Original,译文\n", encoding="utf-8")
            row = _row("k", "Original", "旧译")
            row["id"] = 42
            row["status"] = "translated"
            (template / "story.csv.json").write_text(
                json.dumps([row], ensure_ascii=False), encoding="utf-8"
            )

            with self.assertRaisesRegex(Utf8MergeError, "unknown fields"):
                merge_utf8_translations(complete, template)

    def test_shards_from_an_already_json_route_join_to_the_json_route(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "Sorcery1/story.json"
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text(
                json.dumps(
                    [_row("one", "One", "一"), _row("two", "Two", "二")],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            shard = template / "Sorcery1/story.__ptpart-001-of-001.json"
            shard.parent.mkdir(parents=True)
            shard.write_text(
                json.dumps(
                    [_row("one", "One", "旧一"), _row("two", "Two", "旧二")],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertEqual(len(result.routes), 1)
            self.assertEqual(result.routes[0].route, route)
            self.assertEqual(
                [row["translation"] for row in result.routes[0].rows], ["一", "二"]
            )

    def test_stage_is_template_authoritative(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "story.json"
            (complete / route).parent.mkdir(parents=True)
            (template / f"{route}.json").parent.mkdir(parents=True)
            (complete / route).write_text(
                json.dumps([_row("root", "The sentence.", "完整译文", stage=9)], ensure_ascii=False),
                encoding="utf-8",
            )
            (template / f"{route}.json").write_text(
                json.dumps([_row("root", "The sentence.", "旧译", stage=2)], ensure_ascii=False),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertEqual(result.routes[0].rows[0]["translation"], "完整译文")
            self.assertEqual(result.routes[0].rows[0]["stage"], 2)

    def test_template_context_remains_structural_when_complete_context_is_reduced(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "story.json"
            (complete / route).parent.mkdir(parents=True)
            (template / f"{route}.json").parent.mkdir(parents=True)
            (complete / route).write_text(
                json.dumps(
                    [_row("root", "The ⟦Spell:01⟧ fails.", "法术失败。", stage=1, context="完整句子：The 法术 fails。")],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            structural = "完整句子：The {spell|magic} fails.\n包含叶子：\n⟦Spell:01⟧ = {spell|magic}"
            (template / f"{route}.json").write_text(
                json.dumps([_row("root", "The ⟦Spell:01⟧ fails.", "旧译", stage=3, context=structural)], ensure_ascii=False),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertEqual(result.routes[0].rows[0]["translation"], "法术失败。")
            self.assertIn("{spell|magic}", result.routes[0].rows[0]["context"])
            self.assertNotIn("旧译", result.routes[0].rows[0]["context"])

    def test_template_shards_are_joined_before_matching_and_output_is_canonical(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            route = "Sorcery2/Sorcery2.csv"
            complete_path = complete / route
            complete_path.parent.mkdir(parents=True)
            complete_path.write_text(
                "one,One,一\ntwo,Two,二\nthree,Three,三\n",
                encoding="utf-8",
            )
            part1 = template / "Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json"
            part2 = template / "Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json"
            part1.parent.mkdir(parents=True)
            part1.write_text(json.dumps([_row("one", "One", "")], ensure_ascii=False), encoding="utf-8")
            part2.write_text(
                json.dumps([_row("two", "Two", "旧二"), _row("three", "Three", "旧三")], ensure_ascii=False),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template, output_dir=output)

            self.assertEqual(result.template_rows, 3)
            self.assertEqual(result.backfilled, 1)
            self.assertEqual(result.complete_wins, 2)
            self.assertEqual(result.routes[0].route, "Sorcery2/Sorcery2.csv.json")
            canonical = output / f"{route}.json"
            self.assertTrue(canonical.is_file())
            self.assertEqual([row["translation"] for row in json.loads(canonical.read_text(encoding="utf-8"))], ["一", "二", "三"])
            self.assertEqual(list(output.rglob("*__ptpart*")), [])
            self.assertEqual(part1.read_text(encoding="utf-8"), json.dumps([_row("one", "One", "")], ensure_ascii=False))

    def test_single_mislabeled_part_is_accepted_only_by_exact_registry_closure(self) -> None:
        """A complete snapshot may retain a stale two-part basename."""

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "模版句"
            output = root / "output"
            registry = root / "config" / "paratranz-registry.json"
            route = "Sorcery2/Sorcery2.csv"
            rows = [
                _row("root.__template__", "The ⟦Spell:01⟧ fails.", "", stage=0),
                _row("Spell", "{spell|magic}", "法术", stage=3),
            ]
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text(
                "root.__template__,The ⟦Spell:01⟧ fails.,\n"
                "Spell,{spell|magic},法术\n",
                encoding="utf-8",
            )
            part = template / "Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json"
            part.parent.mkdir(parents=True)
            part.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            self._write_registry(registry, rows)

            result = merge_utf8_translations(
                complete,
                template,
                output_dir=output,
                registry_path=registry,
            )

            self.assertFalse(any(item.kind == "incomplete_shard_set" for item in result.conflicts))
            self.assertEqual(result.template_rows, 2)
            canonical = output / "Sorcery2/Sorcery2.csv.json"
            self.assertTrue(canonical.is_file())
            self.assertEqual(
                [row["translation"] for row in json.loads(canonical.read_text(encoding="utf-8"))],
                ["", "法术"],
            )

    def test_single_mislabeled_part_with_same_count_but_nonclosing_identity_stays_incomplete(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "模版句"
            registry = root / "registry.json"
            route = "Sorcery2/Sorcery2.csv"
            rows = [_row("one", "One", "一")]
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text("one,One,一\n", encoding="utf-8")
            part = template / "Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json"
            part.parent.mkdir(parents=True)
            part.write_text(
                json.dumps([_row("one", "Different", "一")], ensure_ascii=False),
                encoding="utf-8",
            )
            self._write_registry(registry, rows)

            result = merge_utf8_translations(
                complete,
                template,
                registry_path=registry,
            )

            conflict = next(item for item in result.conflicts if item.kind == "incomplete_shard_set")
            self.assertIn("identity closure mismatch", conflict.detail)
            self.assertTrue(any(item.kind == "complete_only_route" for item in result.conflicts))

    def test_single_mislabeled_part_closes_against_the_supplied_template_snapshot(self) -> None:
        """A release registry is not needed when the export snapshot is available."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "模版句"
            output = root / "output"
            route = "Sorcery2/Sorcery2.csv"
            rows = [
                _row("root.__template__", "⟦Spell:01⟧ fails.", "", stage=0, context="中文上下文"),
                _row("Spell", "{spell|magic}", "旧法术", stage=7),
            ]
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text(
                "root.__template__,⟦Spell:01⟧ fails.,\n"
                "Spell,{spell|magic},法术\n",
                encoding="utf-8",
            )
            part = template / "Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json"
            part.parent.mkdir(parents=True)
            part.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            snapshot = SimpleNamespace(
                rows=tuple(
                    SimpleNamespace(
                        exact_identity=("Sorcery2\\Sorcery2.csv.json", row["key"], row["original"]),
                        # These values must not participate in closure.
                        translation="完全不同的快照值",
                        stage=99,
                        context="中文叶子值",
                    )
                    for row in rows
                )
            )

            result = merge_utf8_translations(
                complete,
                template,
                output_dir=output,
                template_snapshot=snapshot,
            )

            self.assertFalse(any(item.kind == "incomplete_shard_set" for item in result.conflicts))
            self.assertEqual(result.template_rows, 2)
            self.assertEqual(
                [row["translation"] for row in json.loads(
                    (output / "Sorcery2/Sorcery2.csv.json").read_text(encoding="utf-8")
                )],
                ["", "法术"],
            )

    def test_template_snapshot_closure_ignores_row_metadata_but_rejects_extra_identity(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "story.csv"
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text("one,One,一\n", encoding="utf-8")
            part = template / "story.csv.__ptpart-001-of-002.json"
            part.parent.mkdir(parents=True)
            part.write_text(
                json.dumps([_row("one", "One", "旧一", stage=3)], ensure_ascii=False),
                encoding="utf-8",
            )

            exact = ("story.csv.json", "one", "One")
            accepted = merge_utf8_translations(
                complete,
                template,
                template_snapshot=SimpleNamespace(
                    rows=(SimpleNamespace(exact_identity=exact, stage=-100, context="中文"),)
                ),
            )
            self.assertFalse(any(item.kind == "incomplete_shard_set" for item in accepted.conflicts))

            rejected = merge_utf8_translations(
                complete,
                template,
                template_snapshot=SimpleNamespace(
                    rows=(
                        SimpleNamespace(exact_identity=exact),
                        SimpleNamespace(exact_identity=("story.csv.json", "extra", "Extra")),
                    )
                ),
            )
            conflict = next(item for item in rejected.conflicts if item.kind == "incomplete_shard_set")
            self.assertIn("missing=1", conflict.detail)

    def test_explicit_expected_identity_mapping_is_used_without_registry(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "story.csv"
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text("one,One,一\n", encoding="utf-8")
            part = template / "story.csv.__ptpart-001-of-002.json"
            part.parent.mkdir(parents=True)
            part.write_text(json.dumps([_row("one", "One", "")], ensure_ascii=False), encoding="utf-8")

            result = merge_utf8_translations(
                complete,
                template,
                expected_identities={
                    "story.csv": (("one", "One"),),
                },
            )
            self.assertFalse(any(item.kind == "incomplete_shard_set" for item in result.conflicts))

    def test_template_synthetic_rows_are_structural_and_not_conflicts(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "fight.csv"
            (complete / route).parent.mkdir(parents=True)
            (template / f"{route}.json").parent.mkdir(parents=True)
            (complete / route).write_text("leaf,Leaf,叶\n", encoding="utf-8")
            (template / f"{route}.json").write_text(
                json.dumps(
                    [
                        _row("root.__template__", "⟦Leaf:01⟧", "⟦Leaf:01⟧", stage=0),
                        _row("root.__body_template__", "⟦Leaf:01⟧", "⟦Leaf:01⟧", stage=0),
                        _row(
                            "root.__postpositive_template__",
                            "⟦Leaf:01⟧ noun ⟦Suffix:02⟧",
                            "⟦Leaf:01⟧ noun ⟦Suffix:02⟧",
                            stage=0,
                        ),
                        _row("leaf", "Leaf", "", stage=0),
                    ],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertFalse(any(item.kind == "expected_template_only" for item in result.conflicts))
            self.assertFalse(any(item.kind == "unmatched_template_identity" and item.key == "root.__template__" for item in result.conflicts))
            self.assertFalse(any(item.kind == "unmatched_template_identity" and item.key == "root.__body_template__" for item in result.conflicts))
            self.assertFalse(any(item.kind == "unmatched_template_identity" and item.key == "root.__postpositive_template__" for item in result.conflicts))

    def test_ordinary_and_sharded_template_sources_are_duplicate_and_fail_closed(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "Sorcery2/Sorcery2.csv"
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text("one,One,一\n", encoding="utf-8")
            (template / f"{route}.json").parent.mkdir(parents=True)
            (template / f"{route}.json").write_text(
                json.dumps([_row("one", "One", "普通来源")], ensure_ascii=False),
                encoding="utf-8",
            )
            shard = template / f"{route}.__ptpart-001-of-001.json"
            shard.write_text(
                json.dumps([_row("one", "One", "分片来源")], ensure_ascii=False),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template)

            self.assertTrue(any(item.kind == "duplicate_template_source_route" for item in result.conflicts))
            self.assertEqual(result.routes[0].rows, ())

    def test_incomplete_shards_stay_in_conflict_report_and_do_not_get_fuzzy_joined(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            route = "Sorcery2/Sorcery2.csv"
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text("one,One,一\n", encoding="utf-8")
            part = template / "Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json"
            part.parent.mkdir(parents=True)
            part.write_text(json.dumps([_row("one", "One", "")], ensure_ascii=False), encoding="utf-8")

            result = merge_utf8_translations(complete, template)

            self.assertTrue(any(item.kind == "incomplete_shard_set" for item in result.conflicts))
            self.assertTrue(any(item.kind == "complete_only_route" for item in result.conflicts))

    def test_invalid_shard_set_mixed_with_valid_route_blocks_all_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            valid_route = "valid.csv"
            (complete / valid_route).parent.mkdir(parents=True)
            (template / f"{valid_route}.json").parent.mkdir(parents=True)
            (complete / valid_route).write_text("one,One,一\n", encoding="utf-8")
            (template / f"{valid_route}.json").write_text(
                json.dumps([_row("one", "One", "旧一")], ensure_ascii=False),
                encoding="utf-8",
            )
            for name in (
                "broken.csv.__ptpart-001-of-002.json",
                "broken.csv.__ptpart-002-of-003.json",
            ):
                (template / name).write_text(
                    json.dumps([_row("broken", "Broken", "")], ensure_ascii=False),
                    encoding="utf-8",
                )

            result = merge_utf8_translations(complete, template, output_dir=output)

            self.assertTrue(any(item.kind == "invalid_shard_set" for item in result.conflicts))
            self.assertFalse(output.exists())

    def test_incomplete_shard_set_mixed_with_valid_route_blocks_all_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            valid_route = "valid.csv"
            (complete / valid_route).parent.mkdir(parents=True)
            (template / f"{valid_route}.json").parent.mkdir(parents=True)
            (complete / valid_route).write_text("one,One,一\n", encoding="utf-8")
            (template / f"{valid_route}.json").write_text(
                json.dumps([_row("one", "One", "旧一")], ensure_ascii=False),
                encoding="utf-8",
            )
            (template / "broken.csv.__ptpart-001-of-002.json").write_text(
                json.dumps([_row("broken", "Broken", "")], ensure_ascii=False),
                encoding="utf-8",
            )

            result = merge_utf8_translations(complete, template, output_dir=output)

            self.assertTrue(any(item.kind == "incomplete_shard_set" for item in result.conflicts))
            self.assertFalse(output.exists())

    def test_output_must_be_fresh(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            (complete / "a.csv").parent.mkdir(parents=True)
            (template / "a.csv.json").parent.mkdir(parents=True)
            (complete / "a.csv").write_text("a,A,甲\n", encoding="utf-8")
            (template / "a.csv.json").write_text(json.dumps([_row("a", "A", "")]), encoding="utf-8")
            output.mkdir()
            with self.assertRaisesRegex(Utf8MergeError, "output already exists"):
                merge_utf8_translations(complete, template, output_dir=output)

    def test_duplicate_complete_identity_blocks_direct_api_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            report = root / "merge-report.json"
            complete.mkdir()
            template.mkdir()
            duplicate = [_row("same", "Same", "一"), _row("same", "Same", "二")]
            (complete / "story.json").write_text(
                json.dumps(duplicate, ensure_ascii=False), encoding="utf-8"
            )
            (template / "story.json").write_text(
                json.dumps([_row("same", "Same", "旧")], ensure_ascii=False),
                encoding="utf-8",
            )

            result = merge_utf8_translations(
                complete, template, output_dir=output, conflict_report=report
            )

            self.assertTrue(any(item.kind == "duplicate_complete_identity" for item in result.conflicts))
            self.assertFalse(output.exists())
            self.assertTrue(report.is_file())
            self.assertIn(
                "duplicate_complete_identity",
                [item["kind"] for item in json.loads(report.read_text(encoding="utf-8"))["conflicts"]],
            )

    def test_duplicate_identity_in_tree_report_publishes_no_routes(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            complete.mkdir()
            template.mkdir()
            duplicate = [_row("same", "Same", "一"), _row("same", "Same", "二")]
            (complete / "story.json").write_text(
                json.dumps(duplicate, ensure_ascii=False), encoding="utf-8"
            )
            (template / "story.json").write_text(
                json.dumps([_row("same", "Same", "旧")], ensure_ascii=False),
                encoding="utf-8",
            )

            merge_utf8_translations(
                complete,
                template,
                output_dir=output,
                conflict_report=output / "merge-report.json",
            )

            self.assertTrue((output / "merge-report.json").is_file())
            self.assertFalse((output / "story.json").exists())

    def test_duplicate_shard_part_is_reported_and_never_joined(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            route = "story.csv"
            (complete / route).parent.mkdir(parents=True)
            (complete / route).write_text("one,One,一\n", encoding="utf-8")
            (template / "story.csv.__ptpart-001-of-002.json").parent.mkdir(parents=True)
            for name, translation in (
                ("story.csv.__ptpart-001-of-002.json", "第一份"),
                ("story.csv.__ptpart-01-of-002.json", "重复部分"),
            ):
                (template / name).write_text(
                    json.dumps([_row("one", "One", translation)], ensure_ascii=False),
                    encoding="utf-8",
                )

            result = merge_utf8_translations(complete, template, output_dir=output)

            self.assertTrue(any(item.kind == "duplicate_shard_part" for item in result.conflicts))
            self.assertFalse(output.exists())

    def test_conflict_report_cannot_overwrite_a_canonical_route(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            route = "story.csv"
            (complete / route).parent.mkdir(parents=True)
            (template / f"{route}.json").parent.mkdir(parents=True)
            (complete / route).write_text("one,One,一\n", encoding="utf-8")
            (template / f"{route}.json").write_text(
                json.dumps([_row("one", "One", "旧")], ensure_ascii=False),
                encoding="utf-8",
            )

            with self.assertRaisesRegex(Utf8MergeError, "conflict report.*route"):
                merge_utf8_translations(
                    complete,
                    template,
                    output_dir=output,
                    conflict_report=output / f"{route}.json",
                )

    def test_conflict_report_is_published_with_the_fresh_route_tree(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            report = root / "report.json"
            route = "story.csv"
            (complete / route).parent.mkdir(parents=True)
            (template / f"{route}.json").parent.mkdir(parents=True)
            (complete / route).write_text("one,One,一\n", encoding="utf-8")
            (template / f"{route}.json").write_text(
                json.dumps([_row("one", "One", "旧")], ensure_ascii=False),
                encoding="utf-8",
            )

            result = merge_utf8_translations(
                complete, template, output_dir=output, conflict_report=report
            )

            self.assertTrue((output / f"{route}.json").is_file())
            self.assertEqual(json.loads(report.read_text(encoding="utf-8")), result.report())
            self.assertEqual(list(root.glob(".output.staging-*")), [])

    def test_existing_conflict_report_is_never_replaced(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            template = root / "template"
            output = root / "output"
            report = root / "report.json"
            complete.mkdir()
            template.mkdir()
            row = _row("key", "Original", "译文", stage=1)
            (complete / "story.json").write_text(
                json.dumps([row], ensure_ascii=False), encoding="utf-8"
            )
            (template / "story.json").write_text(
                json.dumps([dict(row, translation="旧译")], ensure_ascii=False),
                encoding="utf-8",
            )
            report.write_text("keep", encoding="utf-8")

            with self.assertRaisesRegex(Utf8MergeError, "conflict report already exists"):
                merge_utf8_translations(
                    complete, template, output_dir=output, conflict_report=report
                )

            self.assertEqual(report.read_text(encoding="utf-8"), "keep")
            self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
