from __future__ import annotations

import io
import inspect
import json
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

from packages.template_lab import __main__ as localization_cli
from packages.packager.core import ImportValidationError
from packages.template_lab.paratranz_exchange import (
    DEFAULT_MAX_BYTES,
    MAX_UPLOAD_BYTES,
    SORCERY2_ROUTE,
    _array_bytes,
    _compact_array_bytes,
    _compact_row_bytes,
    _indented_row_bytes,
    _split_rows,
    export_candidate,
)


def _row(index: int, *, padding: int = 0) -> dict[str, object]:
    return {
        "key": f"key-{index}",
        "original": f"original-{index}-" + "x" * padding,
        "translation": f"translation-{index}",
        "stage": index % 4,
        "context": f"context-{index}",
    }


class ParaTranzExchangeTests(unittest.TestCase):
    def test_exchange_defaults_use_19m_utf8_budget_below_20m_hard_cap(self):
        self.assertEqual(DEFAULT_MAX_BYTES, 19_000_000)
        self.assertEqual(MAX_UPLOAD_BYTES, 20_000_000)
        cli_args = localization_cli._parser().parse_args([
            "export-paratranz-shards", "--translations-root", "translations",
            "--registry", "registry.json", "--output-dir", "exchange",
        ])
        self.assertEqual(cli_args.max_bytes, DEFAULT_MAX_BYTES)
        qualified_args = localization_cli._parser().parse_args([
            "export-paratranz-candidate", "--candidate", "candidate", "--output", "exchange",
        ])
        self.assertEqual(qualified_args.max_bytes, DEFAULT_MAX_BYTES)
        self.assertEqual(
            inspect.signature(export_candidate).parameters["max_bytes"].default,
            DEFAULT_MAX_BYTES,
        )

    def test_utf8_byte_budget_accepts_exact_19m_and_rejects_one_byte_over(self):
        row = {
            "key": "utf8-boundary",
            "original": "原文",
            "translation": "译文",
            "stage": 1,
            "context": "上下文",
        }

        def payload_size(padding: int) -> int:
            row["context"] = "上下文" + ("x" * padding)
            return len(_compact_array_bytes([_compact_row_bytes(row)]))

        padding = DEFAULT_MAX_BYTES - payload_size(0)
        self.assertGreaterEqual(padding, 0)
        self.assertEqual(payload_size(padding), DEFAULT_MAX_BYTES)
        parts = _split_rows([row], DEFAULT_MAX_BYTES, "boundary.json")
        self.assertEqual([len(part) for part in parts], [DEFAULT_MAX_BYTES])
        with self.assertRaisesRegex(ImportValidationError, "single row exceeds max bytes"):
            _split_rows([row], DEFAULT_MAX_BYTES - 1, "boundary.json")

    def test_size_split_uses_two_parts_when_two_fit(self):
        rows = [_row(index, padding=120) for index in range(3)]
        two_row_limit = len(_compact_array_bytes([_compact_row_bytes(row) for row in rows[:2]]))
        parts = _split_rows(rows, two_row_limit, "two-parts.json")
        self.assertEqual(len(parts), 2)
        self.assertTrue(all(len(part) <= two_row_limit for part in parts))

    def test_compaction_avoids_shards_required_only_by_pretty_layout(self):
        rows = [_row(index) for index in range(3)]
        compact = _compact_array_bytes([_compact_row_bytes(row) for row in rows])
        pretty = _array_bytes([_indented_row_bytes(row) for row in rows])
        self.assertLess(len(compact), len(pretty))
        self.assertEqual(_split_rows(rows, len(compact), "compact.json"), [compact])

    def test_source_atomic_split_sizes_final_projection_and_restores_canonical_bytes(self):
        from packages.template_lab.review_context import translator_context

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            candidate = root / "candidate"
            (candidate / SORCERY2_ROUTE).parent.mkdir(parents=True)
            (candidate / "reports").mkdir()
            rows = []
            contracts = []
            groups = []
            for index, translation in enumerate(("甲", "乙")):
                token = f"⟦Choice:{index + 1:02}⟧"
                original = f"You choose {token}."
                key = f"scene-{index}.__body_template__"
                pointer = f"/stitches/scene-{index}/content"
                contract = dict(relative_path=SORCERY2_ROUTE, key=key, original=original,
                                source_owner="s2", source_pointer=pointer, source_window=[0, 2],
                                execution_path="root", slots=[dict(token=token, expression="{left|right}")])
                contracts.append(contract)
                rows.extend((dict(key=key, original=original, translation=translation + token, stage=1,
                                  context=f"完整句子：{original}\nReview stage lineage: " + "proof " * 1000),
                             dict(key=f"leaf-{index}", original="same English", translation=translation, stage=1)))
                groups.append(dict(root=dict(relative_path=SORCERY2_ROUTE, key=key, original=original),
                                   members=[dict(relative_path=SORCERY2_ROUTE, key=f"leaf-{index}", original="same English")],
                                   source_owner="s2", source_pointer=pointer, source_window=[0, 2], source_ordinal=[index]))
            (candidate / "paratranz-registry.json").write_text(json.dumps({"translation_paths": [SORCERY2_ROUTE]}), encoding="utf-8")
            (candidate / "reports/review-index.json").write_text(
                json.dumps({"schema": "sorcery-review-index/v1", "rows": contracts}), encoding="utf-8",
            )
            by_identity = {(row["key"], row["original"]): row for row in contracts}
            projected = [{**row, "context": translator_context(
                row, contract=by_identity.get((row["key"], row["original"])),
            )} for row in rows]
            limit = max(len(_compact_array_bytes([
                _compact_row_bytes(row) for row in projected[start:end]
            ])) for start, end in ((0, 2), (2, 4)))
            # Use the normal LF canonical carrier, not Windows text-I/O CRLF.
            original = (json.dumps(rows, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
            (candidate / SORCERY2_ROUTE).write_bytes(original)
            self.assertGreater(len(_compact_row_bytes(rows[0])), limit)
            exchange = root / "exchange"
            custom_groups = root / "members.json"
            custom_groups.write_text(json.dumps({"schema": "sorcery-template-groups/v1", "groups": groups}), encoding="utf-8")
            status, stdout, stderr = self._main([
                "export-paratranz-candidate", "--candidate", str(candidate), "--output-dir", str(exchange),
                "--max-bytes", str(limit), "--groups", str(custom_groups),
            ])
            self.assertEqual(status, 0, stderr)
            summary = json.loads(stdout)
            self.assertEqual((summary["parts"], summary["cross_part_groups"]), (2, 0))
            manifest_path = exchange / "paratranz-shards.manifest.json"
            manifest = json.loads(manifest_path.read_bytes())
            parts = manifest["files"][0]["parts"]
            self.assertEqual([part["rows"] for part in parts], [2, 2])
            actual = [json.loads((exchange / "upload" / part["path"]).read_bytes()) for part in parts]
            self.assertEqual([row for part in actual for row in part], projected)
            self.assertTrue(all((exchange / "upload" / part["path"]).stat().st_size <= limit for part in parts))
            restored = root / "restored"
            result, _, stderr = self._main([
                "restore-paratranz-shards", "--input-dir", str(exchange / "upload"),
                "--manifest", str(manifest_path), "--baseline-root", str(candidate),
                "--output-dir", str(restored), "--lossless",
            ])
            self.assertEqual((result, stderr), (0, ""))
            self.assertEqual((restored / SORCERY2_ROUTE).read_bytes(), original)

    def _write_fixture(self, root: Path) -> tuple[Path, Path, list[str]]:
        translations = root / "Localization"
        relative_paths = ["Sorcery1/small.json", "Sorcery2/large.csv.json"]
        small_path = translations / relative_paths[0]
        large_path = translations / relative_paths[1]
        small_path.parent.mkdir(parents=True)
        large_path.parent.mkdir(parents=True)
        small_path.write_bytes(
            (json.dumps([_row(0)], ensure_ascii=False, indent=2) + "\n").encode()
        )
        large_path.write_bytes(
            (json.dumps([_row(index, padding=90) for index in range(12)], ensure_ascii=False, indent=2) + "\n").encode()
        )
        registry = root / "registry.json"
        registry.write_text(
            json.dumps({"translation_paths": relative_paths}), encoding="utf-8"
        )
        return translations, registry, relative_paths

    def _main(self, arguments: list[str]) -> tuple[int, str, str]:
        stdout = io.StringIO()
        stderr = io.StringIO()
        try:
            with redirect_stdout(stdout), redirect_stderr(stderr):
                result = localization_cli.main(arguments)
        except SystemExit as exc:
            self.fail(f"CLI rejected command with SystemExit({exc.code})")
        return result, stdout.getvalue(), stderr.getvalue()

    def test_export_splits_only_oversize_files_and_copies_small_file_exactly(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, relative_paths = self._write_fixture(root)
            output = root / "exchange"

            result, stdout, stderr = self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(registry),
                "--output-dir", str(output),
                "--max-bytes", "650",
            ])

            self.assertEqual((result, stderr), (0, ""))
            self.assertIn("files=2", stdout)
            self.assertEqual(
                (output / "upload" / relative_paths[0]).read_bytes(),
                (translations / relative_paths[0]).read_bytes(),
            )
            manifest = json.loads(
                (output / "paratranz-shards.manifest.json").read_text(encoding="utf-8")
            )
            self.assertEqual(manifest["schema"], "sorcery-paratranz-exchange/v1")
            self.assertEqual(
                [entry["relative_path"] for entry in manifest["files"]], relative_paths
            )
            small, large = manifest["files"]
            self.assertEqual(small["parts"], [{"path": relative_paths[0], "rows": 1}])
            self.assertGreater(len(large["parts"]), 1)
            self.assertEqual(sum(part["rows"] for part in large["parts"]), 12)
            self.assertTrue(all(
                (output / "upload" / part["path"]).stat().st_size <= 650
                for part in large["parts"]
            ))
            self.assertRegex(large["parts"][0]["path"], r"large\.csv\.__ptpart-001-of-\d{3}\.json$")

    def test_export_sanitizes_complete_leaf_and_building_block_context_only(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            translations.mkdir()
            relative = "Sorcery1/context.json"
            source_row = {
                "key": "context-row",
                "original": "固定 English ⟦Spell:01⟧",
                "translation": "完整中文译文",
                "stage": 3,
                "context": (
                    "例句：中文例句。\n"
                    "完整句子：The ⟦Spell:01⟧ fails。\n"
                    "包含叶子：\n"
                    "⟦Spell:01⟧ = 中文叶子\n"
                    "BuildingBlocks:\n"
                    "⟦CapNth:01⟧ -> 中文贵族 @ /buildingBlocks/picture/1"
                ),
            }
            source = translations / relative
            source.parent.mkdir(parents=True)
            source.write_text(json.dumps([source_row], ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            registry = root / "registry.json"
            registry.write_text(json.dumps({"translation_paths": [relative]}), encoding="utf-8")

            output = root / "exchange"
            result, _, stderr = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(output),
            ])
            self.assertEqual((result, stderr), (0, ""))
            exported = json.loads((output / "upload" / relative).read_text(encoding="utf-8"))[0]
            self.assertEqual(exported["original"], source_row["original"])
            self.assertEqual(exported["translation"], source_row["translation"])
            self.assertEqual(exported["stage"], source_row["stage"])
            self.assertEqual(
                exported["context"],
                "例句：\n"
                "完整句子：The ⟦Spell:01⟧ fails\n"
                "包含叶子：\n"
                "⟦Spell:01⟧ = \n"
                "BuildingBlocks:\n"
                "⟦CapNth:01⟧ ->  @ /buildingBlocks/picture/1",
            )

    def test_restore_sanitizes_downloaded_context_before_writing(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, relative_paths = self._write_fixture(root)
            exchange = root / "exchange"
            self.assertEqual(self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(exchange),
            ])[0], 0)
            manifest_path = exchange / "paratranz-shards.manifest.json"
            target = exchange / "upload" / relative_paths[0]
            rows = json.loads(target.read_text(encoding="utf-8"))
            rows[0]["context"] = (
                "完整句子：中文整句\r\n"
                "包含叶子：\r\n"
                "⟦Spell:01⟧ = 中文叶子\r\n"
                "BuildingBlocks:\r\n"
                "⟦CapNth:01⟧ -> 中文贵族 @ /buildingBlocks/picture/1"
            )
            target.write_text(json.dumps(rows, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

            restored = root / "restored"
            result, _, stderr = self._main([
                "restore-paratranz-shards", "--input-dir", str(exchange / "upload"),
                "--manifest", str(manifest_path), "--baseline-root", str(translations),
                "--output-dir", str(restored),
            ])
            self.assertEqual((result, stderr), (0, ""))
            row = json.loads((restored / relative_paths[0]).read_text(encoding="utf-8"))[0]
            self.assertEqual(
                row["context"],
                "完整句子：\r\n"
                "包含叶子：\r\n"
                "⟦Spell:01⟧ = \r\n"
                "BuildingBlocks:\r\n"
                "⟦CapNth:01⟧ ->  @ /buildingBlocks/picture/1",
            )

    def test_lossless_cli_preserves_dirty_context_duplicate_originals_and_all_fields(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            relative = "Sorcery2/supplement.json"
            source = translations / relative
            source.parent.mkdir(parents=True)
            rows = [
                {
                    "key": "supplement-a",
                    "original": "same original",
                    "translation": "补充译文 A",
                    "stage": 1,
                    "context": "完整句子：脏上下文 A\n包含叶子：\n⟦Slot:01⟧ = 叶子 A",
                },
                {
                    "key": "supplement-b",
                    "original": "same original",
                    "translation": "补充译文 B",
                    "stage": 3,
                    "context": "完整句子：脏上下文 B\n包含叶子：\n⟦Slot:01⟧ = 叶子 B",
                },
            ]
            source.write_text(json.dumps(rows, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            registry = root / "registry.json"
            registry.write_text(json.dumps({"translation_paths": [relative]}), encoding="utf-8")

            exchange = root / "exchange"
            result, stdout, stderr = self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(registry),
                "--output-dir", str(exchange),
                "--max-bytes", "250",
                "--lossless",
            ])
            self.assertEqual((result, stderr), (0, ""))
            self.assertIn("files=1", stdout)
            manifest_path = exchange / "paratranz-shards.manifest.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            parts = manifest["files"][0]["parts"]
            self.assertEqual(len(parts), 2)
            downloaded = []
            for part in parts:
                part_path = exchange / "upload" / part["path"]
                self.assertLessEqual(part_path.stat().st_size, 250)
                downloaded.extend(json.loads(part_path.read_text(encoding="utf-8")))
            self.assertEqual(downloaded, rows)
            self.assertEqual(
                {(row["key"], row["original"]) for row in downloaded},
                {("supplement-a", "same original"), ("supplement-b", "same original")},
            )

            # Simulate a ParaTranz download changing every editable canonical
            # field while retaining the duplicate-original identities.
            by_key = {row["key"]: row for row in downloaded}
            by_key["supplement-a"].update(
                translation="平台译文 A", stage=2,
                context="完整句子：平台脏上下文 A\n包含叶子：\n⟦Slot:01⟧ = 平台叶子 A",
            )
            by_key["supplement-b"].update(
                translation="平台译文 B", stage=0,
                context="完整句子：平台脏上下文 B\n包含叶子：\n⟦Slot:01⟧ = 平台叶子 B",
            )
            for part in parts:
                part_path = exchange / "upload" / part["path"]
                part_rows = json.loads(part_path.read_text(encoding="utf-8"))
                part_path.write_text(
                    json.dumps([by_key[row["key"]] for row in part_rows], ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8",
                )

            restored = root / "restored"
            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(exchange / "upload"),
                "--manifest", str(manifest_path),
                "--baseline-root", str(translations),
                "--output-dir", str(restored),
                "--lossless",
            ])
            self.assertEqual((result, stderr), (0, ""))
            restored_rows = json.loads((restored / relative).read_text(encoding="utf-8"))
            self.assertEqual(
                restored_rows,
                [
                    {
                        "key": "supplement-a",
                        "original": "same original",
                        "translation": "平台译文 A",
                        "stage": 2,
                        "context": "完整句子：平台脏上下文 A\n包含叶子：\n⟦Slot:01⟧ = 平台叶子 A",
                    },
                    {
                        "key": "supplement-b",
                        "original": "same original",
                        "translation": "平台译文 B",
                        "stage": 0,
                        "context": "完整句子：平台脏上下文 B\n包含叶子：\n⟦Slot:01⟧ = 平台叶子 B",
                    },
                ],
            )

    def test_lossless_simple_split_accepts_sorcery2_template_key_without_group_reports(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "candidate"
            relative = "Sorcery2/Sorcery2.csv.json"
            source = translations / relative
            source.parent.mkdir(parents=True)
            repeated_original = "Repeated template source " + ("x" * 120)
            rows = [
                {
                    "key": (
                        "sorcery2.simple.__template__"
                        if index == 0
                        else f"sorcery2.simple.occurrence-{index}"
                    ),
                    "original": repeated_original,
                    "translation": f"起始译文 {index}",
                    "stage": index % 4,
                    "context": (
                        f"完整句子：保留原样 {index}\n"
                        f"包含叶子：\n⟦Slot:01⟧ = 重复叶子 {index}"
                    ),
                }
                for index in range(4)
            ]
            source.write_text(
                json.dumps(rows, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            registry = translations / "paratranz-registry.json"
            registry.write_text(
                json.dumps({"translation_paths": [relative]}), encoding="utf-8"
            )
            self.assertFalse((translations / "reports").exists())
            self.assertFalse((translations / "reports" / "template-groups.json").exists())

            exchange = root / "exchange"
            max_bytes = 480
            result, _, stderr = self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(registry),
                "--output-dir", str(exchange),
                "--max-bytes", str(max_bytes),
                "--lossless",
            ])

            self.assertEqual((result, stderr), (0, ""))
            manifest_path = exchange / "paratranz-shards.manifest.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            self.assertNotIn("reports", manifest)
            self.assertFalse(any(
                "reports" in path.parts or path.name == "template-groups.json"
                for path in exchange.rglob("*")
            ))
            parts = manifest["files"][0]["parts"]
            self.assertGreater(len(parts), 1)
            self.assertEqual(sum(part["rows"] for part in parts), len(rows))
            self.assertTrue(all(part["rows"] > 0 for part in parts))
            self.assertTrue(all(
                (exchange / "upload" / part["path"]).stat().st_size <= max_bytes
                for part in parts
            ))
            concatenated_rows = []
            for part in parts:
                part_path = exchange / "upload" / part["path"]
                part_rows = json.loads(part_path.read_text(encoding="utf-8"))
                # Keep an immutable snapshot for the concatenation assertion;
                # the mutable rows below model ParaTranz's downloaded edits.
                concatenated_rows.extend(
                    json.loads(part_path.read_text(encoding="utf-8"))
                )
                for row in part_rows:
                    occurrence = row["key"].rsplit("-", 1)[-1]
                    row["translation"] = f"平台译文 {occurrence}"
                    row["context"] = f"平台完整上下文 {occurrence}"
                part_path.write_text(
                    json.dumps(list(reversed(part_rows)), ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8",
                )
            self.assertEqual(concatenated_rows, rows)
            self.assertEqual(
                [(row["key"], row["original"]) for row in concatenated_rows],
                [(row["key"], row["original"]) for row in rows],
            )

            restored = root / "restored"
            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(exchange / "upload"),
                "--manifest", str(manifest_path),
                "--baseline-root", str(translations),
                "--output-dir", str(restored),
                "--lossless",
            ])

            self.assertEqual((result, stderr), (0, ""))
            restored_rows = json.loads((restored / relative).read_text(encoding="utf-8"))
            self.assertEqual(
                [(row["key"], row["original"]) for row in restored_rows],
                [(row["key"], row["original"]) for row in rows],
            )
            self.assertEqual([row["stage"] for row in restored_rows], [0, 1, 2, 3])
            self.assertEqual(
                [row["translation"] for row in restored_rows],
                [
                    "平台译文 sorcery2.simple.__template__",
                    "平台译文 1",
                    "平台译文 2",
                    "平台译文 3",
                ],
            )
            self.assertEqual(
                [row["context"] for row in restored_rows],
                [
                    "平台完整上下文 sorcery2.simple.__template__",
                    "平台完整上下文 1",
                    "平台完整上下文 2",
                    "平台完整上下文 3",
                ],
            )

    def test_export_size_limit_uses_sanitized_payload(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            translations.mkdir()
            relative = "Sorcery1/context-size.json"
            rows = [
                {
                    "key": f"key-{index}",
                    "original": f"original-{index}",
                    "translation": f"translation-{index}",
                    "stage": 0,
                    "context": "完整句子：中文上下文。",
                }
                for index in range(4)
            ]
            source = translations / relative
            source.parent.mkdir(parents=True)
            # Sanitization and compact emission must not inflate the payload
            # into extra shards merely because the source used compact JSON.
            source.write_text(json.dumps(rows, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
            self.assertLessEqual(source.stat().st_size, 550)
            registry = root / "registry.json"
            registry.write_text(json.dumps({"translation_paths": [relative]}), encoding="utf-8")

            output = root / "exchange"
            result, _, stderr = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(output),
                "--max-bytes", "550",
            ])
            self.assertEqual((result, stderr), (0, ""))
            manifest = json.loads(
                (output / "paratranz-shards.manifest.json").read_text(encoding="utf-8")
            )
            parts = manifest["files"][0]["parts"]
            self.assertEqual(len(parts), 1)
            self.assertTrue(all(
                (output / "upload" / part["path"]).stat().st_size <= 550
                for part in parts
            ))
            actual = json.loads((output / "upload" / parts[0]["path"]).read_bytes())
            self.assertEqual([row["context"] for row in actual], ["完整句子："] * len(rows))

    def test_candidate_metadata_root_splits_canonical_sorcery2_into_two_restorable_parts(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "candidate"
            route = "Sorcery2/Sorcery2.csv.json"
            rows = [
                {
                    "key": f"key-{index}",
                    "original": f"Original {index} " + ("x" * 1000),
                    "translation": f"译文 {index}",
                    "stage": 3,
                    "context": f"context {index}",
                }
                for index in range(8)
            ]
            route_path = translations / route
            route_path.parent.mkdir(parents=True)
            route_path.write_text(
                json.dumps(rows, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            # A real merge-utf8 candidate carries these metadata JSON files
            # next to its allowlisted translation routes.
            (translations / "manifest.json").write_text("{}\n", encoding="utf-8")
            (translations / "paratranz-registry.json").write_text(
                json.dumps({"translation_paths": [route]}), encoding="utf-8"
            )
            exchange = root / "exchange"
            result, _, stderr = self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(translations / "paratranz-registry.json"),
                "--output-dir", str(exchange),
                "--max-bytes", "5500",
            ])
            self.assertEqual((result, stderr), (0, ""))
            manifest = json.loads(
                (exchange / "paratranz-shards.manifest.json").read_text(encoding="utf-8")
            )
            self.assertEqual(manifest["files"][0]["relative_path"], route)
            parts = manifest["files"][0]["parts"]
            self.assertEqual(len(parts), 2)
            self.assertTrue(all(
                (exchange / "upload" / part["path"]).stat().st_size <= 5500
                for part in parts
            ))
            downloaded = []
            for part in parts:
                part_path = exchange / "upload" / part["path"]
                downloaded.extend(json.loads(part_path.read_text(encoding="utf-8")))
            self.assertEqual(
                {(row["key"], row["original"]) for row in downloaded},
                {(row["key"], row["original"]) for row in rows},
            )

            restored = root / "restored"
            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(exchange / "upload"),
                "--manifest", str(exchange / "paratranz-shards.manifest.json"),
                "--baseline-root", str(translations),
                "--output-dir", str(restored),
            ])
            self.assertEqual((result, stderr), (0, ""))
            self.assertEqual(
                json.loads((restored / route).read_text(encoding="utf-8")), rows
            )
            self.assertFalse(any("__ptpart" in path.name for path in restored.rglob("*.json")))

    def test_restore_uses_baseline_order_and_preserves_downloaded_full_rows(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, relative_paths = self._write_fixture(root)
            exchange = root / "exchange"
            export_result, _, _ = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(exchange),
                "--max-bytes", "650",
            ])
            self.assertEqual(export_result, 0)
            manifest_path = exchange / "paratranz-shards.manifest.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            large_parts = manifest["files"][1]["parts"]
            downloaded_rows = []
            for part in large_parts:
                part_path = exchange / "upload" / part["path"]
                rows = json.loads(part_path.read_text(encoding="utf-8"))
                for row in rows:
                    row["translation"] = "已下载：" + row["translation"]
                    row["stage"] = 3
                    row["context"] = "downloaded " + row["context"]
                rows.reverse()
                part_path.write_text(
                    json.dumps(rows, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
                )
                downloaded_rows.extend(rows)
            restored = root / "restored"

            result, stdout, stderr = self._main([
                "restore-paratranz-shards", "--input-dir", str(exchange / "upload"),
                "--manifest", str(manifest_path), "--baseline-root", str(translations),
                "--output-dir", str(restored),
            ])

            self.assertEqual((result, stderr), (0, ""))
            self.assertIn("rows=13", stdout)
            expected_by_identity = {
                (row["key"], row["original"]): row for row in downloaded_rows
            }
            restored_large = json.loads(
                (restored / relative_paths[1]).read_text(encoding="utf-8")
            )
            self.assertEqual(
                [row["key"] for row in restored_large],
                [f"key-{index}" for index in range(12)],
            )
            self.assertEqual(
                restored_large,
                [expected_by_identity[(row["key"], row["original"])] for row in restored_large],
            )
            self.assertFalse(any("__ptpart" in path.as_posix() for path in restored.rglob("*.json")))

    def test_lossless_restore_preserves_author_whitespace_before_publication(self):
        from packages.packager.core import load_translation_snapshot

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            expected = {
                "Sorcery1/Sorcery1_Localization.csv.json": [{
                    "key": "L20_intro_3_else_0", "original": "this",
                    "translation": " ", "stage": 2,
                    "context": "Source pointer: /stitches/in_cantopani/stitches/intro/content/3/otherwise/0",
                }],
                "Sorcery2/Sorcery2.csv.json": [{
                    "key": "BB.AI_wins_round.8.cyc.0.0", "original": "hand",
                    "translation": " \t", "stage": 1,
                    "context": "Existing author whitespace must survive transport.",
                }],
            }
            for route, rows in expected.items():
                path = translations / route
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps(rows), encoding="utf-8")
            registry = root / "registry.json"
            registry.write_text(
                json.dumps({"translation_paths": list(expected)}), encoding="utf-8",
            )
            exchange = root / "exchange"
            result, _, stderr = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(exchange),
                "--lossless",
            ])
            self.assertEqual((result, stderr), (0, ""))
            restored = root / "restored"
            result, stdout, stderr = self._main([
                "restore-paratranz-shards", "--input-dir", str(exchange / "upload"),
                "--manifest", str(exchange / "paratranz-shards.manifest.json"),
                "--baseline-root", str(translations), "--output-dir", str(restored),
                "--lossless",
            ])
            self.assertEqual((result, stderr), (0, ""))
            self.assertIn("files=2 rows=2", stdout)
            for route, rows in expected.items():
                self.assertEqual(
                    json.loads((restored / route).read_text(encoding="utf-8")), rows,
                )
            with self.assertRaisesRegex(ImportValidationError, "published pure whitespace.*BB.AI_wins_round"):
                load_translation_snapshot(restored, allowlist=tuple(expected))

    def test_restore_rejects_manifest_subset_of_baseline_routes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, relative_paths = self._write_fixture(root)
            exchange = root / "exchange"
            self.assertEqual(self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(registry),
                "--output-dir", str(exchange),
            ])[0], 0)

            manifest_path = exchange / "paratranz-shards.manifest.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["files"] = manifest["files"][:1]
            truncated_manifest = root / "truncated-manifest.json"
            truncated_manifest.write_text(
                json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )

            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(exchange / "upload"),
                "--manifest", str(truncated_manifest),
                "--baseline-root", str(translations),
                "--output-dir", str(root / "restored"),
            ])

            self.assertEqual(result, 2)
            self.assertIn("baseline route closure", stderr)
            self.assertFalse((root / "restored").exists())

    def test_restore_drops_paratranz_transport_fields_from_the_formal_snapshot(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, relative_paths = self._write_fixture(root)
            exchange = root / "exchange"
            self.assertEqual(self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(exchange),
            ])[0], 0)
            manifest_path = exchange / "paratranz-shards.manifest.json"
            target = exchange / "upload" / relative_paths[0]
            rows = json.loads(target.read_text(encoding="utf-8"))
            rows[0]["id"] = 9001
            rows[0]["status"] = "translated"
            rows[0]["projectId"] = 14173
            target.write_text(json.dumps(rows, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

            restored = root / "restored"
            result, _, stderr = self._main([
                "restore-paratranz-shards", "--input-dir", str(exchange / "upload"),
                "--manifest", str(manifest_path), "--baseline-root", str(translations),
                "--output-dir", str(restored),
            ])

            self.assertEqual((result, stderr), (0, ""))
            restored_rows = json.loads((restored / relative_paths[0]).read_text(encoding="utf-8"))
            self.assertEqual(set(restored_rows[0]), {"key", "original", "translation", "stage", "context"})
            self.assertNotIn("id", restored_rows[0])
            self.assertNotIn("status", restored_rows[0])
            self.assertNotIn("projectId", restored_rows[0])

    def test_export_rejects_transport_fields_in_a_formal_candidate(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            route = "Sorcery1/story.json"
            source = translations / route
            source.parent.mkdir(parents=True)
            row = _row(0)
            row["id"] = 42
            row["status"] = "translated"
            source.write_text(json.dumps([row], ensure_ascii=False), encoding="utf-8")
            registry = root / "registry.json"
            registry.write_text(json.dumps({"translation_paths": [route]}), encoding="utf-8")

            result, _, stderr = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(root / "out"),
            ])

            self.assertEqual(result, 2)
            self.assertIn("unknown fields", stderr)

    def test_export_shards_support_a_logical_json_route_without_csv_in_the_stem(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            route = "Sorcery1/story.json"
            source = translations / route
            source.parent.mkdir(parents=True)
            rows = [_row(index, padding=100) for index in range(4)]
            source.write_text(json.dumps(rows, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            registry = root / "registry.json"
            registry.write_text(json.dumps({"translation_paths": [route]}), encoding="utf-8")
            output = root / "exchange"

            result, _, stderr = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(output),
                "--max-bytes", "500",
            ])

            self.assertEqual((result, stderr), (0, ""))
            manifest = json.loads((output / "paratranz-shards.manifest.json").read_text(encoding="utf-8"))
            parts = manifest["files"][0]["parts"]
            self.assertGreater(len(parts), 1)
            self.assertTrue(all("story.__ptpart-" in part["path"] for part in parts))

    def test_canonical_bundle_roundtrip_preserves_source_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, relative_paths = self._write_fixture(root)
            exchange = root / "exchange"
            restored = root / "restored"

            self.assertEqual(self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(exchange),
            ])[0], 0)
            result, _, stderr = self._main([
                "restore-paratranz-shards", "--input-dir", str(exchange / "upload"),
                "--manifest", str(exchange / "paratranz-shards.manifest.json"),
                "--baseline-root", str(translations), "--output-dir", str(restored),
            ])

            self.assertEqual((result, stderr), (0, ""))
            for relative_path in relative_paths:
                restored_bytes = (restored / relative_path).read_bytes()
                self.assertFalse(restored_bytes.startswith(b"\xef\xbb\xbf"))
                self.assertNotIn(b"\r\n", restored_bytes)
                self.assertEqual(
                    restored_bytes,
                    (translations / relative_path).read_bytes(),
                )

    def test_rejects_missing_part_single_row_over_limit_and_existing_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, _ = self._write_fixture(root)

            too_small, _, too_small_error = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(root / "too-small"),
                "--max-bytes", "40",
            ])
            self.assertEqual(too_small, 2)
            self.assertIn("single row exceeds", too_small_error)

            exchange = root / "exchange"
            self.assertEqual(self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(exchange),
                "--max-bytes", "650",
            ])[0], 0)
            manifest_path = exchange / "paratranz-shards.manifest.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            missing = exchange / "upload" / manifest["files"][1]["parts"][0]["path"]
            missing.unlink()
            restore_result, _, restore_error = self._main([
                "restore-paratranz-shards", "--input-dir", str(exchange / "upload"),
                "--manifest", str(manifest_path), "--baseline-root", str(translations),
                "--output-dir", str(root / "restored"),
            ])
            self.assertEqual(restore_result, 2)
            self.assertIn("missing ParaTranz part", restore_error)

            existing_result, _, existing_error = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(exchange),
            ])
            self.assertEqual(existing_result, 2)
            self.assertIn("output already exists", existing_error)

    def test_rejects_unsafe_registry_path(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, _ = self._write_fixture(root)
            registry.write_text(
                json.dumps({"translation_paths": ["../escape.json"]}), encoding="utf-8"
            )
            result, _, stderr = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(root / "out"),
            ])
            self.assertEqual(result, 2)
            self.assertIn("unsafe", stderr)

    def test_export_rejects_noncanonical_registry_route_aliases(self):
        cases = (
            ("Sorcery1/a//b.json", "Sorcery1/a/b.json"),
            ("Sorcery1/a/./b.json", "Sorcery1/a/b.json"),
            ("./a.json", "a.json"),
            ("Sorcery1/a.json/", "Sorcery1/a.json"),
            ("Sorcery1/a.json.", "Sorcery1/a.json"),
            ("Sorcery1/a.json ", "Sorcery1/a.json"),
        )
        for index, (alias, canonical) in enumerate(cases):
            with self.subTest(alias=alias):
                with tempfile.TemporaryDirectory() as temporary:
                    root = Path(temporary)
                    translations = root / "Localization"
                    source = translations.joinpath(*canonical.split("/"))
                    source.parent.mkdir(parents=True)
                    source.write_text(
                        json.dumps([_row(0)], ensure_ascii=False, indent=2) + "\n",
                        encoding="utf-8",
                    )
                    registry = root / "registry.json"
                    registry.write_text(
                        json.dumps({"translation_paths": [alias]}),
                        encoding="utf-8",
                    )

                    output = root / f"exchange-{index}"
                    result, _, stderr = self._main([
                        "export-paratranz-shards",
                        "--translations-root", str(translations),
                        "--registry", str(registry),
                        "--output-dir", str(output),
                    ])

                    self.assertEqual(result, 2)
                    self.assertIn("non-canonical", stderr)
                    self.assertFalse(output.exists())

    def test_restore_rejects_noncanonical_manifest_route_aliases(self):
        cases = (
            ("Sorcery1/a//b.json", "Sorcery1/a/b.json"),
            ("Sorcery1/a/./b.json", "Sorcery1/a/b.json"),
            ("./a.json", "a.json"),
            ("Sorcery1/a.json/", "Sorcery1/a.json"),
            ("Sorcery1/a.json.", "Sorcery1/a.json"),
            ("Sorcery1/a.json ", "Sorcery1/a.json"),
        )
        for index, (alias, canonical) in enumerate(cases):
            with self.subTest(alias=alias):
                with tempfile.TemporaryDirectory() as temporary:
                    root = Path(temporary)
                    baseline = root / "baseline"
                    baseline_path = baseline.joinpath(*canonical.split("/"))
                    baseline_path.parent.mkdir(parents=True)
                    rows = [_row(0)]
                    baseline_path.write_text(
                        json.dumps(rows, ensure_ascii=False, indent=2) + "\n",
                        encoding="utf-8",
                    )
                    input_dir = root / "download"
                    input_path = input_dir.joinpath(*canonical.split("/"))
                    input_path.parent.mkdir(parents=True)
                    input_path.write_text(
                        json.dumps(rows, ensure_ascii=False, indent=2) + "\n",
                        encoding="utf-8",
                    )
                    manifest = root / "manifest.json"
                    manifest.write_text(
                        json.dumps(
                            {
                                "schema": "sorcery-paratranz-exchange/v1",
                                "files": [
                                    {
                                        "relative_path": alias,
                                        "parts": [{"path": alias, "rows": 1}],
                                    }
                                ],
                            }
                        ),
                        encoding="utf-8",
                    )

                    output = root / f"restored-{index}"
                    result, _, stderr = self._main([
                        "restore-paratranz-shards",
                        "--input-dir", str(input_dir),
                        "--manifest", str(manifest),
                        "--baseline-root", str(baseline),
                        "--output-dir", str(output),
                    ])

                    self.assertEqual(result, 2)
                    self.assertIn("non-canonical", stderr)
                    self.assertFalse(output.exists())

    def test_restore_rejects_noncanonical_manifest_part_aliases(self):
        cases = (
            ("Sorcery1/a//b.json", "Sorcery1/a/b.json"),
            ("Sorcery1/a/./b.json", "Sorcery1/a/b.json"),
            ("./a.json", "a.json"),
            ("Sorcery1/a.json/", "Sorcery1/a.json"),
            ("Sorcery1/a.json.", "Sorcery1/a.json"),
            ("Sorcery1/a.json ", "Sorcery1/a.json"),
        )
        for index, (alias, canonical) in enumerate(cases):
            with self.subTest(alias=alias):
                with tempfile.TemporaryDirectory() as temporary:
                    root = Path(temporary)
                    baseline = root / "baseline"
                    baseline_path = baseline / "route.json"
                    baseline_path.parent.mkdir(parents=True)
                    rows = [_row(0)]
                    baseline_path.write_text(
                        json.dumps(rows, ensure_ascii=False, indent=2) + "\n",
                        encoding="utf-8",
                    )
                    input_dir = root / "download"
                    input_path = input_dir.joinpath(*canonical.split("/"))
                    input_path.parent.mkdir(parents=True)
                    input_path.write_text(
                        json.dumps(rows, ensure_ascii=False, indent=2) + "\n",
                        encoding="utf-8",
                    )
                    manifest = root / "manifest.json"
                    manifest.write_text(
                        json.dumps(
                            {
                                "schema": "sorcery-paratranz-exchange/v1",
                                "files": [
                                    {
                                        "relative_path": "route.json",
                                        "parts": [{"path": alias, "rows": 1}],
                                    }
                                ],
                            }
                        ),
                        encoding="utf-8",
                    )

                    output = root / f"restored-{index}"
                    result, _, stderr = self._main([
                        "restore-paratranz-shards",
                        "--input-dir", str(input_dir),
                        "--manifest", str(manifest),
                        "--baseline-root", str(baseline),
                        "--output-dir", str(output),
                    ])

                    self.assertEqual(result, 2)
                    self.assertIn("non-canonical", stderr)
                    self.assertFalse(output.exists())

    def test_lossless_empty_allowlisted_route_roundtrips_without_a_zero_row_part(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            translations.mkdir()
            (translations / "empty.json").write_bytes(b"[]\n")
            registry = root / "registry.json"
            registry.write_text(
                json.dumps({"translation_paths": ["empty.json"]}), encoding="utf-8"
            )

            result, _, stderr = self._main([
                "export-paratranz-shards", "--translations-root", str(translations),
                "--registry", str(registry), "--output-dir", str(root / "out"),
                "--max-bytes", "2",
                "--lossless",
            ])

            self.assertEqual((result, stderr), (0, ""))
            manifest = json.loads(
                (root / "out/paratranz-shards.manifest.json").read_text(encoding="utf-8")
            )
            self.assertEqual(
                manifest["files"],
                [{"relative_path": "empty.json", "parts": []}],
            )
            self.assertEqual(list((root / "out/upload").rglob("*.json")), [])

            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(root / "out/upload"),
                "--manifest", str(root / "out/paratranz-shards.manifest.json"),
                "--baseline-root", str(translations),
                "--output-dir", str(root / "restored"),
                "--lossless",
            ])

            self.assertEqual((result, stderr), (0, ""))
            self.assertEqual(
                json.loads((root / "restored/empty.json").read_text(encoding="utf-8")),
                [],
            )

    def test_export_rejects_duplicate_exact_identity(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            relative = "Sorcery1/duplicate.json"
            source = translations / relative
            source.parent.mkdir(parents=True)
            rows = [
                _row(0),
                {
                    **_row(0),
                    "translation": "different translation",
                    "stage": 3,
                },
            ]
            source.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")
            registry = root / "registry.json"
            registry.write_text(
                json.dumps({"translation_paths": [relative]}), encoding="utf-8"
            )
            output = root / "exchange"

            result, _, stderr = self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(registry),
                "--output-dir", str(output),
            ])

            self.assertEqual(result, 2)
            self.assertIn("duplicate exact identity", stderr)
            self.assertFalse(output.exists())

    def test_export_requires_max_bytes_between_one_and_twenty_megabytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations, registry, _ = self._write_fixture(root)

            for index, value in enumerate((0, -1, 20_000_001)):
                result, _, stderr = self._main([
                    "export-paratranz-shards",
                    "--translations-root", str(translations),
                    "--registry", str(registry),
                    "--output-dir", str(root / f"invalid-{index}"),
                    "--max-bytes", str(value),
                ])
                self.assertEqual(result, 2)
                self.assertIn("max bytes", stderr)

            result, _, stderr = self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(registry),
                "--output-dir", str(root / "twenty-megabytes"),
                "--max-bytes", "20000000",
            ])
            self.assertEqual((result, stderr), (0, ""))

    def test_export_rejects_logical_route_collision_with_generated_part_path(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            first = translations / "Sorcery1/foo.json"
            second = translations / "Sorcery1/foo.__ptpart-001-of-002.json"
            first.parent.mkdir(parents=True)
            first.write_text(
                json.dumps([_row(index, padding=120) for index in range(4)], ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            second.write_text(json.dumps([_row(99)], ensure_ascii=False), encoding="utf-8")
            registry = root / "registry.json"
            registry.write_text(
                json.dumps({"translation_paths": ["Sorcery1/foo.json", second.relative_to(translations).as_posix()]}),
                encoding="utf-8",
            )
            output = root / "exchange"

            result, _, stderr = self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(registry),
                "--output-dir", str(output),
                "--max-bytes", "600",
            ])

            self.assertEqual(result, 2)
            self.assertIn("path collision", stderr)
            self.assertFalse(output.exists())

    def test_export_rejects_windows_case_insensitive_route_collision(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            translations = root / "Localization"
            upper = translations / "Sorcery1/Foo.json"
            lower = translations / "Sorcery1/foo.json"
            upper.parent.mkdir(parents=True)
            upper.write_text(json.dumps([_row(0)], ensure_ascii=False), encoding="utf-8")
            lower.write_text(json.dumps([_row(1)], ensure_ascii=False), encoding="utf-8")
            registry = root / "registry.json"
            registry.write_text(
                json.dumps({"translation_paths": ["Sorcery1/Foo.json", "Sorcery1/foo.json"]}),
                encoding="utf-8",
            )
            output = root / "exchange"

            result, _, stderr = self._main([
                "export-paratranz-shards",
                "--translations-root", str(translations),
                "--registry", str(registry),
                "--output-dir", str(output),
            ])

            self.assertEqual(result, 2)
            self.assertIn("path collision", stderr)
            self.assertFalse(output.exists())

    def test_restore_rejects_empty_manifest_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            input_dir = root / "download"
            input_dir.mkdir()
            manifest = root / "manifest.json"
            manifest.write_text(
                json.dumps({"schema": "sorcery-paratranz-exchange/v1", "files": []}),
                encoding="utf-8",
            )

            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(input_dir),
                "--manifest", str(manifest),
                "--baseline-root", str(root / "baseline"),
                "--output-dir", str(root / "restored"),
            ])

            self.assertEqual(result, 2)
            self.assertIn("files must be a non-empty array", stderr)
            self.assertFalse((root / "restored").exists())

    def test_restore_rejects_zero_row_manifest_part(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            input_dir = root / "download"
            input_dir.mkdir()
            manifest = root / "manifest.json"
            manifest.write_text(
                json.dumps(
                    {
                        "schema": "sorcery-paratranz-exchange/v1",
                        "files": [
                            {
                                "relative_path": "Sorcery1/empty.json",
                                "parts": [
                                    {"path": "Sorcery1/empty.json", "rows": 0}
                                ],
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )

            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(input_dir),
                "--manifest", str(manifest),
                "--baseline-root", str(root / "baseline"),
                "--output-dir", str(root / "restored"),
            ])

            self.assertEqual(result, 2)
            self.assertIn("manifest part row count must be positive", stderr)
            self.assertFalse((root / "restored").exists())

    def test_restore_rejects_manifest_route_and_part_path_case_mismatch(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            baseline = root / "baseline" / "Sorcery1" / "Foo.json"
            baseline.parent.mkdir(parents=True)
            baseline.write_text(
                json.dumps([_row(0)], ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            input_dir = root / "download" / "Sorcery1"
            input_dir.mkdir(parents=True)
            (input_dir / "foo.json").write_text(
                json.dumps([_row(0)], ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            manifest = root / "manifest.json"
            manifest.write_text(
                json.dumps(
                    {
                        "schema": "sorcery-paratranz-exchange/v1",
                        "files": [
                            {
                                "relative_path": "Sorcery1/Foo.json",
                                "parts": [
                                    {"path": "Sorcery1/foo.json", "rows": 1}
                                ],
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )

            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(root / "download"),
                "--manifest", str(manifest),
                "--baseline-root", str(root / "baseline"),
                "--output-dir", str(root / "restored"),
            ])

            self.assertEqual(result, 2)
            self.assertIn("case-insensitive", stderr)
            self.assertFalse((root / "restored").exists())

    def test_restore_rejects_cross_entry_route_part_casefold_collision(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            baseline = root / "baseline"
            (baseline / "Owner.json").parent.mkdir(parents=True)
            (baseline / "Owner.json").write_text(
                json.dumps([_row(0)], ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            (baseline / "foo.json").write_text(
                json.dumps([_row(1)], ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )

            input_dir = root / "download"
            input_dir.mkdir()
            (input_dir / "Foo.json").write_text(
                json.dumps([_row(0)], ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            (input_dir / "Bar.json").write_text(
                json.dumps([_row(1)], ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            manifest = root / "manifest.json"
            manifest.write_text(
                json.dumps(
                    {
                        "schema": "sorcery-paratranz-exchange/v1",
                        "files": [
                            {
                                "relative_path": "Owner.json",
                                "parts": [{"path": "Foo.json", "rows": 1}],
                            },
                            {
                                "relative_path": "foo.json",
                                "parts": [{"path": "Bar.json", "rows": 1}],
                            },
                        ],
                    }
                ),
                encoding="utf-8",
            )

            result, _, stderr = self._main([
                "restore-paratranz-shards",
                "--input-dir", str(input_dir),
                "--manifest", str(manifest),
                "--baseline-root", str(baseline),
                "--output-dir", str(root / "restored"),
            ])

            self.assertEqual(result, 2)
            self.assertIn("case-insensitive", stderr)
            self.assertFalse((root / "restored").exists())


if __name__ == "__main__":
    unittest.main()
