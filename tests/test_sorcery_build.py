from __future__ import annotations

import hashlib
import io
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from packages.packager import (
    build_graph,
    document_render,
    incremental_selection,
    release_package,
    release_verify,
    sorcery_build,
)


class SorceryBuildTests(unittest.TestCase):
    def test_frozen_and_live_renderers_share_fixed_literal_pointer_writes(self) -> None:
        from packages.packager.core import TranslationRow, TranslationSnapshot

        with tempfile.TemporaryDirectory() as temporary:
            source_root = Path(temporary)
            path = source_root / "common/document.json"
            path.parent.mkdir()
            path.write_text('{"first":"Old","second":"Other"}', encoding="utf-8")
            route = "document.json"
            document = "document"
            legacy = TranslationRow(route, "leaf", "Old", "旧译", 5)
            original = "Old⟦Value⟧Other"
            template = TranslationRow(route, "root.__body_template__", original, "新译⟦Value⟧后半句", 5)
            registry = {
                "containers": [{"id": "common", "source_obb": "common.obb", "source_tree": "common"}],
                "documents": [{"id": document, "container": "common", "adapter": "json", "relative_path": route}],
                "entries": [{
                    "document": document, "translation_file": route, "json_pointer": "/first",
                    "key": legacy.key, "original_sentinel": {"value": legacy.original},
                }],
                "fixed_templates": [{
                    "document": document, "translation_file": route, "key": template.key,
                    "original_sentinel": {"value": original}, "tokens": ["⟦Value⟧"],
                    "segments": [
                        [{"json_pointer": "/first", "original": "Old"}],
                        [{"json_pointer": "/second", "original": "Other"}],
                    ],
                }],
            }
            snapshot = TranslationSnapshot((legacy, template), (route,), "")
            frozen = document_render._freeze_locale_sources(registry, source_root, {})
            live = document_render._render_registry_document(snapshot, registry, source_root, document)
            cached = document_render._render_registry_document(
                snapshot, registry, source_root, document, render_source=frozen[document],
            )
            self.assertEqual(cached, live)
            self.assertEqual(json.loads(live["locale/zh/common/document.json"]), {
                "first": "新译", "second": "后半句",
            })

    def test_preview_package_cli_and_switch_back_to_strict(self) -> None:

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._project(root)
            font, localization = self._configs(root)
            registry = root / localization.output_dir / 'paratranz-registry.json'
            registry.parent.mkdir(parents=True)
            registry.write_text('{"preview_templates":true}', encoding='utf-8')
            with (
                patch.object(sorcery_build, 'package', return_value={}) as package,
                patch.object(sorcery_build, '_write_json_result'),
                patch.object(build_graph, '_layout', return_value=(root, font, localization, SimpleNamespace())),
                patch.object(build_graph, '_translations', return_value=(root, object())),
                patch.object(build_graph, '_snapshot', return_value={}),
                patch.object(build_graph, '_build', return_value={}) as build,
            ):
                self.assertEqual(sorcery_build.main([
                    'package', '--output-dir', temporary, '--preview-templates',
                    '--ci-evidence',
                ]), 0)
                self.assertTrue(package.call_args.kwargs['preview_templates'])
                self.assertTrue(package.call_args.kwargs['ci_evidence'])
                build_graph.build(root, incremental_paths=('one.json',))
                self.assertFalse(build.call_args.kwargs['preview_templates'])
                self.assertFalse(build.call_args.kwargs['auto_incremental'])
                self.assertIsNone(build.call_args.args[8])

    def test_archive_rejects_unexpected_and_forbidden_members(self) -> None:
        from packages.packager.release_verify import _verify_zip

        with tempfile.TemporaryDirectory() as temporary:
            archive = Path(temporary) / "release.zip"
            allowed = "SorceryFontHook/SorceryFontHook.dll"
            forbidden = "SorceryFontHook/game.obb"
            with zipfile.ZipFile(archive, "w") as package_archive:
                package_archive.writestr(forbidden, b"original game")
                package_archive.writestr(allowed, b"hook")
            with self.assertRaisesRegex(ValueError, "unexpected ZIP members"):
                _verify_zip(archive, {allowed})
            with self.assertRaisesRegex(ValueError, "forbidden ZIP member"):
                _verify_zip(archive, {allowed, forbidden})

    def test_changed_path_policy_returns_minimal_targets_without_touching_filesystem(self) -> None:

        policy = sorcery_build.changed_path_policy(
            [
                Path("packages\\packager\\core.py"),
                "src/runtime_layouts.cpp",
                "include/sfh/runtime_layouts.h",
                "config/localization-build.toml",
                "src/runtime_layouts.cpp",  # duplicate paths do not duplicate targets
            ]
        )

        self.assertEqual(
            policy,
            {
                "paths": (
                    "config/localization-build.toml",
                    "include/sfh/runtime_layouts.h",
                    "packages/packager/core.py",
                    "src/runtime_layouts.cpp",
                ),
                "categories": {
                    "python-only": ("packages/packager/core.py",),
                    "native-source": ("src/runtime_layouts.cpp",),
                    "native-header": ("include/sfh/runtime_layouts.h",),
                    "release-assets": ("config/localization-build.toml",),
                },
                "targets": ("python-localization", "native-tests", "release-assets"),
            },
        )

    def test_changed_path_policy_rejects_dot_and_colon_components(self) -> None:

        for changed_path in (".", "nested:component/file.txt", "nested/file:name.txt"):
            with self.subTest(changed_path=changed_path):
                with self.assertRaisesRegex(ValueError, "repository-relative"):
                    sorcery_build.changed_path_policy([changed_path])

    def test_changed_path_policy_rejects_raw_empty_dot_and_parent_components(self) -> None:

        for changed_path in (
            "nested//file.txt",
            "nested/./file.txt",
            "nested/../file.txt",
            "././file.txt",
            "./nested//file.txt",
            "nested/file.txt/",
        ):
            with self.subTest(changed_path=changed_path):
                with self.assertRaisesRegex(ValueError, "repository-relative"):
                    sorcery_build.changed_path_policy([changed_path])

    def test_changed_path_policy_allows_one_leading_dot_slash(self) -> None:

        self.assertEqual(
            sorcery_build.changed_path_policy(["./packages/packager/core.py"])["paths"],
            ("packages/packager/core.py",),
        )

    def test_incremental_selector_maps_authoritative_translation_to_existing_graph_nodes(self) -> None:
        registry = {
            "schema": "sorcery-localization-import-manifest/v3",
            "translation_paths": [
                "Sorcery1/FightScenes/manticore_extract.csv.json",
                "Sorcery1/FightScenes/ogre_extract.csv.json",
            ],
            "documents": [
                {"id": "manticore"},
                {"id": "ogre"},
            ],
            "entries": [
                {
                    "translation_file": "Sorcery1/FightScenes/manticore_extract.csv.json",
                    "document": "manticore",
                },
                {
                    "translation_file": "Sorcery1/FightScenes/ogre_extract.csv.json",
                    "document": "ogre",
                },
            ],
            "template_owned": [],
            "shadowed_entries": [],
        }

        selection = incremental_selection._select_incremental_tasks(
            ["Localization/Sorcery1/FightScenes/manticore_extract.csv.json"],
            registry,
        )

        self.assertEqual(selection["targets"], ("python-localization",))
        self.assertEqual(selection["documents"], ("manticore",))
        self.assertEqual(
            selection["localization"], ("translation-export", "locale:manticore", "localization-charset")
        )

    def test_incremental_selector_widens_template_translation_to_structural_nodes(self) -> None:
        relative = "Sorcery1/FightScenes/manticore_extract.csv.json"
        registry = {
            "schema": "sorcery-localization-import-manifest/v3",
            "translation_paths": [relative],
            "documents": [{"id": "manticore"}, {"id": "ogre"}],
            "entries": [
                {
                    "translation_file": relative,
                    "document": "manticore",
                    "target_kind": "concat-layout",
                }
            ],
            "template_owned": [],
            "shadowed_entries": [],
        }

        selection = incremental_selection._select_incremental_tasks(
            ["Localization/" + relative],
            registry,
        )

        self.assertFalse(selection["global"])
        self.assertEqual(selection["documents"], ("manticore",))
        self.assertEqual(
            selection["localization"],
            (
                "translation-export",
                "locale:manticore",
                "localization-charset",
            ),
        )

    def test_incremental_selector_widens_source_registry_and_branch_inventory(self) -> None:
        registry = {
            "schema": "sorcery-localization-import-manifest/v3",
            "translation_paths": [],
            "documents": [{"id": "manticore"}],
            "entries": [],
            "template_owned": [],
            "shadowed_entries": [],
        }
        for path in (
            "config/paratranz-registry.json",
            "localization/source/s1/FightScenes/manticore.json",
            "localization/body-branch-flush-v1-inventory.json",
        ):
            with self.subTest(path=path):
                selection = incremental_selection._select_incremental_tasks([path], registry)
                self.assertTrue(selection["global"])
                self.assertEqual(selection["documents"], ("manticore",))

    def test_incremental_selector_fails_closed_for_native_and_release_paths(self) -> None:
        registry = {
            "schema": "sorcery-localization-import-manifest/v3",
            "translation_paths": [],
            "documents": [],
            "entries": [],
            "template_owned": [],
            "shadowed_entries": [],
        }
        for changed in ("src/runtime_layouts.cpp", "config/localization-build.toml"):
            with self.subTest(changed=changed):
                with self.assertRaisesRegex(ValueError, "external-target-required"):
                    incremental_selection._select_incremental_tasks([changed], registry)

    def test_auto_incremental_locale_miss_refreshes_template_and_coverage_artifacts(self) -> None:
        from packages.packager.core import TranslationRow
        from packages.packager.template_compiler import build_migration_report

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "SorceryFontHook"
            root.mkdir(parents=True)
            (root / "config").mkdir()
            (root / "config" / "font-build.toml").write_text("font", encoding="utf-8")
            (root / "config" / "localization-build.toml").write_text("locale", encoding="utf-8")
            (root / "profiles").mkdir()
            (root / "localization" / "source").mkdir(parents=True)
            translations = root.parent / "Localization"
            relative = "Sorcery1/FightScenes/manticore_extract.csv.json"
            translation_path = translations / relative
            translation_path.parent.mkdir(parents=True)
            translation_path.write_text(
                json.dumps([{"key": "manticore", "original": "old", "translation": "甲", "stage": 1}], ensure_ascii=False),
                encoding="utf-8",
            )
            registry = {
                "schema": "sorcery-localization-import-manifest/v3",
                "translation_paths": [relative],
                "containers": [{"id": "s1-data", "source_obb": "s1.obb", "source_tree": "s1"}],
                "documents": [{
                    "id": "manticore",
                    "container": "s1-data",
                    "relative_path": "FightScenes/manticore.json",
                    "adapter": "fight-scenes",
                }],
                "entries": [],
                "template_owned": [],
                "shadowed_entries": [],
            }
            (root / "registry.json").write_text(json.dumps(registry), encoding="utf-8")
            font = SimpleNamespace(
                profile_root=Path("profiles"), release_profiles=("One",), output_dir=Path(".generated/fonts")
            )
            localization = SimpleNamespace(
                schema_version=2,
                paratranz_root=Path("Localization"),
                registry_path=Path("registry.json"),
                output_dir=Path(".generated/localization"),
            )
            identity = SimpleNamespace(
                paths=(relative,), digest="a" * 64,
                manifest=lambda **_: {"paths": [relative]},
            )
            calls: list[tuple[str, str]] = []

            def load_snapshot(_translations, *, allowlist):
                self.assertEqual(tuple(allowlist), (relative,))
                record = json.loads(translation_path.read_text(encoding="utf-8"))[0]
                translation = record["translation"]
                return SimpleNamespace(
                    rows=(TranslationRow(relative, "manticore", "old", translation, 1),),
                    relative_paths=(relative,),
                    canonical_sha256=("b" if translation == "甲" else "c") * 64,
                )

            def export_document(_snapshot, _registry, _source, _document, output):
                path = output / "locale" / "zh" / "s1" / "FightScenes" / "manticore.json"
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("locale", encoding="utf-8")
                calls.append(("locale", "built"))

            def compile_templates(_snapshot, _registry, _source, output, **_options):
                calls.append(("template-artifacts", "built"))
                (output / "runtime-layouts.json").write_text("runtime-" + identity.digest[0], encoding="utf-8")
                (output / ".template-artifacts-result.json").write_text(
                    '{"emitted_layouts":[]}', encoding="utf-8"
                )

            def coverage(_rows, _registry):
                calls.append(("coverage-report", "built"))
                return {"valid": True, "translation": identity.digest[0]}

            def write_report(output, report):
                output.parent.mkdir(parents=True, exist_ok=True)
                output.with_suffix(".json").write_text(json.dumps(report), encoding="utf-8")
                output.with_suffix(".txt").write_text("coverage", encoding="utf-8")

            modules = SimpleNamespace(
                load_translation_snapshot=load_snapshot,
                collect_translation_characters=lambda _translations: "汉",
                export_registry_document=export_document,
                compile_template_artifacts=compile_templates,
                build_coverage_report=coverage,
                build_migration_report=build_migration_report,
                build_translation_diff=lambda before, after, _registry: {
                    "before": [row.translation for row in before], "after": [row.translation for row in after],
                },
                write_report_pair=write_report,
            )

            with (
                patch.object(
                    build_graph,
                    "_layout",
                    return_value=(root, font, localization, modules),
                ),
                patch.object(
                    build_graph,
                    "_translations",
                    return_value=(translations, identity),
                ),
                patch.object(build_graph, "_snapshot_for_auto_incremental", return_value={}),
                patch.object(build_graph, "_snapshot", return_value={}),
            ):
                first = build_graph.build(root)
                calls.clear()
                identity.digest = "d" * 64
                translation_path.write_text(
                    json.dumps([{"key": "manticore", "original": "old", "translation": "乙", "stage": 1}], ensure_ascii=False),
                    encoding="utf-8",
                )
                second = build_graph.build(root)

            runtime = root / ".generated" / "localization" / "runtime-layouts.json"
            coverage_report = root / ".generated" / "localization" / "coverage.json"
            self.assertEqual(runtime.read_text(encoding="utf-8"), "runtime-d")
            self.assertEqual(json.loads(coverage_report.read_text(encoding="utf-8"))["translation"], "d")
            self.assertIn(("template-artifacts", "built"), calls)
            self.assertIn(("coverage-report", "built"), calls)
            self.assertIn("template-artifacts", second["executed"]["localization"])
            self.assertIn("coverage-report", second["executed"]["localization"])
            self.assertEqual(first["mode"], "incremental")
            self.assertEqual(second["mode"], "incremental")

    def test_incremental_overlay_publication_rolls_back_prior_files_on_failure(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            staged = root / "staged"
            output = root / "output"
            staged.mkdir()
            output.mkdir()
            (staged / "one.txt").write_text("new-one", encoding="utf-8")
            (staged / "two.txt").write_text("new-two", encoding="utf-8")
            (output / "one.txt").write_text("old-one", encoding="utf-8")
            (output / "two.txt").write_text("old-two", encoding="utf-8")
            original_replace = incremental_selection.os.replace
            calls = 0

            def fail_second_replace(source, destination):
                nonlocal calls
                # The first replace is the backup of one.txt; fail when the
                # second file is about to be published.
                calls += 1
                if calls == 3:
                    raise OSError("injected publication failure")
                return original_replace(source, destination)

            with patch.object(incremental_selection.os, "replace", side_effect=fail_second_replace):
                with self.assertRaisesRegex(OSError, "injected publication failure"):
                    incremental_selection._publish_incremental_overlays(((staged, output),))

            self.assertEqual((output / "one.txt").read_text(encoding="utf-8"), "old-one")
            self.assertEqual((output / "two.txt").read_text(encoding="utf-8"), "old-two")

    def test_incremental_overlay_publication_skips_identical_file_and_preserves_mtime(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            staged = root / "staged"
            output = root / "output"
            staged.mkdir()
            output.mkdir()
            (staged / "same.txt").write_bytes(b"unchanged")
            destination = output / "same.txt"
            destination.write_bytes(b"unchanged")
            requested_mtime = 1_600_000_000_123_456_789
            os.utime(destination, ns=(requested_mtime, requested_mtime))
            expected_mtime = destination.stat().st_mtime_ns
            original_replace = incremental_selection.os.replace

            with patch.object(
                incremental_selection.os, "replace", wraps=original_replace
            ) as replace:
                incremental_selection._publish_incremental_overlays(((staged, output),))

            self.assertEqual(destination.read_bytes(), b"unchanged")
            self.assertEqual(destination.stat().st_mtime_ns, expected_mtime)
            replace.assert_not_called()

    def test_incremental_overlay_failure_rolls_back_changed_files_after_identical_skip(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            staged = root / "staged"
            output = root / "output"
            staged.mkdir()
            output.mkdir()
            # Lexical order makes the identical skip happen before the
            # changed publication and its injected failure.
            (staged / "a-same.txt").write_bytes(b"same")
            (staged / "b-changed.txt").write_bytes(b"new-changed")
            (staged / "c-failed.txt").write_bytes(b"new-failed")
            same = output / "a-same.txt"
            same.write_bytes(b"same")
            (output / "b-changed.txt").write_bytes(b"old-changed")
            (output / "c-failed.txt").write_bytes(b"old-failed")
            requested_mtime = 1_600_000_000_123_456_789
            os.utime(same, ns=(requested_mtime, requested_mtime))
            expected_mtime = same.stat().st_mtime_ns
            original_replace = incremental_selection.os.replace
            calls = 0

            def fail_failed_backup(source, destination):
                nonlocal calls
                calls += 1
                # same.txt is skipped; b-changed backup/publication then fails
                # while preparing c-failed.
                if calls == 3:
                    raise OSError("injected publication failure")
                return original_replace(source, destination)

            with patch.object(incremental_selection.os, "replace", side_effect=fail_failed_backup):
                with self.assertRaisesRegex(OSError, "injected publication failure"):
                    incremental_selection._publish_incremental_overlays(((staged, output),))

            self.assertEqual(same.read_bytes(), b"same")
            self.assertEqual(same.stat().st_mtime_ns, expected_mtime)
            self.assertEqual((output / "b-changed.txt").read_bytes(), b"old-changed")
            self.assertEqual((output / "c-failed.txt").read_bytes(), b"old-failed")

    def test_json_output_is_utf8_when_console_codepage_cannot_encode_a_report_character(self) -> None:

        encoded = io.BytesIO()
        console = io.TextIOWrapper(encoded, encoding="gbk")
        with patch.object(sorcery_build, "doctor", return_value={"character": "\u0f6b"}), patch(
            "sys.stdout", console
        ):
            self.assertEqual(sorcery_build.main(["doctor", "--project-root", "."]), 0)

        self.assertEqual(
            encoded.getvalue().decode("utf-8"),
            '{"character": "\u0f6b"}\n',
        )

    def test_v3_build_caches_authoritative_charset_and_template_reports(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "project"
            root.mkdir()
            self._project(root)
            (root / "localization" / "source").mkdir(parents=True)
            frozen_branch_inventory = {"schema_version": 1, "accepted": [], "excluded": []}
            (root / "localization" / "body-branch-flush-v1-inventory.json").write_text(
                json.dumps(frozen_branch_inventory), encoding="utf-8"
            )
            registry = {
                "schema": "sorcery-localization-import-manifest/v3",
                "translation_paths": [],
                "documents": [],
                "entries": [],
                "template_owned": [],
                "shadowed_entries": [],
                "branch_flush_windows": [],
            }
            (root / "registry.json").write_text(json.dumps(registry), encoding="utf-8")
            font, localization = self._configs(root)
            identity = SimpleNamespace(
                paths=(), digest="localization", manifest=lambda **_: {}
            )
            template_calls = []
            export_calls = []
            rebuild_calls = []
            fallback = root / "curated-fallback.ttf"
            fallback.write_bytes(b"fallback")
            source_snapshot = SimpleNamespace(rows=("source-row",))
            exported_row = SimpleNamespace(
                relative_path="a.json",
                key="a",
                original="source",
                translation="译文",
                stage=1,
                context=None,
            )
            export_inputs = SimpleNamespace(
                output_snapshot=SimpleNamespace(
                    rows=(exported_row,), relative_paths=("a.json",), canonical_sha256="e" * 64
                ),
                input_snapshot=SimpleNamespace(rows=(), canonical_sha256="c" * 64),
                render_inventory_inputs="in-memory-inputs",
                review_only_rows=("current-review-proof",),
            )

            def write_reports(output, report):
                output.parent.mkdir(parents=True, exist_ok=True)
                output.with_suffix(".json").write_text(
                    json.dumps(report), encoding="utf-8"
                )
                output.with_suffix(".txt").write_text("report", encoding="utf-8")

            def compile_templates(
                template_snapshot,
                _registry,
                _source,
                output,
                *,
                registry_sha256=None,
                export_inputs=None,
            ):
                template_calls.append(
                    (template_snapshot, registry_sha256, export_inputs)
                )
                (output / "runtime-layouts.json").write_text("{}", encoding="utf-8")
                (output / "reports").mkdir()
                final_inventory = {"publication_status": "finalized", "schema": "test"}
                (output / "reports" / "render-inventory.json").write_text(
                    json.dumps(final_inventory), encoding="utf-8"
                )
                (output / "reports" / "render-inventory.txt").write_text(
                    "final inventory", encoding="utf-8"
                )
                (output / ".template-artifacts-result.json").write_text(
                    json.dumps(
                        {
                            "emitted_layouts": [],
                            "render_inventory": final_inventory,
                        }
                    ),
                    encoding="utf-8",
                )

            def build_export_inputs(*args, **kwargs):
                export_calls.append((args, kwargs))
                return export_inputs

            rebuilt_registry = {**registry, "rebuilt": True}

            def rebuild_registry(snapshot, source_root, prior_registry, **kwargs):
                rebuild_calls.append((snapshot, source_root, prior_registry, kwargs))
                return rebuilt_registry

            modules = SimpleNamespace(
                load_translation_snapshot=lambda *_args, **_kwargs: source_snapshot,
                build_template_export_inputs=build_export_inputs,
                rebuild_registry_v3_for_snapshot=rebuild_registry,
                load_story_documents=lambda source: {"s1": {"source": str(source)}},
                collect_translation_characters=lambda _translations: "汉",
                export_registry_document=lambda *_args: None,
                compile_template_artifacts=compile_templates,
                build_coverage_report=lambda _rows, _registry: {"valid": True},
                build_migration_report=lambda _export: {"schema": "migration"},
                build_translation_diff=lambda *_args: {"schema": "diff"},
                write_report_pair=write_reports,
            )

            with (
                patch.object(
                    build_graph,
                    "_translations",
                    return_value=(root / "translations", identity),
                ),
            ):
                result = build_graph._build(
                    root,
                    font,
                    localization,
                    modules,
                    {"font_build_config": "config", "profiles": "profiles"},
                    fallback_font=fallback,
                )

            self.assertEqual(result["status"], "ok")
            self.assertEqual(
                result["render_inventory"],
                {"publication_status": "finalized", "schema": "test"},
            )
            self.assertEqual(
                result["final_artifacts"]["render_inventory_report"],
                str(root / ".generated" / "localization" / "reports" / "render-inventory.json"),
            )
            self.assertEqual(
                export_calls,
                [
                    (
                        (root / "translations", root / "localization" / "source"),
                        {
                            "frozen_inventory": frozen_branch_inventory,
                            "story_documents": {"s1": {"source": str(root / "localization" / "source")}},
                        },
                    )
                ],
            )
            self.assertEqual(
                template_calls,
                [
                    (
                        export_inputs.output_snapshot,
                        hashlib.sha256(build_graph.canonical_json_bytes(rebuilt_registry)).hexdigest(),
                        export_inputs,
                    )
                ],
            )
            self.assertEqual(
                rebuild_calls,
                [
                    (
                        export_inputs.output_snapshot,
                        root / "localization" / "source",
                        registry,
                        {
                            "frozen_inventory": frozen_branch_inventory,
                            "story_documents": {"s1": {"source": str(root / "localization" / "source")}},
                            "review_only_rows": ("current-review-proof",),
                        },
                    )
                ],
            )
            self.assertTrue(
                (root / ".generated" / "localization" / "paratranz-registry.json").is_file()
            )
            self.assertEqual(
                json.loads((root / ".generated" / "localization" / "paratranz-registry.json").read_text(encoding="utf-8")),
                rebuilt_registry,
            )
            for name in ("migration", "diff", "render-inventory"):
                self.assertTrue(
                    (root / ".generated" / "localization" / "reports" / f"{name}.json").is_file()
                )
                self.assertTrue(
                    (root / ".generated" / "localization" / "reports" / f"{name}.txt").is_file()
                )
            self.assertTrue((root / ".generated" / "localization" / "coverage.json").is_file())
            self.assertTrue((root / ".generated" / "localization" / "coverage.txt").is_file())
            self.assertTrue((root / ".generated" / "localization" / "paratranz" / "a.json").is_file())
            self.assertEqual((root / ".generated/localization/characters.txt").read_text(encoding="utf-8"), "汉\n")
            self.assertFalse(result["incremental"]["charset"]["hit"])
            (root / ".generated" / "localization" / "paratranz-registry.json").unlink()
            (root / ".generated" / "localization" / "paratranz" / "a.json").unlink()
            (root / ".generated" / "localization" / "coverage.json").unlink()
            (root / ".generated" / "localization" / "coverage.txt").unlink()
            for name in ("migration", "diff"):
                (root / ".generated" / "localization" / "reports" / f"{name}.json").unlink()
                (root / ".generated" / "localization" / "reports" / f"{name}.txt").unlink()
            (root / ".generated" / "localization" / "reports" / "render-inventory.json").unlink()
            (root / ".generated" / "localization" / "reports" / "render-inventory.txt").unlink()
            (root / ".generated" / "localization" / ".template-artifacts-result.json").unlink()

            with (
                patch.object(
                    build_graph,
                    "_translations",
                    return_value=(root / "translations", identity),
                ),
            ):
                cached = build_graph._build(
                    root,
                    font,
                    localization,
                    modules,
                    {"font_build_config": "config", "profiles": "profiles"},
                    fallback_font=fallback,
                )

            self.assertTrue(cached["incremental"]["charset"]["hit"])
            self.assertTrue(cached["incremental"]["template_artifacts"]["hit"])
            self.assertEqual(cached["render_inventory"], result["render_inventory"])
            self.assertEqual(len(template_calls), 1)
            self.assertTrue(
                (root / ".generated" / "localization" / "reports" / "render-inventory.json").is_file()
            )
            self.assertTrue(
                (root / ".generated" / "localization" / "reports" / "render-inventory.txt").is_file()
            )
            self.assertTrue(
                (root / ".generated" / "localization" / ".template-artifacts-result.json").is_file()
            )
            self.assertTrue((root / ".generated" / "localization" / "paratranz-registry.json").is_file())
            self.assertTrue((root / ".generated" / "localization" / "paratranz" / "a.json").is_file())
            self.assertTrue((root / ".generated" / "localization" / "coverage.json").is_file())
            self.assertTrue((root / ".generated" / "localization" / "coverage.txt").is_file())
            for name in ("migration", "diff"):
                self.assertTrue((root / ".generated" / "localization" / "reports" / f"{name}.json").is_file())
                self.assertTrue((root / ".generated" / "localization" / "reports" / f"{name}.txt").is_file())
            self.assertEqual(
                json.loads(
                    (root / ".generated" / "localization" / ".template-artifacts-result.json").read_text(
                        encoding="utf-8"
                    )
                ),
                {
                    "emitted_layouts": [],
                    "render_inventory": {"publication_status": "finalized", "schema": "test"},
                },
            )

    def test_v3_build_rejects_documents_with_the_same_locale_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._project(root)
            (root / "localization" / "source").mkdir(parents=True)
            registry = {
                "schema": "sorcery-localization-import-manifest/v3",
                "translation_paths": [],
                "containers": [{"id": "shared", "source_obb": "shared.obb", "source_tree": "shared"}],
                "documents": [
                    {"id": "one", "container": "shared", "adapter": "json", "relative_path": "same.json"},
                    {"id": "two", "container": "shared", "adapter": "json", "relative_path": "same.json"},
                ],
                "entries": [],
                "template_owned": [],
                "shadowed_entries": [],
            }
            (root / "registry.json").write_text(json.dumps(registry), encoding="utf-8")
            font, localization = self._configs(root)
            identity = SimpleNamespace(paths=(), digest="localization", manifest=lambda **_: {})
            modules = SimpleNamespace(
                load_translation_snapshot=lambda *_args, **_kwargs: SimpleNamespace(
                    rows=(), canonical_sha256="d" * 64
                ),
                collect_translation_characters=lambda _translations: "",
                export_registry_document=lambda *_args: None,
                compile_template_artifacts=lambda *_args, **_kwargs: None,
            )

            with patch.object(build_graph, "_translations", return_value=(root / "translations", identity)):
                with self.assertRaisesRegex(ValueError, "same locale output"):
                    build_graph._build(root, font, localization, modules, {})

    def _project(self, root: Path) -> None:
        (root / "config").mkdir()
        (root / "config" / "font-build.toml").write_text("font", encoding="utf-8")
        (root / "config" / "localization-build.toml").write_text("locale", encoding="utf-8")
        (root / "profiles").mkdir()
        (root / "translations").mkdir()
        (root / "source").mkdir()
        (root / "registry.json").write_text("{}", encoding="utf-8")

    def _modules(self, calls: list[tuple[str, object]]) -> SimpleNamespace:
        def coverage(rows, manifest):
            calls.append(("coverage", (rows, manifest)))
            return {"valid": True}

        return SimpleNamespace(
            load_manifest=lambda registry: calls.append(("registry", registry)) or {"manifest": True},
            validate_manifest=lambda manifest, translations, source, obb: calls.append(("registry-validate", manifest)),
            load_translation_rows=lambda translations: ["row"],
            build_coverage_report=coverage,
            collect_translation_characters=lambda translations: "汉",
        )

    def _configs(self, root: Path) -> tuple[object, object]:
        return (
            SimpleNamespace(
                profile_root=Path("profiles"),
                release_profiles=("One", "Two"),
                output_dir=Path(".generated/fonts"),
            ),
            SimpleNamespace(
                paratranz_root=Path("translations"),
                registry_path=Path("registry.json"),
                output_dir=Path(".generated/localization"),
            ),
        )

    def test_doctor_dispatches_read_only_checks(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._project(root)
            calls: list[tuple[str, object]] = []
            font, localization = self._configs(root)
            with (
                patch("packages.packager.build_vector_fonts.build_vector_fonts") as vector,
                patch.object(build_graph, "_load_modules", return_value=self._modules(calls)),
                patch.object(build_graph, "load_font_build_config", return_value=font),
                patch.object(build_graph, "load_localization_build_config", return_value=localization),
                patch.object(build_graph, "_translations", return_value=(root / "translations", SimpleNamespace())),
            ):
                def check_vectors(_config, profile_root, output, obb, characters):
                    self.assertEqual(profile_root, root / "profiles")
                    self.assertEqual(obb, root.parent / "common.obb")
                    self.assertEqual(characters.read_text(encoding="utf-8"), "汉\n")
                    self.assertEqual(output.parent, characters.parent)
                    calls.append(("vector-fonts", output.parent))
                    return {"mods/fonts/vector/font-profiles.json": output / "font-profiles.json"}

                vector.side_effect = check_vectors
                result = build_graph.doctor(root)
            self.assertFalse(calls[-1][1].exists())

        self.assertEqual(result["status"], "ok")
        self.assertEqual(
            [name for name, _ in calls],
            ["registry", "registry-validate", "coverage", "vector-fonts"],
        )
        self.assertEqual(result["profiles"], ["One", "Two"])
        self.assertEqual(result["fonts"]["assets"], ["mods/fonts/vector/font-profiles.json"])

    def test_doctor_rejects_invalid_coverage_before_font_checks(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._project(root)
            calls: list[tuple[str, object]] = []
            modules = self._modules(calls)
            modules.build_coverage_report = lambda rows, manifest: {"valid": False}
            font, localization = self._configs(root)
            with (
                patch("packages.packager.build_vector_fonts.build_vector_fonts") as vector,
                patch.object(build_graph, "_load_modules", return_value=modules),
                patch.object(build_graph, "load_font_build_config", return_value=font),
                patch.object(build_graph, "load_localization_build_config", return_value=localization),
                patch.object(build_graph, "_translations", return_value=(root / "translations", SimpleNamespace())),
            ):
                with self.assertRaisesRegex(ValueError, "coverage report is invalid"):
                    build_graph.doctor(root)

        vector.assert_not_called()

    def test_doctor_surfaces_vector_coverage_failure(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._project(root)
            calls: list[tuple[str, object]] = []
            modules = self._modules(calls)
            font, localization = self._configs(root)
            with (
                patch("packages.packager.build_vector_fonts.build_vector_fonts") as vector,
                patch.object(build_graph, "_load_modules", return_value=modules),
                patch.object(build_graph, "load_font_build_config", return_value=font),
                patch.object(build_graph, "load_localization_build_config", return_value=localization),
                patch.object(build_graph, "_translations", return_value=(root / "translations", SimpleNamespace())),
            ):
                vector.side_effect = ValueError("One: vector fonts lack U+6C49")
                with self.assertRaisesRegex(ValueError, "vector fonts lack U\\+6C49"):
                    build_graph.doctor(root)

    def test_invalid_registry_keeps_published_outputs(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._project(root)
            final_fonts = root / ".generated" / "fonts"
            final_locale = root / ".generated" / "localization"
            final_fonts.mkdir(parents=True)
            final_locale.mkdir(parents=True)
            (final_fonts / "old.txt").write_text("fonts", encoding="utf-8")
            (final_locale / "old.txt").write_text("locale", encoding="utf-8")
            font, localization = self._configs(root)
            with self.assertRaisesRegex(ValueError, "expected a v3 localization registry"):
                build_graph._build(root, font, localization, SimpleNamespace(), {})

            self.assertEqual((final_fonts / "old.txt").read_text(encoding="utf-8"), "fonts")
            self.assertEqual((final_locale / "old.txt").read_text(encoding="utf-8"), "locale")

    def test_snapshot_records_the_selected_fallback_font(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._project(root)
            (root / "localization" / "source").mkdir(parents=True)
            font, localization = self._configs(root)
            fallback = root / "curated-fallback.ttf"
            fallback.write_bytes(b"fallback")
            identity = SimpleNamespace(manifest=lambda **_: {"digest": "test"})
            with patch.object(
                build_graph,
                "_translations",
                return_value=(root / "translations", identity),
            ):
                snapshot = build_graph._snapshot(root, localization, fallback)
            self.assertEqual(snapshot["fallback_font"], hashlib.sha256(b"fallback").hexdigest())

    def test_package_does_not_replace_old_output_when_verifier_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "project"
            root.mkdir()
            self._project(root)
            output = root.parent / "release"
            output.mkdir()
            (output / "old.txt").write_text("old", encoding="utf-8")
            tool = root / "fallback.ttf"
            tool.touch()
            font, localization = self._configs(root)

            with (
                patch.object(release_package, "_layout", return_value=(root, font, localization, SimpleNamespace())),
                patch.object(release_package, "_snapshot", return_value={}),
                patch.object(release_package, "_game_root", return_value=root.parent),
                patch.object(release_package, "_build", return_value={}) as build,
                patch.object(release_package, "_translations", return_value=(root / "translations", SimpleNamespace())),
                patch("packages.packager.build_vector_fonts.build_vector_fonts",
                      return_value={"mods/fonts/vector/font-profiles.json": root / "font-profiles.json"}) as vector,
                patch.object(release_verify, "stage_release", side_effect=ValueError("verifier failed")),
            ):
                with self.assertRaisesRegex(ValueError, "verifier failed"):
                    release_package.package(root, output, fallback_font=tool)

            self.assertEqual((output / "old.txt").read_text(encoding="utf-8"), "old")
            self.assertTrue(build.call_args.kwargs["release_package"])
            self.assertEqual(vector.call_args.args, (
                root / build_graph._FONT_CONFIG, root / "profiles", root / ".generated/fonts",
                root.parent / "common.obb", root / build_graph._RELEASE_LOCALIZATION / "characters.txt",
            ))
            self.assertEqual(vector.call_args.kwargs, {"fallback_font": tool})

    def test_player_and_locale_update_archive_contracts(self) -> None:
        from packages.packager.incremental_tasks import LocalizationIdentity
        from packages.packager.locale_pak import build_locale_pak
        from packages.packager.release_lock import verify_external_attestation, verify_release_lock

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            fonts = root / "fonts"
            native = root / "native"
            overlay = build_locale_pak({"common/game.json": b"{}"}, all_raw=True)
            local_files = {"localization/install.manifest": b"baseline\r\n", "localization/locale.sfhpak": overlay}
            fixture = {
                "README.zh-CN.md": b"readme",
                "config/SorceryFontHook.release.ini": b"defaults",
                "fonts/vector/font-profiles.json": json.dumps({
                    "profiles": {"One": {"source": "file:One.ttf"}}, "fallbacks": [],
                }).encode(),
                "fonts/vector/One.ttf": b"vector font",
                "fonts/vector/LICENSE.txt": b"font license",
                "native/SorceryFontHook.dll": b"hook",
                "native/SorceryFontHookLauncher.exe": b"install",
                "native/SorceryFontHookUninstaller.exe": b"uninstall",
                "native/version.dll": b"proxy",
                "mods/textures/zh/title.png": b"texture",
            }
            for relative, data in fixture.items():
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
            identity = LocalizationIdentity(root, ("game.json",), "1" * 64)
            vector_fonts = {f"mods/fonts/vector/{name}": fonts / "vector" / name
                            for name in ("font-profiles.json", "One.ttf")}
            expected = {f"SorceryFontHook/{path}" for path in local_files} | {
                "Install SorceryFontHook.exe", "Uninstall SorceryFontHook.exe",
                "SorceryFontHook/SorceryFontHook.dll",
                "SorceryFontHook/defaults/mods/SorceryFontHook.ini",
                "SorceryFontHook/mods/textures/zh/title.png",
                *(f"SorceryFontHook/{name}" for name in vector_fonts),
            }
            for ci_evidence in (False, True):
                with self.subTest(ci_evidence=ci_evidence):
                    staged = root / str(ci_evidence)
                    staged.mkdir()
                    with (
                        patch.object(release_verify, "build_native", return_value=native),
                        patch.object(release_verify, "_release_overlay", return_value=(local_files, {})),
                        patch.object(release_verify, "_visual_studio_tool", return_value="dumpbin"),
                        patch.object(release_verify, "_verify_native") as verify_native,
                        patch.dict(os.environ, {"GITHUB_REF_NAME": "v2"}),
                    ):
                        report = release_verify.stage_release(
                            root, root, staged, root, identity,
                            vector_fonts=vector_fonts, ci_evidence=ci_evidence,
                        )
                    self.assertEqual(set(report["archives"]), {
                        release_verify.PLAYER_ARCHIVE, release_verify.UPDATE_ARCHIVE,
                        release_verify.STEAMDECK_ARCHIVE,
                    })
                    self.assertTrue(all(item["within_target"] for item in report["archives"].values()))
                    self.assertEqual(verify_native.call_args.args[0].name, "version.dll")
                    self.assertEqual(verify_native.call_args.args[2], {"kernel32.dll"})
                    archive = staged / release_verify.PLAYER_ARCHIVE
                    attestation = staged / release_verify.ATTESTATION
                    evidence = {f"SorceryFontHook/{name}" for name in release_verify.CI_FILES}
                    with zipfile.ZipFile(archive) as player:
                        self.assertEqual(set(player.namelist()), expected | (evidence if ci_evidence else set()))
                        for path, data in local_files.items():
                            self.assertEqual(player.read(f"SorceryFontHook/{path}"), data)
                        self.assertEqual(player.getinfo("SorceryFontHook/localization/locale.sfhpak").compress_type,
                                         zipfile.ZIP_DEFLATED)
                        with zipfile.ZipFile(staged / release_verify.STEAMDECK_ARCHIVE) as deck:
                            self.assertEqual(set(deck.namelist()), expected - {
                                release_verify.INSTALLER, release_verify.UNINSTALLER,
                            } | {"version.dll"})
                            self.assertEqual(deck.read("version.dll"), b"proxy")
                            for name in expected - {release_verify.INSTALLER, release_verify.UNINSTALLER}:
                                self.assertEqual(deck.read(name), player.read(name))
                    self.assertFalse((staged / "SorceryFontHook/install.state").exists())
                    self.assertEqual(attestation.is_file(), ci_evidence)
                    if ci_evidence:
                        package = staged / "SorceryFontHook"
                        lock = package / "release.lock.json"
                        verify_release_lock(lock, package)
                        verify_external_attestation(archive, lock, attestation)

            release_verify._write_locale_update(root, {"localization/locale.sfhpak": overlay}, "v2")
            with zipfile.ZipFile(root / release_verify.UPDATE_ARCHIVE) as update:
                self.assertEqual(set(update.namelist()), {"update.manifest.json", "localization/locale.sfhpak"})
                manifest = json.loads(update.read("update.manifest.json"))
                self.assertEqual(manifest["version"], "v2")
                self.assertEqual(manifest["file_count"], 1)
                self.assertEqual(manifest["paths"], ["localization/locale.sfhpak"])
                self.assertEqual(update.read("localization/locale.sfhpak"), overlay)
                self.assertEqual(update.getinfo("localization/locale.sfhpak").compress_type, zipfile.ZIP_DEFLATED)

    def test_version_proxy_native_contract(self) -> None:
        headers = "File Type: DLL\n 14C machine (x86)\n 10B magic # (PE32)\n"
        with tempfile.TemporaryDirectory() as temporary:
            proxy = Path(temporary) / "version.dll"
            proxy.write_bytes(b"proxy")
            self.assertEqual(release_verify._NATIVE_FILES[proxy.name], {"kernel32.dll"})
            for output, error in (
                ([headers, " KERNEL32.dll\n"], None),
                ([headers.replace("14C machine (x86)", "8664 machine (x64)")], "x86 PE32"),
                ([headers.replace("10B magic # (PE32)", "20B magic # (PE32+)")], "x86 PE32"),
                ([headers.replace("File Type: DLL", "File Type: EXECUTABLE IMAGE")], "x86 PE32"),
                ([headers, " KERNEL32.dll\n USER32.dll\n"], "unexpected dependencies"),
                ([headers, ""], "unexpected dependencies"),
            ):
                with self.subTest(output=output), patch.object(
                    release_verify.subprocess, "check_output", side_effect=output,
                ):
                    if error:
                        with self.assertRaisesRegex(ValueError, error):
                            release_verify._verify_native(proxy, "dumpbin", {"kernel32.dll"})
                    else:
                        release_verify._verify_native(proxy, "dumpbin", {"kernel32.dll"})
            proxy.write_bytes(b"0" * (32 * 1024))
            with patch.object(release_verify.subprocess, "check_output", side_effect=[headers, " KERNEL32.dll\n"]):
                release_verify._verify_native(proxy, "dumpbin", {"kernel32.dll"})
            proxy.write_bytes(b"0" * (32 * 1024 + 1))
            with self.assertRaisesRegex(ValueError, "32 KiB"):
                release_verify._verify_native(proxy, "dumpbin", {"kernel32.dll"})

    def test_release_archive_size_limits(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            archive = Path(temporary) / "release.zip"
            for name, (target, limit) in release_verify._ARCHIVE_SIZES.items():
                with self.subTest(archive=name):
                    for size in (target, limit, limit + 1):
                        with archive.open("wb") as output:
                            output.truncate(size)
                        if size > limit:
                            with self.assertRaisesRegex(ValueError, "exceeds"):
                                release_verify._verify_archive_size(archive, name)
                        else:
                            report = release_verify._verify_archive_size(archive, name)
                            self.assertEqual(report["size_bytes"], size)
                            self.assertEqual(report["within_target"], size <= target)

    def test_locale_update_registry_digest_matches_canonical_json(self) -> None:

        registry = {
            "schema": "sorcery-localization-import-manifest/v3",
            "entries": [{"original": "旅人\n", "key": str(index)} for index in range(2050)],
            "counts": {"review_only": 0, "entries": 2050},
            "review_only_entries": [],
        }
        self.assertEqual(
            build_graph._canonical_registry_sha256(registry),
            hashlib.sha256(build_graph.canonical_json_bytes(registry)).hexdigest(),
        )

    def test_package_locale_update_compiles_without_font_or_native_tools(self) -> None:
        from packages.packager.apply import pack_obb
        from packages.packager.build_obb_install_payload import export_game_metadata
        from packages.packager.locale_pak import read_locale_pak
        from packages.packager.registry_v3 import build_registry_v3
        from packages.packager.story_routes import AUTHORITATIVE_TRANSLATION_PATHS

        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary).resolve()
            game = work / "job"
            root = game / "checkout"
            inputs = work / "inputs"
            original = inputs / "latest/game"
            original.mkdir(parents=True)
            source = work / "source"
            config = root / "config"
            templates = root / "utf8/模版句"
            config.mkdir(parents=True)
            (config / "localization-build.toml").write_text(
                'schema_version = 1\n[localization_build]\nparatranz_root = "utf8"\n'
                'registry_path = "config/paratranz-registry.json"\noutput_dir = ".generated/localization"\n',
                encoding="utf-8",
            )
            source_document = source / "common/spellBook.json"
            source_document.parent.mkdir(parents=True)
            source_document.write_text('{"pages":[{"name":"preface","bodyText":"Hello"}]}', encoding="utf-8")
            for name in ("Sorcery!.exe", "zlib1.dll"):
                (original / name).write_bytes(b"fixture")
            pack_obb(source_document.parent, {"extracted_files": [{
                "name": source_document.name, "original_name": source_document.name, "is_compressed": True,
            }]}, original / "common.obb")
            for route in AUTHORITATIVE_TRANSLATION_PATHS:
                path = templates / route
                path.parent.mkdir(parents=True, exist_ok=True)
                rows = ([{"key": "preface", "original": "Hello", "translation": "你好", "stage": 5}]
                        if route == "common/spellbook.csv.json" else [])
                path.write_text(json.dumps(rows), encoding="utf-8")
            registry = build_registry_v3(templates, source, original)
            game_metadata = root / "game-metadata.json"
            game_metadata.write_text(json.dumps(export_game_metadata(original, ("common/spellBook.json",))), encoding="utf-8")
            (config / "paratranz-registry.json").write_text(json.dumps(registry), encoding="utf-8")
            repo = Path(__file__).resolve().parents[1]
            env = {**os.environ, "PYTHONPATH": str(repo), "SFH_RELEASE_INPUTS": str(inputs)}
            env.pop("SFH_LOCALE_INPUTS_TAG", None)
            prepared = subprocess.run([
                sys.executable, "-B", "-S", "-m", "packages.packager.release_ci", "prepare-locale",
            ], cwd=root, env=env, capture_output=True, encoding="utf-8", errors="replace")
            self.assertEqual(prepared.returncode, 0, prepared.stderr)
            self.assertEqual({path.name for path in game.iterdir()}, {
                "checkout", "Sorcery!.exe", "zlib1.dll", "common.obb",
            })
            self.assertEqual((root / "localization/source/common/spellBook.json").read_bytes(),
                             source_document.read_bytes())
            (templates / "common/native_ui.json").write_text(json.dumps([
                {"key": "ui.exact.test", "original": "Cancel", "translation": "取消", "stage": 5},
            ]), encoding="utf-8")
            texture = root / "mods/textures/zh/title.png"
            texture.parent.mkdir(parents=True)
            texture.write_bytes(b"texture fixture")
            meta = {
                "paratranz_project_id": 14173,
                "paratranz_fingerprint": "a" * 64,
                "paratranz_updated_at": "2026-12-06T14:32:10Z",
                "progress": {"total": 4, "translated": 3, "reviewed": 2, "percent": 75.0},
            }
            status = game / "status.json"
            status.write_text(json.dumps(meta), encoding="utf-8")
            output = game / "release"
            command = [
                sys.executable, "-B", "-S", "-m", "packages.packager.sorcery_build", "package-locale-update",
                "--project-root", str(root), "--output-dir", str(output), "--version", "locale-test",
                "--game-metadata", str(game_metadata),
            ]
            completed = subprocess.run([
                *command,
                "--paratranz-status-json", str(status), "--archive-base-url", "https://example.invalid/locale/",
                "--no-cache",
            ], cwd=repo, capture_output=True, encoding="utf-8", errors="replace")
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertEqual(json.loads(completed.stdout)["status"], "ok")
            self.assertEqual({path.name for path in output.iterdir()}, {
                release_verify.UPDATE_ARCHIVE, release_verify.LOCALE_FEED,
            })
            archive = output / release_verify.UPDATE_ARCHIVE
            feed = json.loads((output / release_verify.LOCALE_FEED).read_bytes())
            self.assertEqual(feed["schema"], "sorcery-locale-update-feed/v1")
            self.assertEqual(feed["version"], "locale-test")
            self.assertEqual({key: feed[key] for key in meta}, meta)
            self.assertEqual(feed["archive"], {
                "filename": archive.name,
                "url": f"https://example.invalid/locale/{archive.name}",
                "size": archive.stat().st_size,
                "sha256": hashlib.sha256(archive.read_bytes()).hexdigest().upper(),
            })
            member = "localization/locale.sfhpak"
            with zipfile.ZipFile(archive) as update:
                manifest = json.loads(update.read("update.manifest.json"))
                self.assertEqual(manifest["paratranz_fingerprint"], meta["paratranz_fingerprint"])
                self.assertEqual(manifest["paths"], [member, "localization/textures/title.png"])
                self.assertEqual(set(update.namelist()), {"update.manifest.json", *manifest["paths"]})
                pak = update.read(member)
                count = struct.unpack_from("<I", pak, 8)[0]
                self.assertEqual({struct.unpack_from("<I", pak, 16 + i * 24 + 20)[0]
                                  for i in range(count)}, {0})
                self.assertEqual(update.getinfo(member).compress_type, zipfile.ZIP_DEFLATED)
                self.assertEqual(update.read("localization/textures/title.png"), texture.read_bytes())
                members = read_locale_pak(pak)
                self.assertEqual(json.loads(members["common/spellBook.json"])["pages"][0]["bodyText"], "你好")
                self.assertEqual(json.loads(members["ui-strings.json"])["exact"], {"Cancel": "取消"})
                self.assertIn("取", members["font-coverage.txt"].decode("utf-8"))
                self.assertIn("runtime-layouts.rlb", members)

            pak_output = game / "pak-release"
            pak_command = [str(pak_output) if arg == str(output) else arg for arg in command]
            completed = subprocess.run([*pak_command, "--locale-pak"], cwd=repo, capture_output=True,
                                       encoding="utf-8", errors="replace")
            self.assertEqual(completed.returncode, 0, completed.stderr)
            with zipfile.ZipFile(pak_output / release_verify.UPDATE_ARCHIVE) as update:
                self.assertEqual(update.read(member), pak)

            graph, = (root / ".generated/cache/localization-toolchain/source-graph").rglob("source-graph.bin")
            graph_stamp = graph.stat().st_mtime_ns
            translation = templates / "common/spellbook.csv.json"
            translation.write_text(json.dumps([
                {"key": "preface", "original": "Hello", "translation": "新译文", "stage": 5},
            ]), encoding="utf-8")
            completed = subprocess.run(command, cwd=repo,
                                       capture_output=True, encoding="utf-8", errors="replace")
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertEqual(graph.stat().st_mtime_ns, graph_stamp)
            feed = json.loads((output / release_verify.LOCALE_FEED).read_bytes())
            self.assertEqual(feed["version"], "locale-test")
            self.assertEqual({key: feed[key] for key in meta}, dict.fromkeys(meta))
            self.assertEqual(feed["archive"]["sha256"], hashlib.sha256(archive.read_bytes()).hexdigest().upper())
            with zipfile.ZipFile(archive) as update:
                manifest = json.loads(update.read("update.manifest.json"))
                self.assertNotIn("paratranz_fingerprint", manifest)
                self.assertNotIn("paratranz_updated_at", manifest)
                self.assertEqual(json.loads(read_locale_pak(update.read(member))["common/spellBook.json"])["pages"][0]["bodyText"], "新译文")

            for text in ("甲", "乙"):
                timestamp = translation.stat()
                translation.write_text(json.dumps([
                    {"key": "preface", "original": "Hello", "translation": text, "stage": 5},
                ]), encoding="utf-8")
                os.utime(translation, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
                completed = subprocess.run([*command, "--no-cache"], cwd=repo,
                                           capture_output=True, encoding="utf-8", errors="replace")
                self.assertEqual(completed.returncode, 0, completed.stderr)
                with zipfile.ZipFile(archive) as update:
                    rendered = read_locale_pak(update.read(member))["common/spellBook.json"]
                    self.assertEqual(json.loads(rendered)["pages"][0]["bodyText"], text)
                self.assertEqual(graph.stat().st_mtime_ns, graph_stamp)

            old_archive = archive.read_bytes()
            game_metadata.write_text("{}", encoding="utf-8")
            completed = subprocess.run(command, cwd=repo, capture_output=True, encoding="utf-8", errors="replace")
            self.assertEqual(completed.returncode, 2)
            self.assertIn("metadata", completed.stderr)
            self.assertEqual(archive.read_bytes(), old_archive)

    def test_package_locale_update_tolerates_gradual_map_and_row_sync(self) -> None:
        from textwrap import dedent

        from packages.packager.locale_pak import read_locale_pak
        from packages.packager.registry_v3 import build_registry_v3
        from packages.packager.story_routes import AUTHORITATIVE_TRANSLATION_PATHS

        repo = Path(__file__).resolve().parents[1]
        workflow = (repo / ".github/workflows/sync-locale-update.yml").read_text(encoding="utf-8")
        pull_step = workflow.split("            --output-dir .generated/paratranz-pull\n", 1)[1]
        script = dedent(pull_step.split("<<'PY'\n", 1)[1].split("\n          PY\n", 1)[0])
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            config = root / "config"
            templates = root / "utf8/模版句"
            pull = root / ".generated/paratranz-pull"
            incoming = pull / "模版句"
            source = root / "localization/source"
            obbs = root / "original"
            output = root / "release"

            def write(path, value):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")

            spell_route = "common/spellbook.csv.json"
            map_routes = ("Sorcery1/map.csv.json", "Sorcery2/map.csv.json")
            existing = dict(key="preface", original="Hello", translation="本地旧译", stage=5)
            new = dict(key="ending", original="Goodbye", translation="", stage=0, context="本地新行")
            online = dict(existing, translation="线上译文")
            map_row = dict(key="/locations/Briar/descriptiveName", original="Gardens", translation="", stage=0)
            map_content = {"locations": {"Briar": {"descriptiveName": "Gardens"}}}
            maps = [source / f"s{part}_stub/map.json" for part in (1, 2)]
            write(source / "common/spellBook.json", {"pages": [
                {"name": "preface", "bodyText": "Hello"}, {"name": "ending", "description": "Goodbye"},
            ]})
            for path in maps:
                write(path, map_content)
            for route in AUTHORITATIVE_TRANSLATION_PATHS:
                rows = [existing, new] if route == spell_route else [map_row] if route in map_routes else []
                write(templates / route, rows)
                if route not in map_routes:
                    write(incoming / route, [online] if route == spell_route else [])
            obbs.mkdir()
            for name in ("common.obb", "s1_stub.obb", "s2_stub.obb"):
                (obbs / name).write_bytes(b"fixture")
            write(config / "paratranz-registry.json", build_registry_v3(templates, source, obbs))
            write(templates / "common/native_ui.json", [])
            write(incoming / "common/native_ui.json", [])
            (config / "localization-build.toml").write_text(
                'schema_version = 1\n[localization_build]\nparatranz_root = "utf8"\n'
                'registry_path = "config/paratranz-registry.json"\noutput_dir = ".generated/localization"\n',
                encoding="utf-8",
            )
            for path in maps:
                path.unlink()

            def run(*args):
                return subprocess.run(
                    [sys.executable, "-B", "-S", *args], cwd=root,
                    env={**os.environ, "PYTHONPATH": str(repo), "PYTHONUTF8": "1"},
                    capture_output=True, encoding="utf-8", errors="replace",
                )

            unexpected = incoming / "unexpected.json"
            write(unexpected, [])
            failed = run("-c", script)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn("unexpected.json", failed.stderr)
            self.assertEqual(json.loads((templates / spell_route).read_bytes()), [existing, new])
            unexpected.unlink()
            (templates / map_routes[1]).unlink()
            failed = run("-c", script)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn(map_routes[1], failed.stderr)
            write(templates / map_routes[1], [map_row])

            synchronized = run("-c", script)
            self.assertEqual(synchronized.returncode, 0, synchronized.stderr)
            previous = pull / ".previous"
            for route in map_routes:
                self.assertIn(route, synchronized.stdout)
                self.assertEqual((templates / route).read_bytes(), (previous / route).read_bytes())
            self.assertEqual(json.loads((previous / spell_route).read_bytes()), [existing, new])
            self.assertEqual(json.loads((templates / spell_route).read_bytes()), [online])

            command = (
                "-m", "packages.packager.sorcery_build", "package-locale-update", "--locale-pak",
                "--project-root", str(root), "--output-dir", str(output),
                "--template-context-root", str(previous),
            )

            def members():
                with zipfile.ZipFile(output / release_verify.UPDATE_ARCHIVE) as update:
                    return read_locale_pak(update.read("localization/locale.sfhpak"))

            completed = run(*command)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("Skipping untranslated map with missing source", completed.stderr)
            first = members()
            self.assertNotIn("s1_stub/map.json", first)
            self.assertNotIn("s2_stub/map.json", first)
            pages = json.loads(first["common/spellBook.json"])["pages"]
            self.assertEqual((pages[0]["bodyText"], pages[1]["description"]), ("线上译文", "Goodbye"))
            cache = root / ".generated/cache/localization-toolchain/source-graph"
            graph, = cache.rglob("source-graph.bin")
            stamp = graph.stat().st_mtime_ns
            warm = run(*command)
            self.assertEqual(warm.returncode, 0, warm.stderr)
            self.assertEqual(graph.stat().st_mtime_ns, stamp)
            self.assertEqual(members(), first)

            write(templates / spell_route, [online, dict(new, translation="再见", stage=3)])
            published = run(*command)
            self.assertEqual(published.returncode, 0, published.stderr)
            self.assertEqual(graph.stat().st_mtime_ns, stamp)
            updated = members()
            pages = json.loads(updated["common/spellBook.json"])["pages"]
            self.assertEqual((pages[0]["bodyText"], pages[1]["description"]), ("线上译文", "再见"))

            translated_map = dict(map_row, translation="荆棘花园", stage=3)
            write(templates / map_routes[0], [translated_map])
            failed = run(*command)
            self.assertEqual(failed.returncode, 2)
            self.assertIn("localized map source is missing", failed.stderr)
            self.assertIn(str(maps[0]), failed.stderr)
            self.assertEqual(members(), updated)
            self.assertEqual(graph.stat().st_mtime_ns, stamp)

            write(maps[0], map_content)
            arrived = run(*command)
            self.assertEqual(arrived.returncode, 0, arrived.stderr)
            final = members()
            self.assertEqual(json.loads(final["s1_stub/map.json"]),
                             {"locations": {"Briar": {"descriptiveName": "荆棘花园"}}})
            self.assertNotIn("s2_stub/map.json", final)
            self.assertEqual(len(list(cache.rglob("source-graph.bin"))), 2)

    def test_package_locale_update_validates_paratranz_status_shape(self) -> None:
        from packages.packager.locale_update_package import _read_paratranz_status

        status = {
            "paratranz_project_id": 14173,
            "paratranz_fingerprint": "a1" * 32,
            "paratranz_updated_at": None,
            "progress": {"total": 0, "translated": 0, "reviewed": 0, "disputed": 0, "percent": 0.0},
            "changed": True,
        }
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "status.json"
            path.write_text(json.dumps(status), encoding="utf-8")
            self.assertEqual(_read_paratranz_status(path), status)
            with_hidden = {**status, "progress": dict(status["progress"], total=3, hidden=3, percent=100.0)}
            path.write_text(json.dumps(with_hidden), encoding="utf-8")
            self.assertEqual(_read_paratranz_status(path), with_hidden)
            for field, value in (
                ("paratranz_project_id", True),
                ("paratranz_fingerprint", "z" * 64),
                ("paratranz_updated_at", "2026-12-06T14:32:10"),
                ("paratranz_updated_at", "invalid"),
                ("progress", None),
                ("progress", {**status["progress"], "reviewed": 2}),
                ("progress", {**status["progress"], "hidden": 1}),
                ("progress", {**status["progress"], "hidden": True}),
                ("progress", {**status["progress"], "hidden": -1}),
                ("progress", {**status["progress"], "percent": 120}),
            ):
                with self.subTest(field=field, value=value):
                    path.write_text(json.dumps({**status, field: value}), encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, field):
                        _read_paratranz_status(path)

    def test_package_copies_final_template_receipt_and_render_inventory_artifacts(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "project"
            root.mkdir()
            self._project(root)
            output = root.parent / "release"
            tool = root / "fallback.ttf"
            tool.touch()
            artifacts = root / "final-artifacts"
            artifacts.mkdir()
            receipt = artifacts / "receipt.json"
            report = artifacts / "render-inventory.json"
            text_report = artifacts / "render-inventory.txt"
            coverage = artifacts / "coverage.json"
            coverage_text = artifacts / "coverage.txt"
            migration = artifacts / "migration.json"
            migration_text = artifacts / "migration.txt"
            diff = artifacts / "diff.json"
            diff_text = artifacts / "diff.txt"
            receipt.write_text('{"emitted_layouts":[]}', encoding="utf-8")
            report.write_text('{"schema":"test"}', encoding="utf-8")
            text_report.write_text("render inventory", encoding="utf-8")
            coverage.write_text('{"valid":true}', encoding="utf-8")
            coverage_text.write_text("coverage", encoding="utf-8")
            migration.write_text('{"schema":"migration"}', encoding="utf-8")
            migration_text.write_text("migration", encoding="utf-8")
            diff.write_text('{"schema":"diff"}', encoding="utf-8")
            diff_text.write_text("diff", encoding="utf-8")
            built = {
                "status": "ok",
                "render_inventory": {"schema": "test"},
                "final_artifacts": {
                    "template_artifacts_receipt": str(receipt),
                    "render_inventory_report": str(report),
                    "render_inventory_text_report": str(text_report),
                },
                "developer_artifacts": {
                    "formal_registry": str(artifacts),
                    "formal_translations": str(artifacts),
                    "coverage_report": str(coverage),
                    "coverage_text_report": str(coverage_text),
                    "migration_report": str(migration),
                    "migration_text_report": str(migration_text),
                    "diff_report": str(diff),
                    "diff_text_report": str(diff_text),
                },
            }
            font, localization = self._configs(root)

            with (
                patch.object(release_package, "_layout", return_value=(root, font, localization, SimpleNamespace())),
                patch.object(release_package, "_snapshot", return_value={"id": "same-inputs"}),
                patch.object(release_package, "_game_root", return_value=root.parent),
                patch.object(release_package, "_build", return_value=built),
                patch.object(release_package, "_translations", return_value=(root / "translations", SimpleNamespace())),
                patch("packages.packager.build_vector_fonts.build_vector_fonts",
                      return_value={"mods/fonts/vector/font-profiles.json": root / "font-profiles.json"}),
                patch.object(release_verify, "stage_release", return_value={}) as verifier,
            ):
                result = release_package.package(root, output, fallback_font=tool)

            verifier.assert_called_once()
            self.assertEqual(result["steamdeck"], str(output / release_verify.STEAMDECK_ARCHIVE))
            self.assertFalse(verifier.call_args.kwargs["ci_evidence"])
            self.assertFalse((output / "SorceryFontHook.attestation.json").exists())
            self.assertFalse((output / "SorceryFontHook" / "SHA256SUMS.txt").exists())

            self.assertEqual(
                (output / "build-artifacts" / "template-artifacts-receipt.json").read_text(encoding="utf-8"),
                '{"emitted_layouts":[]}',
            )
            self.assertEqual(
                (output / "build-artifacts" / "render-inventory.json").read_text(encoding="utf-8"),
                '{"schema":"test"}',
            )
            self.assertEqual(
                json.loads((output / "build-report.json").read_text(encoding="utf-8"))["render_inventory"],
                {"schema": "test"},
            )
            self.assertEqual(
                (output / "build-artifacts" / "coverage.json").read_text(encoding="utf-8"),
                '{"valid":true}',
            )
            self.assertEqual(
                (output / "build-artifacts" / "migration.json").read_text(encoding="utf-8"),
                '{"schema":"migration"}',
            )
            self.assertEqual(
                (output / "build-artifacts" / "diff.json").read_text(encoding="utf-8"),
                '{"schema":"diff"}',
            )

    def test_main_dispatches_build_command(self) -> None:

        with patch.object(sorcery_build, "build", return_value={"status": "ok"}) as command:
            self.assertEqual(
                sorcery_build.main(
                    ["build", "--project-root", ".", "--fallback-font", "fallback.ttf"]
                ),
                0,
            )
        command.assert_called_once_with(
            Path(".").resolve(), profiles=None, fallback_font=Path("fallback.ttf").resolve()
        )

    def test_locale_update_cli_forwards_all_options(self) -> None:
        with (
            patch.object(sorcery_build, "package_locale_update", return_value={}) as command,
            patch.object(sorcery_build, "_write_json_result"),
        ):
            self.assertEqual(sorcery_build.main([
                "package-locale-update", "--project-root", ".", "--output-dir", "update",
                "--version", "v2", "--paratranz-status-json", "status.json",
                "--archive-base-url", "https://example.invalid/updates", "--game-metadata", "game.json",
                "--locale-pak", "--template-context-root", "context", "--preview-templates", "--no-cache",
            ]), 0)
        command.assert_called_once_with(
            Path(".").resolve(), Path("update"), version="v2", paratranz_status_json=Path("status.json"),
            archive_base_url="https://example.invalid/updates", game_metadata=Path("game.json"),
            locale_pak=True, context_root=Path("context"), preview_templates=True, no_cache=True,
        )

    def test_package_cli_accepts_retired_font_options_for_vector_packages(self) -> None:
        for flag, args in (
            ("--distance-font-tool", ["tool.exe"]),
            ("--emit-bitmap-pack", []),
            ("--emit-font-kit", []),
        ):
            with (
                self.subTest(flag=flag),
                patch.object(sorcery_build, "package", return_value={}) as command,
                patch.object(sorcery_build, "_write_json_result"),
                patch.object(sys, "stderr", new_callable=io.StringIO) as stderr,
            ):
                self.assertEqual(sorcery_build.main(["package", "--output-dir", "release", flag, *args]), 0)
                self.assertIn(f"{flag} is ignored", stderr.getvalue())
                command.assert_called_once_with(
                    Path.cwd().resolve(), Path("release"), fallback_font=None, ci_evidence=False,
                )

    def test_main_incremental_build_option_executes_build_with_changed_paths(self) -> None:

        with patch.object(sorcery_build, "build", return_value={"status": "ok"}) as command:
            self.assertEqual(
                sorcery_build.main(
                    [
                        "build",
                        "--project-root",
                        ".",
                        "--incremental",
                        "src/runtime_layouts.cpp",
                        "packages/packager/core.py",
                    ]
                ),
                0,
            )

        command.assert_called_once_with(
            Path(".").resolve(),
            profiles=None,
            fallback_font=None,
            incremental_paths=["src/runtime_layouts.cpp", "packages/packager/core.py"],
        )

    def test_main_full_build_option_is_explicit(self) -> None:

        with patch.object(sorcery_build, "build", return_value={"status": "ok"}) as command:
            self.assertEqual(
                sorcery_build.main(["build", "--project-root", ".", "--full"]),
                0,
            )

        command.assert_called_once_with(
            Path(".").resolve(),
            profiles=None,
            fallback_font=None,
            full=True,
        )



if __name__ == "__main__":
    unittest.main()
