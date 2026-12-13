from __future__ import annotations

import hashlib
import json
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from packages.packager import build_graph, document_render, incremental_tasks, sorcery_build
from packages.packager.incremental_tasks import (
    ContentAddressedCache,
    IncrementalTaskGraph,
    developer_workspace_root,
    materialize_task,
    resolve_authoritative_localization,
)


class IncrementalTaskTests(unittest.TestCase):
    def test_registry_document_keeps_legacy_template_owned_leaf_while_template_is_draft(self) -> None:
        from packages.packager.core import TranslationRow

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "source"
            (source / "s1" / "FightScenes").mkdir(parents=True)
            (source / "s1" / "FightScenes" / "manticore.json").write_text(
                '{"content":["Old ","tail"]}', encoding="utf-8"
            )
            relative = "Sorcery1/FightScenes/manticore_extract.csv.json"
            template = TranslationRow(
                relative, "content.__template__", "⟦Tail:01⟧", "", 0
            )
            legacy = TranslationRow(relative, "content.0", "Old ", "旧", 3)
            snapshot = SimpleNamespace(rows=(template, legacy))
            registry = {
                "containers": [
                    {"id": "s1-data", "source_obb": "s1.obb", "source_tree": "s1"}
                ],
                "documents": [
                    {
                        "id": "manticore",
                        "container": "s1-data",
                        "relative_path": "FightScenes/manticore.json",
                        "adapter": "fight-scenes",
                    }
                ],
                "entries": [
                    {
                        "translation_file": relative,
                        "key": template.key,
                        "document": "manticore",
                        "json_pointer": "/content",
                        "original_sentinel": {
                            "type": "string",
                            "value": template.original,
                        },
                        "target_kind": "concat-layout",
                    }
                ],
                "template_owned": [
                    {
                        "translation_file": relative,
                        "key": legacy.key,
                        "document": "manticore",
                        "json_pointer": "/content/0",
                        "original_sentinel": {
                            "type": "string",
                            "value": legacy.original,
                        },
                        "target_kind": "string",
                        "reason": "template-owned",
                    }
                ],
            }

            output = root / "output"
            document_render._export_registry_document(
                snapshot, registry, source, "manticore", output
            )

            rendered = json.loads(
                (
                    output
                    / "locale"
                    / "zh"
                    / "s1"
                    / "FightScenes"
                    / "manticore.json"
                ).read_text(encoding="utf-8")
            )
            self.assertEqual(rendered["content"], ["旧", "tail"])

    def test_registry_document_resolves_repeated_key_with_empty_original_sentinel(self) -> None:
        from packages.packager.core import TranslationRow

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "source"
            (source / "s1" / "FightScenes").mkdir(parents=True)
            (source / "s1" / "FightScenes" / "manticore.json").write_text(
                '{"content":["","tail"]}', encoding="utf-8"
            )
            relative = "Sorcery1/FightScenes/manticore_extract.csv.json"
            empty = TranslationRow(relative, "same-key", "", "空译", 3)
            template = TranslationRow(relative, "same-key", "tail", "", 0)
            snapshot = SimpleNamespace(rows=(empty, template))
            registry = {
                "containers": [
                    {"id": "s1-data", "source_obb": "s1.obb", "source_tree": "s1"}
                ],
                "documents": [
                    {
                        "id": "manticore",
                        "container": "s1-data",
                        "relative_path": "FightScenes/manticore.json",
                        "adapter": "fight-scenes",
                    }
                ],
                "entries": [
                    {
                        "translation_file": relative,
                        "key": empty.key,
                        "document": "manticore",
                        "json_pointer": "/content/0",
                        "original_sentinel": {"type": "string", "value": empty.original},
                        "target_kind": "string",
                    },
                    {
                        "translation_file": relative,
                        "key": template.key,
                        "document": "manticore",
                        "json_pointer": "/content",
                        "original_sentinel": {"type": "string", "value": template.original},
                        "target_kind": "concat-layout",
                    },
                ],
                "template_owned": [],
            }

            output = root / "output"
            document_render._export_registry_document(
                snapshot, registry, source, "manticore", output
            )

            rendered = json.loads(
                (
                    output
                    / "locale"
                    / "zh"
                    / "s1"
                    / "FightScenes"
                    / "manticore.json"
                ).read_text(encoding="utf-8")
            )
            self.assertEqual(rendered["content"], ["空译", "tail"])

    def test_doctor_coverage_compiles_the_project_registry(self) -> None:

        with tempfile.TemporaryDirectory() as temporary:
            workspace = Path(temporary)
            project = workspace / "SorceryFontHook"
            translations = workspace / "Localization"
            (project / "config").mkdir(parents=True)
            (project / "localization" / "source").mkdir(parents=True)
            translations.mkdir()
            (translations / "rows.json").write_text("[]", encoding="utf-8")
            registry = {
                "schema": "sorcery-localization-import-manifest/v3",
                "translation_paths": ["rows.json"],
            }
            (project / "config" / "registry.json").write_text(
                json.dumps(registry), encoding="utf-8"
            )
            localization = SimpleNamespace(
                paratranz_root=Path("Localization"),
                registry_path=Path("config/registry.json"),
            )
            snapshot = SimpleNamespace(rows=("row",), relative_paths=("rows.json",))
            calls: list[str] = []
            modules = SimpleNamespace(
                load_manifest=lambda _path: (_ for _ in ()).throw(
                    AssertionError("legacy manifest path called")
                ),
                load_translation_snapshot=lambda _root, *, allowlist: snapshot,
                compile_publication_groups=lambda value, loaded, source: calls.append(
                    "compile"
                ),
                build_coverage_report=lambda rows, loaded: {
                    "valid": rows == snapshot.rows and loaded == registry
                },
            )

            report = build_graph._coverage(project, localization, modules)

            self.assertTrue(report["valid"])
            self.assertEqual(calls, ["compile"])

    def test_build_rejects_non_authoritative_project_relative_translation_root(self) -> None:

        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary) / "SorceryFontHook"
            (project / "translations").mkdir(parents=True)
            localization = SimpleNamespace(paratranz_root=Path("translations"))

            with self.assertRaisesRegex(ValueError, "must be Localization"):
                build_graph._translations(project, localization)

    def test_linked_worktree_resolves_primary_game_workspace(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            game = Path(temporary) / "Sorcery!"
            checkout = game / "SorceryFontHook"
            worktree = checkout / ".worktrees" / "feature"
            git_dir = checkout / ".git" / "worktrees" / "feature"
            git_dir.mkdir(parents=True)
            worktree.mkdir(parents=True)
            (worktree / ".git").write_text(f"gitdir: {git_dir}\n", encoding="utf-8")

            self.assertEqual(developer_workspace_root(worktree), game.resolve())

    def test_build_cli_exposes_explicit_no_cache_diagnostic(self) -> None:

        with patch.object(sorcery_build, "build", return_value={"status": "ok"}) as build:
            result = sorcery_build.main(["build", "--project-root", ".", "--no-cache"])

        self.assertEqual(result, 0)
        build.assert_called_once_with(
            Path(".").resolve(), profiles=None, fallback_font=None, no_cache=True
        )

    def test_cache_hit_uses_canonical_key_and_does_not_call_builder(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            cache = ContentAddressedCache(Path(temporary) / "cache", "test-v1")
            calls: list[str] = []

            def build(staging: Path) -> None:
                calls.append("built")
                (staging / "nested").mkdir()
                (staging / "nested" / "artifact.txt").write_text("artifact", encoding="utf-8")

            first = cache.run("compile", {"b": 2, "a": 1}, build)
            second = cache.run("compile", {"a": 1, "b": 2}, build)

            self.assertFalse(first.hit)
            self.assertTrue(second.hit)
            self.assertEqual(first.key, second.key)
            self.assertEqual(calls, ["built"])
            complete = json.loads((second.path / "complete.json").read_text(encoding="utf-8"))
            self.assertEqual(complete["key"], second.key)
            self.assertEqual(complete["outputs"][0]["path"], "nested/artifact.txt")
            self.assertEqual(set(complete["outputs"][0]), {"path", "sha256"})

    def test_legacy_manifest_size_is_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            cache = ContentAddressedCache(Path(temporary) / "cache", "test-v1")

            def build(staging: Path) -> None:
                (staging / "out.txt").write_text("payload", encoding="utf-8")

            first = cache.run("compile", {}, build)
            complete_path = first.path / "complete.json"
            manifest = json.loads(complete_path.read_text(encoding="utf-8"))
            manifest["outputs"][0]["size"] = "stale legacy metadata"
            complete_path.write_bytes(incremental_tasks.canonical_json_bytes(manifest))

            def unexpected_build(_staging: Path) -> None:
                self.fail("legacy size metadata must not invalidate a cache hit")

            second = cache.run("compile", {}, unexpected_build)
            self.assertTrue(second.hit)
            self.assertEqual(set(second.outputs[0]), {"path", "sha256"})

    def test_cache_write_and_hit_hash_each_output_only_once(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            cache = ContentAddressedCache(Path(temporary) / "cache", "test-v1")

            def build(staging: Path) -> None:
                (staging / "first.txt").write_text("first", encoding="utf-8")
                nested = staging / "nested"
                nested.mkdir()
                (nested / "second.txt").write_text("second", encoding="utf-8")

            with patch(
                "packages.packager.incremental_tasks._sha256_file",
                wraps=incremental_tasks._sha256_file,
            ) as digest:
                first = cache.run("compile", {}, build)
                self.assertFalse(first.hit)
                self.assertEqual(digest.call_count, 2)

            with patch(
                "packages.packager.incremental_tasks._sha256_file",
                wraps=incremental_tasks._sha256_file,
            ) as digest:
                second = cache.run("compile", {}, build)
                self.assertTrue(second.hit)
                self.assertEqual(digest.call_count, 2)

    def test_corrupt_entry_is_quarantined_without_invalidating_other_keys(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            cache = ContentAddressedCache(Path(temporary) / "cache", "test-v1")
            calls = {"one": 0, "two": 0}

            def builder(name: str):
                def build(staging: Path) -> None:
                    calls[name] += 1
                    (staging / "out.txt").write_text(name, encoding="utf-8")

                return build

            one = cache.run("member", {"name": "one"}, builder("one"))
            two = cache.run("member", {"name": "two"}, builder("two"))
            (one.path / "out.txt").write_text("corrupt", encoding="utf-8")

            rebuilt = cache.run("member", {"name": "one"}, builder("one"))
            preserved = cache.run("member", {"name": "two"}, builder("two"))

            self.assertFalse(rebuilt.hit)
            self.assertTrue(preserved.hit)
            self.assertEqual(calls, {"one": 2, "two": 1})
            quarantined = list((cache.schema_root / ".corrupt").glob(f"{one.key}.*"))
            self.assertEqual(len(quarantined), 1)

    def test_per_key_lock_allows_only_one_concurrent_builder(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            cache = ContentAddressedCache(Path(temporary) / "cache", "test-v1")
            entered = threading.Event()
            release = threading.Event()
            calls = 0
            results = []

            def build(staging: Path) -> None:
                nonlocal calls
                calls += 1
                entered.set()
                release.wait(5)
                (staging / "out.txt").write_text("shared", encoding="utf-8")

            def run() -> None:
                results.append(cache.run("shared", {"input": 1}, build))

            first = threading.Thread(target=run)
            second = threading.Thread(target=run)
            first.start()
            self.assertTrue(entered.wait(5))
            second.start()
            time.sleep(0.05)
            release.set()
            first.join(5)
            second.join(5)

            self.assertEqual(calls, 1)
            self.assertEqual(sorted(result.hit for result in results), [False, True])

    def _make_directory_link(self, link: Path, target: Path):
        if sys.platform != "win32":
            link.symlink_to(target, target_is_directory=True)
            return link.unlink
        completed = subprocess.run(
            ["cmd", "/u", "/c", "mklink", "/J", str(link), str(target)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            encoding="utf-16-le",
        )
        self.assertEqual(completed.returncode, 0, completed.stdout.strip())
        return link.rmdir

    def _materialize_fixture(self, root: Path, relative: str = "payload.txt"):
        cache = ContentAddressedCache(root / "cache", "test-v1")

        def build(staging: Path) -> None:
            output = staging.joinpath(*relative.split("/"))
            output.parent.mkdir(parents=True, exist_ok=True)
            output.write_bytes(b"payload")

        return cache.run("publish", {}, build)

    def test_materialize_rejects_reparse_output_root_ancestor(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            result = self._materialize_fixture(root)
            external = root / "external"
            external.mkdir()
            link = root / "output-link"
            remove_link = self._make_directory_link(link, external)
            try:
                with self.assertRaisesRegex(ValueError, "reparse"):
                    materialize_task(result, link / "publish")
                self.assertFalse((external / "publish" / "payload.txt").exists())
            finally:
                remove_link()

    def test_materialize_rejects_reparse_destination_parent_without_external_write(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            result = self._materialize_fixture(root, "linked/payload.txt")
            output = root / "output"
            output.mkdir()
            external = root / "external"
            external.mkdir()
            link = output / "linked"
            remove_link = self._make_directory_link(link, external)
            try:
                with self.assertRaisesRegex(ValueError, "reparse"):
                    materialize_task(result, output)
                self.assertFalse((external / "payload.txt").exists())
            finally:
                remove_link()

    def test_materialize_rejects_existing_reparse_destination(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            result = self._materialize_fixture(root)
            output = root / "output"
            output.mkdir()
            external = root / "external"
            external.mkdir()
            destination = output / "payload.txt"
            remove_link = self._make_directory_link(destination, external)
            try:
                with self.assertRaisesRegex(ValueError, "reparse"):
                    materialize_task(result, output)
                self.assertFalse((external / "payload.txt").exists())
            finally:
                remove_link()

    def test_authoritative_root_is_mode_specific_and_has_canonical_digest(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            workspace = Path(temporary) / "workspace"
            project = workspace / "SorceryFontHook"
            developer_root = workspace / "Localization"
            installer = Path(temporary) / "release" / "Install.exe"
            player_root = installer.parent / "Localization"
            project.mkdir(parents=True)
            developer_root.mkdir()
            player_root.mkdir(parents=True)
            installer.write_bytes(b"installer")
            for root, value in ((developer_root, b"dev"), (player_root, b"player")):
                (root / "Sorcery1").mkdir()
                (root / "Sorcery1" / "rows.json").write_bytes(value)

            developer = resolve_authoritative_localization(
                project, mode="developer", expected_paths=("Sorcery1/rows.json",)
            )
            player = resolve_authoritative_localization(
                installer, mode="player", expected_paths=("Sorcery1/rows.json",)
            )

            self.assertEqual(developer.root, developer_root.resolve())
            self.assertEqual(player.root, player_root.resolve())
            expected = hashlib.sha256(
                b"Sorcery1/rows.json\0dev\0"
            ).hexdigest()
            self.assertEqual(developer.digest, expected)
            self.assertNotEqual(developer.digest, player.digest)

            (developer_root / "extra.json").write_text("[]", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "path set"):
                resolve_authoritative_localization(
                    project, mode="developer", expected_paths=("Sorcery1/rows.json",)
                )

    def test_template_only_change_rebuilds_only_localization_dependents(self) -> None:
        from packages.packager import build_localization_charset, core

        with tempfile.TemporaryDirectory() as temporary:
            workspace = Path(temporary)
            root = workspace / "SorceryFontHook"
            translations = workspace / "Localization"
            translations.mkdir(parents=True)
            fight_source = root / "localization" / "source" / "s1" / "FightScenes"
            fight_source.mkdir(parents=True)
            (fight_source / "manticore.json").write_text('{"a":"a"}', encoding="utf-8")
            (fight_source / "ogre.json").write_text('{"b":"b"}', encoding="utf-8")
            (root / "config").mkdir()
            relatives = (
                "Sorcery1/FightScenes/manticore_extract.csv.json",
                "Sorcery1/FightScenes/ogre_extract.csv.json",
            )

            def write_translation(index, value):
                path = translations / relatives[index]
                path.parent.mkdir(parents=True, exist_ok=True)
                key = ("a", "b")[index]
                path.write_text(json.dumps([{
                    "key": key, "original": key, "translation": value, "stage": 1,
                }], ensure_ascii=False), encoding="utf-8")

            write_translation(0, "甲乙")
            write_translation(1, "稳定")
            registry = {
                "schema": "sorcery-localization-import-manifest/v3",
                "translation_paths": list(relatives),
                "containers": [
                    {"id": "s1-data", "source_obb": "s1.obb", "source_obb_sha256": "1" * 64, "source_tree": "s1"}
                ],
                "documents": [
                    {"id": "manticore", "container": "s1-data", "relative_path": "FightScenes/manticore.json", "source_sha256": "a" * 64, "adapter": "fight-scenes", "adapter_version": 2},
                    {"id": "ogre", "container": "s1-data", "relative_path": "FightScenes/ogre.json", "source_sha256": "b" * 64, "adapter": "fight-scenes", "adapter_version": 2},
                ],
                "entries": [
                    {"translation_file": relatives[0], "key": "a", "document": "manticore", "json_pointer": "/a", "original_sentinel": {"type": "string", "value": "a", "utf8_sha256": "a" * 64}},
                    {"translation_file": relatives[1], "key": "b", "document": "ogre", "json_pointer": "/b", "original_sentinel": {"type": "string", "value": "b", "utf8_sha256": "b" * 64}},
                ],
                "template_owned": [],
                "shadowed_entries": [],
                "counts": {},
            }
            registry_path = root / "config" / "paratranz-registry.json"
            registry_path.write_text(json.dumps(registry), encoding="utf-8")
            calls: list[str] = []

            class Modules:
                load_translation_snapshot = staticmethod(core.load_translation_snapshot)
                collect_translation_characters = staticmethod(build_localization_charset.collect_translation_characters)

                def export_registry_document(self, current_snapshot, current_registry, source, document_id, output):
                    calls.append(f"export:{document_id}")
                    document_render._export_registry_document(
                        current_snapshot, current_registry, source, document_id, output
                    )

                def build_coverage_report(self, _rows, _registry):
                    calls.append("coverage")
                    return {"valid": True}

                def write_report_pair(self, output, report):
                    output.parent.mkdir(parents=True, exist_ok=True)
                    output.with_suffix(".json").write_text(json.dumps(report), encoding="utf-8")
                    output.with_suffix(".txt").write_text("report", encoding="utf-8")

                def compile_template_artifacts(self, _snapshot, _registry, _source, output):
                    calls.append("templates")
                    (output / "reports").mkdir(parents=True, exist_ok=True)
                    digest = hashlib.sha256((translations / relatives[0]).read_bytes()).hexdigest()
                    (output / "runtime-layouts.json").write_text(digest, encoding="ascii")
                    (output / "reports" / "templates.json").write_text(digest, encoding="ascii")
                    (output / "reports" / "templates.txt").write_text(digest, encoding="ascii")

            modules = Modules()
            font = SimpleNamespace(release_profiles=("One",))
            localization = SimpleNamespace(
                schema_version=1,
                paratranz_root=Path("Localization"),
                registry_path=Path("config/paratranz-registry.json"),
                output_dir=Path(".generated/localization"),
            )
            first = build_graph._build(root, font, localization, modules, {})
            output = root / localization.output_dir
            characters = output / "characters.txt"
            ogre = output / "locale/zh/s1/FightScenes/ogre.json"
            stable = {path: (path.stat().st_mtime_ns, path.read_bytes()) for path in (characters, ogre)}
            manticore = output / "locale/zh/s1/FightScenes/manticore.json"
            templates = output / "reports/templates.json"
            layouts = output / "runtime-layouts.json"
            previous_reports = {path: path.read_bytes() for path in (templates, layouts)}

            calls.clear()
            write_translation(0, "乙甲")
            second = build_graph._build(root, font, localization, modules, {})

            self.assertEqual(json.loads(manticore.read_bytes())["a"], "乙甲")
            self.assertTrue(all(path.read_bytes() != data for path, data in previous_reports.items()))
            self.assertEqual(stable, {path: (path.stat().st_mtime_ns, path.read_bytes()) for path in stable})
            self.assertIn("export:manticore", calls)
            self.assertIn("templates", calls)
            self.assertIn("coverage", calls)
            self.assertNotIn("export:ogre", calls)
            self.assertEqual(first["incremental"]["localization_misses"], 2)
            self.assertEqual(second["incremental"]["localization_hits"], 1)
            self.assertNotEqual(first["incremental"]["localization_keys"]["manticore"],
                                second["incremental"]["localization_keys"]["manticore"])
            self.assertFalse(first["incremental"]["charset"]["hit"])
            self.assertTrue(second["incremental"]["charset"]["hit"])
            self.assertEqual(first["incremental"]["charset"]["key"], second["incremental"]["charset"]["key"])

            calls.clear()
            write_translation(0, "乙汉")
            third = build_graph._build(root, font, localization, modules, {})

            self.assertEqual(json.loads(manticore.read_bytes())["a"], "乙汉")
            self.assertIn("汉", characters.read_text(encoding="utf-8"))
            self.assertFalse(third["incremental"]["charset"]["hit"])
            self.assertNotEqual(second["incremental"]["charset"]["key"], third["incremental"]["charset"]["key"])
            self.assertEqual(third["incremental"]["localization_hits"], 1)
            self.assertNotIn("export:ogre", calls)
            self.assertEqual(len({result["incremental"]["localization_keys"]["ogre"]
                                  for result in (first, second, third)}), 1)


if __name__ == "__main__":
    unittest.main()
