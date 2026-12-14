"""Prepare localization inputs and execute the cached developer build graph."""

from __future__ import annotations

import hashlib
import inspect
import json
import os
import pickle
import sys
import tempfile
import uuid
from collections import defaultdict
from pathlib import Path
from types import SimpleNamespace
from typing import Any, Iterable, Mapping, Sequence

from packages.packager.build_contracts import (
    _sha256_file, canonical_json_bytes, load_font_build_config, load_localization_build_config, sha256_tree,
)
from packages.packager.document_render import (
    _FINAL_RENDER_INVENTORY, _TEMPLATE_ARTIFACT_RECEIPT, _compile_template_artifacts,
    _export_registry_document, _final_template_artifacts, _registry_document_outputs, _write_export_snapshot,
)
from packages.packager.incremental_selection import (
    _BRANCH_FLUSH_INVENTORY, _auto_incremental_needs_global,
    _publish_directories, _publish_incremental_overlays, _select_auto_incremental_tasks, _select_incremental_tasks,
)
from packages.packager.incremental_tasks import (
    ContentAddressedCache, IncrementalTaskGraph, LocalizationIdentity, TaskResult,
    developer_workspace_root, localization_identity, materialize_task, resolve_authoritative_localization,
)
from packages.packager.ui_strings import compile_ui_strings


_REPO_ROOT = Path(__file__).resolve().parents[2]
_FONT_CONFIG = Path("config/font-build.toml")
_LOCALIZATION_CONFIG = Path("config/localization-build.toml")
_LOCALIZATION_SOURCE = Path("localization/source")
_NATIVE_UI = "common/native_ui.json"
_SPIRITS = "common/spirits.csv.json"
_COVERAGE_REPORT = "coverage"
_CACHE_ROOT = Path(".generated/cache/localization-toolchain")
_RELEASE_LOCALIZATION = Path(".generated/release-localization")


def _load_modules() -> SimpleNamespace:
    """Import implementation modules lazily so doctor can report dependency errors."""
    from packages.packager.build_localization_charset import collect_translation_characters
    from packages.packager.core import load_manifest, load_translation_snapshot, load_translation_rows
    from packages.packager.branch_flush import load_story_documents
    from packages.packager.template_compiler import (
        build_coverage_report,
        build_migration_report,
        build_translation_diff,
        compile_publication_groups,
        write_report_pair,
    )
    from packages.packager.registry_v3 import rebuild_registry_v3_for_snapshot

    return SimpleNamespace(
        load_manifest=load_manifest,
        load_translation_rows=load_translation_rows,
        build_coverage_report=build_coverage_report,
        build_migration_report=build_migration_report,
        build_translation_diff=build_translation_diff,
        write_report_pair=write_report_pair,
        collect_translation_characters=collect_translation_characters,
        load_translation_snapshot=load_translation_snapshot,
        compile_publication_groups=compile_publication_groups,
        rebuild_registry_v3_for_snapshot=rebuild_registry_v3_for_snapshot,
        load_story_documents=load_story_documents,
        export_registry_document=_export_registry_document,
        compile_template_artifacts=_compile_template_artifacts,
    )


def _resolve(root: Path, value: Path) -> Path:
    root = root.resolve(strict=True)
    candidate = (root / value).resolve(strict=False)
    if not candidate.is_relative_to(root):
        raise ValueError(f"configured path escapes project root: {value}")
    return candidate


def _layout(project_root: Path) -> tuple[Path, object, object, SimpleNamespace]:
    root = Path(project_root).resolve(strict=True)
    if not root.is_dir():
        raise ValueError(f"project root is not a directory: {root}")
    font = load_font_build_config(root / _FONT_CONFIG)
    localization = load_localization_build_config(root / _LOCALIZATION_CONFIG)
    modules = _load_modules()
    return root, font, localization, modules


def _source_root(project_root: Path) -> Path:
    return _resolve(project_root, _LOCALIZATION_SOURCE)


def _branch_flush_export_options(
    source_root: Path, registry: dict, modules: SimpleNamespace, *, preview_templates: bool = False
) -> dict[str, object]:
    """Load the frozen branch input only when registry-v3 declares branch layouts."""

    options = {"preview_templates": True} if preview_templates else {}
    path = Path(source_root).parent / _BRANCH_FLUSH_INVENTORY
    from packages.packager.registry_v3 import registry_branch_flush_windows
    needs_branch_audit = bool(registry_branch_flush_windows(registry))
    if not path.exists():
        if needs_branch_audit:
            raise ValueError("registry-v3 branch layouts require a frozen branch inventory")
        return options
    if not path.is_file():
        raise ValueError("frozen branch inventory is not a file")
    try:
        frozen_inventory = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError("frozen branch inventory is invalid") from error
    if not isinstance(frozen_inventory, dict):
        raise ValueError("frozen branch inventory is invalid")
    if not hasattr(modules, "load_story_documents"):
        raise ValueError("incremental localization module seam is missing: load_story_documents")
    return {
        **options,
        "frozen_inventory": frozen_inventory,
        "story_documents": modules.load_story_documents(source_root),
    }


def _obb_translation_snapshot(snapshot):
    from packages.packager.release_inputs import _snapshot

    if _NATIVE_UI not in snapshot.relative_paths:
        return snapshot
    return _snapshot((row for row in snapshot.rows if row.relative_path != _NATIVE_UI),
                     (path for path in snapshot.relative_paths if path != _NATIVE_UI))


def _native_ui_dictionary(root, localization, preview_templates):
    if Path(localization.paratranz_root) == Path("utf8"):
        from packages.packager.release_inputs import TEMPLATE_DIRECTORY

        translation_root = root / "utf8" / TEMPLATE_DIRECTORY
    else:
        translation_root = developer_workspace_root(root) / "Localization"
    path = translation_root / _NATIVE_UI
    spirits_path = translation_root / _SPIRITS
    rows = json.loads(path.read_bytes()) if path.is_file() else []
    spirit_rows = json.loads(spirits_path.read_bytes()) if spirits_path.is_file() else []
    dictionary, rejected = compile_ui_strings(
        rows, preview_templates=preview_templates, spirit_rows=spirit_rows
    )
    for item in rejected:
        print(f"{_NATIVE_UI}: {item}", file=sys.stderr)
    return dictionary


def _translations(
    project_root: Path, localization: object
) -> tuple[Path, LocalizationIdentity]:
    configured = Path(localization.paratranz_root)
    if configured == Path("utf8"):
        from packages.packager.release_inputs import load_release_snapshot, write_snapshot

        registry = json.loads(_resolve(project_root, localization.registry_path).read_bytes())
        snapshot = load_release_snapshot(project_root / configured, registry=registry, excluded_route=_NATIVE_UI)
        prepared = project_root / ".generated" / "release-inputs" / snapshot.canonical_sha256 / "effective"
        write_snapshot(snapshot, prepared)
        identity = localization_identity(prepared)
        return identity.root, identity
    if configured != Path("Localization"):
        raise ValueError("localization_build.paratranz_root must be Localization or utf8")
    identity = resolve_authoritative_localization(project_root, mode="developer")
    if _NATIVE_UI in identity.paths:
        from packages.packager.core import load_translation_snapshot
        from packages.packager.release_inputs import write_snapshot

        snapshot = load_translation_snapshot(identity.root, allowlist=identity.paths)
        prepared = project_root / ".generated/release-inputs" / identity.digest / "effective"
        write_snapshot(_obb_translation_snapshot(snapshot), prepared)
        identity = localization_identity(prepared)
    return identity.root, identity


def _game_root(project_root: Path) -> Path:
    # The repository is installed below the original game directory in normal use.
    return developer_workspace_root(project_root)


def _selected_profiles(release_profiles: Iterable[str], profiles: Iterable[str] | None) -> tuple[str, ...]:
    release = tuple(release_profiles)
    if profiles is None:
        return release
    selected = tuple(profiles)
    if not selected:
        raise ValueError("profiles must not be empty")
    unknown = [profile for profile in selected if profile not in release]
    if unknown:
        raise ValueError(f"profile is not enabled for release: {unknown[0]}")
    if len(set(selected)) != len(selected):
        raise ValueError("profiles must not contain duplicates")
    return selected


def _coverage(root: Path, localization: object, modules: SimpleNamespace, *, preview_templates: bool = False) -> dict:
    translations, localization_source = _translations(root, localization)
    registry = _resolve(root, localization.registry_path)
    if not registry.is_file():
        raise ValueError(f"ParaTranz registry is not a file: {registry}")
    try:
        registry_data = json.loads(registry.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError(f"invalid localization registry: {registry}") from error
    if (
        isinstance(registry_data, dict)
        and registry_data.get("schema") == "sorcery-localization-import-manifest/v3"
    ):
        raw_paths = registry_data.get("translation_paths")
        if not isinstance(raw_paths, list) or not all(
            isinstance(path, str) for path in raw_paths
        ):
            raise ValueError("localization registry translation_paths must be an array")
        if tuple(raw_paths) != localization_source.paths:
            raise ValueError("authoritative Localization JSON path set differs from registry")
        if Path(localization.paratranz_root) == Path("utf8"):
            from packages.packager.release_inputs import release_review_only_rows
            snapshot = modules.load_translation_snapshot(translations, allowlist=tuple(raw_paths))
            branch_options = _branch_flush_export_options(_source_root(root), registry_data, modules, preview_templates=preview_templates)
            registry_data = modules.rebuild_registry_v3_for_snapshot(
                snapshot, _source_root(root), registry_data, **branch_options,
                review_only_rows=release_review_only_rows(snapshot, registry_data),
            )
        elif hasattr(modules, "build_template_export_inputs"):
            branch_options = _branch_flush_export_options(
                _source_root(root), registry_data, modules, preview_templates=preview_templates
            )
            export_options = dict(branch_options)
            if registry_data.get("review_only_entries"):
                export_options["review_only_entries"] = registry_data["review_only_entries"]
            export_inputs = modules.build_template_export_inputs(
                translations, _source_root(root), **export_options
            )
            snapshot = getattr(export_inputs, "publication_snapshot", export_inputs.output_snapshot)
            registry_data = modules.rebuild_registry_v3_for_snapshot(
                snapshot,
                _source_root(root),
                registry_data,
                **branch_options,
                review_only_rows=getattr(export_inputs, "review_only_rows", None),
            )
        else:
            snapshot = modules.load_translation_snapshot(
                translations, allowlist=tuple(raw_paths)
            )
            if hasattr(modules, "rebuild_registry_v3_for_snapshot"):
                source_root = _source_root(root)
                branch_options = _branch_flush_export_options(
                    source_root, registry_data, modules, preview_templates=preview_templates
                )
                registry_data = modules.rebuild_registry_v3_for_snapshot(
                    snapshot, source_root, registry_data, **branch_options
                )
        compile_options = {"preview_templates": True} if preview_templates else {}
        modules.compile_publication_groups(snapshot, registry_data, _source_root(root), **compile_options)
        return modules.build_coverage_report(snapshot.rows, registry_data)
    if not hasattr(modules, "validate_manifest"):
        raise ValueError(f"expected a v3 localization registry: {registry}")
    manifest = modules.load_manifest(registry)
    modules.validate_manifest(manifest, translations, _source_root(root), _game_root(root))
    rows = modules.load_translation_rows(translations)
    return modules.build_coverage_report(rows, manifest)


def _snapshot_canonical_sha256(snapshot: object, label: str) -> str:
    """Return the stable identity required for a cached translation snapshot."""

    digest = getattr(snapshot, "canonical_sha256", None)
    if (
        not isinstance(digest, str)
        or len(digest) != 64
        or any(character not in "0123456789abcdef" for character in digest)
    ):
        raise ValueError(f"{label} did not provide a canonical SHA-256 identity")
    return digest


def _canonical_registry_sha256(registry: dict) -> str:
    """Hash canonical registry JSON without retaining its serialized contents."""
    digest = hashlib.sha256(b"{")
    for index, (key, value) in enumerate(sorted(registry.items())):
        if index:
            digest.update(b",")
        digest.update(canonical_json_bytes(key)[:-1])
        digest.update(b":")
        if isinstance(value, list):
            digest.update(b"[")
            for start in range(0, len(value), 1024):
                if start:
                    digest.update(b",")
                # Omit the batch's brackets and trailing newline.
                digest.update(canonical_json_bytes(value[start:start + 1024])[1:-2])
            digest.update(b"]")
        else:
            digest.update(canonical_json_bytes(value)[:-1])
    digest.update(b"}\n")
    return digest.hexdigest()


def _incremental_report_export_inputs(
    baseline_snapshot: object,
    current_snapshot: object,
    baseline_report: Mapping[str, object] | None = None,
) -> SimpleNamespace:
    """Build the small export-shaped value needed by incremental reports.

    A v3 translation edit does not change the source/template graph.  Running
    the exporter again just to write migration and diff reports would turn a
    one-file refresh into a full source walk.  The previous materialized
    ``paratranz`` snapshot is the exact v3 output baseline; pair it with the
    current snapshot and retain the structural migration records from the
    already-published migration report.  ``reports.py`` only needs this
    narrow shape, so no exporter or source AST is constructed here.
    """

    report = baseline_report if isinstance(baseline_report, Mapping) else {}
    raw_migrations = report.get("migrations", ())
    migrations: list[SimpleNamespace] = []
    if isinstance(raw_migrations, list):
        for item in raw_migrations:
            if not isinstance(item, Mapping):
                continue
            migrations.append(
                SimpleNamespace(
                    kind=item.get("kind", ""),
                    relative_path=item.get("relative_path", ""),
                    key=item.get("key", ""),
                    original=item.get("original", ""),
                    detail=item.get("detail", ""),
                )
            )

    removed: list[SimpleNamespace] = []
    raw_removed = report.get("removed_legacy_literals", ())
    if isinstance(raw_removed, list):
        for item in raw_removed:
            if not isinstance(item, Mapping):
                continue
            identity = item.get("absorbed_template_identity")
            if not isinstance(identity, Mapping):
                continue
            removed.append(
                SimpleNamespace(
                    relative_path=item.get("relative_path", ""),
                    key=item.get("key", ""),
                    original=item.get("original", ""),
                    translation=item.get("translation", ""),
                    stage=item.get("stage", 0),
                    template_relative_path=identity.get("relative_path", ""),
                    template_key=identity.get("key", ""),
                    template_original=identity.get("original", ""),
                    template_translation=item.get("absorbed_template_translation", ""),
                    template_stage=item.get("absorbed_template_stage", 0),
                    evidence=item.get("evidence", ""),
                )
            )

    rows = getattr(baseline_snapshot, "rows", ())
    legacy_leaf_rows = sum(
        not str(getattr(row, "key", "")).endswith((
            ".__template__",
            ".__body_template__",
            ".__postpositive_template__",
        ))
        for row in rows
    )
    raw_counts = report.get("migration_counts", {})
    migration_counts = (
        dict(raw_counts) if isinstance(raw_counts, Mapping) else {}
    )
    template_rows = report.get("template_rows", 0)
    branch_rows = report.get("branch_flush_rows", 0)
    physical_files = len(getattr(current_snapshot, "relative_paths", ()))
    return SimpleNamespace(
        input_snapshot=baseline_snapshot,
        output_snapshot=current_snapshot,
        migrations=tuple(migrations),
        migration_counts=migration_counts,
        legacy_leaf_rows=legacy_leaf_rows,
        template_specs=tuple(range(template_rows)) if isinstance(template_rows, int) and template_rows >= 0 else (),
        branch_flush_rows=tuple(range(branch_rows)) if isinstance(branch_rows, int) and branch_rows >= 0 else (),
        physical_files=physical_files,
        removed_legacy_literals=tuple(removed),
    )


def _load_incremental_report_inputs(
    localization_output: Path,
    raw_paths: Sequence[str],
    current_snapshot: object,
    modules: SimpleNamespace,
) -> SimpleNamespace | None:
    """Load the prior v3 output and report metadata without source traversal."""

    baseline_root = localization_output / "paratranz"
    if not baseline_root.is_dir():
        return None
    try:
        baseline_snapshot = modules.load_translation_snapshot(
            baseline_root, allowlist=tuple(raw_paths)
        )
    except (OSError, ValueError, UnicodeDecodeError, json.JSONDecodeError):
        return None
    report_path = localization_output / "reports" / "migration.json"
    baseline_report: Mapping[str, object] | None = None
    if report_path.is_file():
        try:
            loaded = json.loads(report_path.read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError):
            loaded = None
        if isinstance(loaded, Mapping):
            baseline_report = loaded
    return _incremental_report_export_inputs(
        baseline_snapshot, current_snapshot, baseline_report
    )


def _fallback_font(path: Path | None) -> Path | None:
    if path is None:
        return None
    resolved = Path(path).resolve(strict=True)
    if not resolved.is_file():
        raise ValueError(f"fallback font is not a file: {resolved}")
    return resolved


def _localization_source_snapshot(root: Path) -> dict[str, Any]:
    source = _source_root(root)
    inventory = source.parent / _BRANCH_FLUSH_INVENTORY
    return {
        "localization_source": sha256_tree(source),
        "branch_flush_inventory": _sha256_file(inventory) if inventory.is_file() else None,
    }


def _snapshot_for_auto_incremental(
    root: Path,
    localization: object,
    fallback_font: Path | None,
    localization_source: LocalizationIdentity,
) -> dict[str, Any]:
    """Capture only inexpensive graph inputs for the path-less build.

    In particular, do not walk ``localization/source`` merely to manufacture a
    changed-path sentinel.  A global source snapshot is taken lazily by
    ``_build`` only when the output baseline is absent and global preparation is
    actually needed.
    """

    manifest = getattr(localization_source, "manifest", None)
    snapshot: dict[str, Any] = {
        "font_build_config": _sha256_file(root / _FONT_CONFIG),
        "localization_build_config": _sha256_file(root / _LOCALIZATION_CONFIG),
        "authoritative_localization": (
            manifest(include_root=True) if callable(manifest) else {}
        ),
        "registry": _sha256_file(_resolve(root, localization.registry_path)),
    }
    if fallback_font is not None:
        snapshot["fallback_font"] = _sha256_file(fallback_font)
    return snapshot


def _snapshot(
    root: Path,
    localization: object,
    fallback_font: Path | None = None,
    *,
    localization_source: LocalizationIdentity | None = None,
) -> dict[str, Any]:
    """Capture every mutable build input before any output is published."""
    if localization_source is None:
        _, localization_source = _translations(root, localization)
    snapshot = {
        "font_build_config": _sha256_file(root / _FONT_CONFIG),
        "localization_build_config": _sha256_file(root / _LOCALIZATION_CONFIG),
        "authoritative_localization": localization_source.manifest(include_root=True),
        "registry": _sha256_file(_resolve(root, localization.registry_path)),
        **_localization_source_snapshot(root),
    }
    if fallback_font is not None:
        snapshot["fallback_font"] = _sha256_file(fallback_font)
    return snapshot


def _require_valid_coverage(report: dict) -> None:
    if report.get("valid") is not True:
        raise ValueError("coverage report is invalid")


def _translation_character_bytes(translations, modules: SimpleNamespace, ui_dictionary: dict) -> bytes:
    if isinstance(translations, Path):
        characters = set(modules.collect_translation_characters(translations))
    else:
        from packages.packager.build_localization_charset import collect_row_characters

        characters = collect_row_characters(translations.rows)
    for table in (ui_dictionary["exact"], ui_dictionary["format"]):
        for text in table.values():
            characters.update(text)
    characters.difference_update("\r\n\t")
    return ("".join(sorted(characters)) + "\n").encode("utf-8")


def _doctor(
    root: Path,
    font: object,
    localization: object,
    modules: SimpleNamespace,
    *, preview_templates: bool = False,
) -> dict:
    from packages.packager.build_vector_fonts import build_vector_fonts

    coverage = _coverage(root, localization, modules, preview_templates=preview_templates)
    _require_valid_coverage(coverage)
    translations, _ = _translations(root, localization)
    with tempfile.TemporaryDirectory(prefix=".sorcery-doctor-") as temporary:
        character_source = Path(temporary) / "characters.txt"
        character_source.write_bytes(
            _translation_character_bytes(translations, modules, _native_ui_dictionary(root, localization, preview_templates))
        )
        vector_fonts = build_vector_fonts(
            root / _FONT_CONFIG,
            _resolve(root, font.profile_root),
            Path(temporary) / "fonts",
            _game_root(root) / "common.obb",
            character_source,
        )
    return {
        "status": "ok",
        "profiles": list(font.release_profiles),
        "coverage": coverage,
        "fonts": {"status": "ok", "assets": sorted(vector_fonts)},
    }


def doctor(project_root: Path) -> dict:
    """Run all read-only configuration, coverage, and font coverage checks."""
    root, font, localization, modules = _layout(project_root)
    return _doctor(root, font, localization, modules)


def _build_artifact_paths(localization_output: Path, final_artifacts: dict, report_task_name: str | None) -> dict:
    developer_artifacts = {
        "formal_registry": str(localization_output / "paratranz-registry.json"),
        "formal_translations": str(localization_output / "paratranz"),
        "coverage_report": str(localization_output / "coverage.json"),
        "coverage_text_report": str(localization_output / "coverage.txt"),
    }
    if report_task_name is not None:
        for report in ("migration", "diff"):
            developer_artifacts[f"{report}_report"] = str(localization_output / f"reports/{report}.json")
            developer_artifacts[f"{report}_text_report"] = str(localization_output / f"reports/{report}.txt")
    return {
        "developer_artifacts": developer_artifacts,
        "final_artifacts": {
            "template_artifacts_receipt": str(localization_output / _TEMPLATE_ARTIFACT_RECEIPT),
            "render_inventory_report": str(localization_output / _FINAL_RENDER_INVENTORY.with_suffix(".json")),
            "render_inventory_text_report": str(localization_output / _FINAL_RENDER_INVENTORY.with_suffix(".txt")),
        } if final_artifacts else {},
    }


def _build(
    root: Path,
    font: object,
    localization: object,
    modules: SimpleNamespace,
    snapshot: dict[str, Any],
    profiles: Iterable[str] | None = None,
    fallback_font: Path | None = None,
    no_cache: bool = False,
    incremental_paths: Iterable[str | os.PathLike[str]] | None = None,
    *,
    translation_context: tuple[Path, LocalizationIdentity] | None = None,
    auto_incremental: bool = False,
    preview_templates: bool = False,
    release_package: bool = False,
) -> dict:
    """Build registry-v3 documents, runtime layouts, and the localization charset."""

    if incremental_paths is not None:
        incremental_paths = tuple(incremental_paths)
    selected = _selected_profiles(font.release_profiles, profiles)
    localization_output = _resolve(root, _RELEASE_LOCALIZATION if release_package else localization.output_dir)
    prepared = _prepare_localization_inputs(
        root, localization, modules, snapshot,
        translation_context=translation_context, localization_output=localization_output,
        fallback_font=fallback_font,
        auto_incremental=auto_incremental, preview_templates=preview_templates,
        no_cache=no_cache,
    )
    translations, localization_source, registry, registry_bytes, translation_snapshot, export_inputs, auto_global, snapshot = prepared
    cache = ContentAddressedCache(_resolve(root, _CACHE_ROOT), f"v{getattr(localization, 'schema_version', 1)}")
    graph, document_tasks, report_task_name = _configure_localization_tasks(
        root, modules, snapshot, translations, localization_source, registry, registry_bytes,
        translation_snapshot, export_inputs, cache, no_cache=no_cache,
        ui_dictionary=_native_ui_dictionary(root, localization, preview_templates),
    )
    return _execute_build_tasks(
        snapshot, localization_source, registry, graph, document_tasks, report_task_name,
        localization_output, selected,
        auto_incremental=auto_incremental, auto_global=auto_global,
        incremental_paths=incremental_paths,
        require_render_inventory=hasattr(export_inputs, "render_inventory_inputs"),
    )


_STRUCTURAL_CACHE_MODULES = (
    "packages/packager/registry_v3.py",
    "packages/packager/fixed_template_projection.py",
    "packages/packager/structured_templates.py",
    "packages/packager/source_order.py",
    "packages/packager/source_window_ir.py",
    "packages/packager/branch_flush.py",
    "packages/packager/release_inputs.py",
    "packages/packager/core.py",
)


def _structural_registry_cache_key(
    snapshot: Mapping[str, Any],
    registry_bytes: bytes,
    translation_snapshot: Any,
    preview_templates: bool,
) -> str:
    hasher = hashlib.sha256()
    hasher.update(f"rebuilt-registry-cache/v1|py{sys.version_info[0]}.{sys.version_info[1]}|".encode("ascii"))
    hasher.update(hashlib.sha256(registry_bytes).hexdigest().encode("ascii"))
    hasher.update(f"|src={snapshot.get('localization_source')}|bf={snapshot.get('branch_flush_inventory')}|pv={int(bool(preview_templates))}|".encode("ascii"))
    for rel in _STRUCTURAL_CACHE_MODULES:
        module_path = _REPO_ROOT / rel
        if module_path.is_file():
            hasher.update(rel.encode("ascii"))
            hasher.update(_sha256_file(module_path).encode("ascii"))
    for row in translation_snapshot.rows:
        hasher.update(row.relative_path.encode("utf-8"))
        hasher.update(b"\x00")
        hasher.update(row.key.encode("utf-8"))
        hasher.update(b"\x00")
        hasher.update(row.original.encode("utf-8"))
        hasher.update(b"\x00")
        if row.context:
            hasher.update(row.context.encode("utf-8"))
        hasher.update(b"\n")
    return hasher.hexdigest()


def _prepare_localization_inputs(
    root, localization, modules, snapshot, *,
    translation_context=None, localization_output=None, fallback_font=None,
    auto_incremental=False, preview_templates=False,
    locale_update_only=False, source_discovery=None, no_cache=False,
    registry_input=None, release_snapshot=None,
):
    registry_path = _resolve(root, localization.registry_path)
    try:
        if registry_input is None:
            registry_bytes = registry_path.read_bytes()
            registry = json.loads(registry_bytes)
        else:
            registry_bytes, registry = registry_input
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError(f"invalid localization registry: {registry_path}") from error
    if not isinstance(registry, dict) or registry.get("schema") != "sorcery-localization-import-manifest/v3":
        raise ValueError(f"expected a v3 localization registry: {registry_path}")
    required = (
        "load_translation_snapshot",
        "collect_translation_characters",
        "export_registry_document",
        "compile_template_artifacts",
    )
    missing = [name for name in required if not hasattr(modules, name)]
    if missing:
        raise ValueError(f"incremental localization module seam is missing: {missing[0]}")

    memory_snapshot = None
    if locale_update_only and Path(localization.paratranz_root) == Path("utf8"):
        from packages.packager.release_inputs import load_release_snapshot

        translations = root / "utf8"
        release_cache_dir = (
            None if no_cache else (
                _resolve(root, _CACHE_ROOT)
                / f"v{getattr(localization, 'schema_version', 1)}"
                / "release-inputs"
            )
        )
        memory_snapshot = release_snapshot if release_snapshot is not None else load_release_snapshot(
            translations,
            registry=registry,
            excluded_route=_NATIVE_UI,
            cache_dir=release_cache_dir,
            source_digest=snapshot.get("localization_source"),
        )
        localization_source = LocalizationIdentity(
            translations, memory_snapshot.relative_paths, memory_snapshot.canonical_sha256
        )
    else:
        translations, localization_source = translation_context or _translations(root, localization)
    auto_global = auto_incremental and _auto_incremental_needs_global(localization_output, registry)
    if auto_global:
        # Automatic mode starts with the light snapshot.  Only a missing
        # baseline requires the source/branch inventory to be walked.
        snapshot = {
            **snapshot,
            **_snapshot(
                root,
                localization,
                fallback_font,
                localization_source=localization_source,
            ),
        }
    raw_paths = registry.get("translation_paths")
    if not isinstance(raw_paths, list) or not all(isinstance(item, str) for item in raw_paths):
        raise ValueError("localization registry translation_paths must be an array")
    if tuple(raw_paths) != localization_source.paths:
        raise ValueError("authoritative Localization JSON path set differs from registry")
    export_inputs = None
    branch_export_options: dict[str, object] = {}
    if Path(localization.paratranz_root) == Path("utf8"):
        from packages.packager.release_inputs import release_review_only_rows
        translation_snapshot = memory_snapshot
        if translation_snapshot is None:
            translation_snapshot = modules.load_translation_snapshot(translations, allowlist=tuple(raw_paths))
        structural_cache_path = None
        if not no_cache:
            try:
                structural_key = _structural_registry_cache_key(
                    snapshot, registry_bytes, translation_snapshot, preview_templates
                )
                structural_cache_path = (
                    _resolve(root, _CACHE_ROOT)
                    / f"v{getattr(localization, 'schema_version', 1)}"
                    / "rebuilt-registry"
                    / f"{structural_key}.pkl"
                )
            except OSError:
                structural_cache_path = None
        cached_structural = None
        if structural_cache_path is not None and structural_cache_path.is_file():
            try:
                loaded_cache = pickle.loads(structural_cache_path.read_bytes())
                if (
                    isinstance(loaded_cache, tuple)
                    and len(loaded_cache) == 3
                    and isinstance(loaded_cache[0], dict)
                    and isinstance(loaded_cache[1], list)
                    and isinstance(loaded_cache[2], str)
                ):
                    cached_structural = loaded_cache
            except (OSError, EOFError, ValueError, pickle.UnpicklingError, AttributeError):
                cached_structural = None
        if cached_structural is not None:
            registry, fixed_warnings, cached_registry_digest = cached_structural
            registry["_cached_canonical_sha256"] = cached_registry_digest
        else:
            branch_export_options = _branch_flush_export_options(_source_root(root), registry, modules, preview_templates=preview_templates)
            discovery_options = {"source_discovery": source_discovery} if source_discovery is not None else {}
            registry = modules.rebuild_registry_v3_for_snapshot(
                translation_snapshot, _source_root(root), registry, **branch_export_options,
                review_only_rows=release_review_only_rows(translation_snapshot, registry),
                **discovery_options,
            )
            from packages.packager.fixed_template_projection import bind_fixed_templates
            source_documents = {key + '-reference': value for key, value in branch_export_options.get('story_documents', {}).items()}
            if not source_documents:
                from packages.packager.core import _document_for, _read_source_document
                for route in {entry['translation_file'] for entry in registry.get('review_only_entries', ())}:
                    document = _document_for(route)
                    if document.adapter == 'story-reference' and document.id not in source_documents:
                        source_documents[document.id] = _read_source_document(_source_root(root), document)[1]
            registry, fixed_warnings = bind_fixed_templates(translation_snapshot, registry, source_documents)
            cached_registry_digest = _canonical_registry_sha256(registry)
            if structural_cache_path is not None:
                try:
                    structural_cache_path.parent.mkdir(parents=True, exist_ok=True)
                    tmp_cache = structural_cache_path.with_suffix(f".{uuid.uuid4().hex}.tmp")
                    try:
                        tmp_cache.write_bytes(pickle.dumps((registry, fixed_warnings, cached_registry_digest), protocol=pickle.HIGHEST_PROTOCOL))
                        os.replace(tmp_cache, structural_cache_path)
                    finally:
                        tmp_cache.unlink(missing_ok=True)
                except OSError:
                    pass
            registry["_cached_canonical_sha256"] = cached_registry_digest
        if not locale_update_only:
            from packages.packager.fixed_template_projection import project_fixed_templates
            (root / '.generated' / 'fixed-template-fallbacks.json').write_text(
                json.dumps(fixed_warnings, ensure_ascii=False, indent=2), encoding='utf-8')
            projection_warnings = []
            project_fixed_templates(translation_snapshot, registry, diagnostics=projection_warnings)
            (root / '.generated' / 'fixed-template-projection.json').write_text(json.dumps(dict(
                bound=len(registry['fixed_templates']), binding_fallbacks=fixed_warnings,
                translation_fallbacks=projection_warnings), ensure_ascii=False, indent=2), encoding='utf-8')
        if locale_update_only:
            registry_bytes = None
        else:
            clean_registry = {k: v for k, v in registry.items() if k != "_cached_canonical_sha256"}
            registry_bytes = canonical_json_bytes(clean_registry)
    elif (
        hasattr(modules, "build_template_export_inputs")
        and (not auto_incremental or auto_global or preview_templates)
    ):
        branch_export_options = _branch_flush_export_options(
            _source_root(root), registry, modules, preview_templates=preview_templates
        )
        template_export_options = dict(branch_export_options)
        if registry.get("review_only_entries"):
            template_export_options["review_only_entries"] = registry["review_only_entries"]
        export_inputs = modules.build_template_export_inputs(
            translations,
            _source_root(root),
            **template_export_options,
        )
        translation_snapshot = getattr(export_inputs, "publication_snapshot", getattr(export_inputs, "output_snapshot", None))
        if translation_snapshot is None:
            raise ValueError("template export did not return an output snapshot")
        if not hasattr(modules, "rebuild_registry_v3_for_snapshot"):
            raise ValueError(
                "incremental localization module seam is missing: "
                "rebuild_registry_v3_for_snapshot"
            )
        registry = modules.rebuild_registry_v3_for_snapshot(
            translation_snapshot,
            _source_root(root),
            registry,
            **branch_export_options,
            review_only_rows=getattr(export_inputs, "review_only_rows", None),
        )
        if not isinstance(registry, dict):
            raise ValueError("template export registry rebuild is invalid")
        registry_bytes = None if locale_update_only else canonical_json_bytes(registry)
    else:
        translation_snapshot = modules.load_translation_snapshot(
            translations, allowlist=tuple(raw_paths)
        )
        if hasattr(modules, "rebuild_registry_v3_for_snapshot") and (
            not auto_incremental or auto_global or preview_templates
        ):
            source_root = _source_root(root)
            branch_export_options = _branch_flush_export_options(
                source_root, registry, modules, preview_templates=preview_templates
            )
            registry = modules.rebuild_registry_v3_for_snapshot(
                translation_snapshot, source_root, registry, **branch_export_options
            )
            registry_bytes = None if locale_update_only else canonical_json_bytes(registry)
    # Automatic v3 translation edits still need fresh migration/diff reports,
    # but must not rebuild the complete source/template graph.  Reuse the
    # materialized prior export as a report baseline and construct only the
    # report-shaped metadata needed by reports.py.
    if (
        export_inputs is None
        and auto_incremental
        and Path(localization.paratranz_root) != Path("utf8")
    ):
        export_inputs = _load_incremental_report_inputs(
            localization_output, tuple(raw_paths), translation_snapshot, modules
        )
    return memory_snapshot or translations, localization_source, registry, registry_bytes, translation_snapshot, export_inputs, auto_global, snapshot


def _configure_localization_tasks(
    root, modules, snapshot, translations, localization_source, registry, registry_bytes,
    translation_snapshot, export_inputs, cache, *, no_cache, ui_dictionary,
):
    from packages.packager.core import _snapshot_digest

    export_snapshot_sha256 = _snapshot_canonical_sha256(
        translation_snapshot,
        "template export output snapshot" if export_inputs is not None else "translation snapshot",
    )
    export_input_snapshot_sha256 = _snapshot_canonical_sha256(
        getattr(export_inputs, "input_snapshot", translation_snapshot),
        "template export input snapshot" if export_inputs is not None else "translation snapshot",
    )
    registry.pop("_cached_canonical_sha256", None)
    registry_digest = hashlib.sha256(registry_bytes).hexdigest()

    entries_by_document = defaultdict(list)
    files_by_document = defaultdict(set)
    for field in ("entries", "template_owned", "shadowed_entries", "fixed_templates"):
        for item in registry.get(field, []):
            if isinstance(item, dict):
                if field in ("entries", "template_owned"):
                    entries_by_document[item.get("document")].append(item)
                if isinstance(item.get("translation_file"), str):
                    files_by_document[item.get("document")].add(item["translation_file"])
    rows_by_route = defaultdict(list)
    for row in translation_snapshot.rows:
        rows_by_route[row.relative_path].append(row)
    rows_by_identity = None
    fixed_changes = None
    projector_sha256 = _sha256_file(_REPO_ROOT / "packages/packager/fixed_template_projection.py")
    renderer_sha256 = _sha256_file(_REPO_ROOT / "packages/packager/document_render.py")
    translation_hashes_by_set = {}
    documents = registry.get("documents")
    if not isinstance(documents, list):
        raise ValueError("localization registry documents must be an array")
    document_tasks: dict[str, str] = {}
    output_owners: dict[str, str] = {}
    graph = IncrementalTaskGraph(cache, no_cache=no_cache)

    def export_snapshot(output: Path, _dependencies: dict) -> None:
        _write_export_snapshot(output, translation_snapshot)
        (output / "paratranz-registry.json").write_bytes(registry_bytes)
        (output / "ui-strings.json").write_bytes(canonical_json_bytes(ui_dictionary))

    graph.add(
        "translation-export",
        {
            "native_ui": ui_dictionary,
            "registry_sha256": registry_digest,
            "frozen_branch_inventory_sha256": snapshot.get("branch_flush_inventory"),
            "export_input_snapshot_sha256": export_input_snapshot_sha256,
            "export_output_snapshot_sha256": export_snapshot_sha256,
        },
        export_snapshot,
    )

    for document in documents:
        if not isinstance(document, dict) or not isinstance(document.get("id"), str):
            raise ValueError("registry v2 document is invalid")
        document_id = document["id"]
        if document_id in document_tasks:
            raise ValueError(f"duplicate localization registry document: {document_id}")
        task_name = f"locale:{document_id}"
        document_tasks[document_id] = task_name
        outputs = _registry_document_outputs(registry, document_id)
        for relative in outputs:
            previous = output_owners.setdefault(relative, document_id)
            if previous != document_id:
                raise ValueError(
                    "multiple registry documents target the same locale output: "
                    f"{relative}"
                )
        translation_files = tuple(sorted(files_by_document[document_id]))
        if translation_files not in translation_hashes_by_set:
            document_rows = [row for route in translation_files for row in rows_by_route[route]]
            translation_hashes_by_set[translation_files] = _snapshot_digest(document_rows, translation_files)

        def export_document(
            output: Path,
            _dependencies: dict,
            *,
            selected_document: str = document_id,
        ) -> None:
            nonlocal rows_by_identity, fixed_changes
            kwargs = {}
            if modules.export_registry_document is _export_registry_document:
                if rows_by_identity is None:
                    from packages.packager.fixed_template_projection import project_fixed_templates

                    rows_by_identity = {row.exact_identity: row for row in translation_snapshot.rows}
                    fixed_changes = project_fixed_templates(translation_snapshot, registry)
                kwargs["document_inputs"] = (rows_by_identity, entries_by_document[selected_document])
                kwargs["fixed_changes"] = fixed_changes.get(selected_document, ())
            modules.export_registry_document(
                translation_snapshot,
                registry,
                _source_root(root),
                selected_document,
                output,
                **kwargs,
            )

        graph.add(
            task_name,
            {
                "adapter": document.get("adapter"),
                "adapter_version": document.get("adapter_version"),
                "document": document,
                "registry_sha256": registry_digest,
                "source_sha256": document.get("source_sha256"),
                "translations": translation_hashes_by_set[translation_files],
                "frozen_branch_inventory_sha256": snapshot.get("branch_flush_inventory"),
                "whitespace_rules": "structured-cjk/v3",
                "fixed_template_projector_sha256": projector_sha256,
                "document_renderer_sha256": renderer_sha256,
            },
            export_document,
        )

    all_document_tasks = tuple(document_tasks.values())

    def compile_templates(output: Path, _dependencies: dict) -> None:
        parameters = inspect.signature(modules.compile_template_artifacts).parameters
        accepts_keywords = any(
            parameter.kind is inspect.Parameter.VAR_KEYWORD
            for parameter in parameters.values()
        )
        kwargs = (
            {"registry_sha256": registry_digest}
            if "registry_sha256" in parameters or accepts_keywords
            else {}
        )
        if (
            export_inputs is not None
            and hasattr(export_inputs, "render_inventory_inputs")
            and ("export_inputs" in parameters or accepts_keywords)
        ):
            kwargs["export_inputs"] = export_inputs
        modules.compile_template_artifacts(
            translation_snapshot, registry, _source_root(root), output, **kwargs
        )

    graph.add(
        "template-artifacts",
        {
            "authoritative_localization": localization_source.digest,
            "document_renderer_sha256": renderer_sha256,
            "registry_sha256": registry_digest,
            "source_sha256": snapshot.get("localization_source"),
            "branch_flush_inventory_sha256": snapshot.get("branch_flush_inventory"),
            "frozen_branch_inventory_sha256": snapshot.get("branch_flush_inventory"),
            "export_input_snapshot_sha256": export_input_snapshot_sha256,
            "export_output_snapshot_sha256": export_snapshot_sha256,
            "render_inventory": (
                "final-in-memory/v1" if export_inputs is not None else "unavailable"
            ),
            "schema": (
                "runtime-layouts/v3"
                if registry.get("schema") == "sorcery-localization-import-manifest/v3"
                else "runtime-layouts/v2"
            ),
        },
        compile_templates,
        dependencies=("translation-export", *all_document_tasks),
    )

    def write_coverage(output: Path, _dependencies: dict) -> None:
        coverage = modules.build_coverage_report(translation_snapshot.rows, registry)
        _require_valid_coverage(coverage)
        modules.write_report_pair(output / _COVERAGE_REPORT, coverage)

    graph.add(
        "coverage-report",
        {
            "authoritative_localization": localization_source.digest,
            "registry_sha256": registry_digest,
            "frozen_branch_inventory_sha256": snapshot.get("branch_flush_inventory"),
            "export_input_snapshot_sha256": export_input_snapshot_sha256,
            "export_output_snapshot_sha256": export_snapshot_sha256,
        },
        write_coverage,
        dependencies=("translation-export",),
    )

    report_task_name: str | None = None
    if export_inputs is not None:
        for name in ("build_migration_report", "build_translation_diff"):
            if not hasattr(modules, name):
                raise ValueError(f"incremental localization module seam is missing: {name}")

        def write_export_reports(output: Path, _dependencies: dict) -> None:
            modules.write_report_pair(
                output / "reports" / "migration",
                modules.build_migration_report(export_inputs),
            )
            modules.write_report_pair(
                output / "reports" / "diff",
                modules.build_translation_diff(
                    getattr(export_inputs, "input_snapshot").rows,
                    translation_snapshot.rows,
                    registry,
                ),
            )

        report_task_name = "export-reports"
        graph.add(
            report_task_name,
            {
                "registry_sha256": registry_digest,
                "frozen_branch_inventory_sha256": snapshot.get("branch_flush_inventory"),
                "export_input_snapshot_sha256": export_input_snapshot_sha256,
                "export_output_snapshot_sha256": export_snapshot_sha256,
            },
            write_export_reports,
            dependencies=("translation-export", "template-artifacts"),
        )

    character_bytes = _translation_character_bytes(translations, modules, ui_dictionary)
    character_count = len(character_bytes.decode("utf-8")) - 1

    def write_characters(output: Path, _dependencies: dict) -> None:
        characters = output / "characters.txt"
        characters.write_bytes(character_bytes)
        (output / ".character-count.json").write_bytes(
            canonical_json_bytes({"count": character_count})
        )

    graph.add(
        "localization-charset",
        {"characters_sha256": hashlib.sha256(character_bytes).hexdigest()},
        write_characters,
    )
    return graph, document_tasks, report_task_name


def _character_count(staged: Path) -> int:
    receipt = staged / ".character-count.json"
    count = json.loads(receipt.read_bytes())["count"]
    receipt.unlink()
    return count


def _execute_build_tasks(
    snapshot, localization_source, registry, graph, document_tasks, report_task_name,
    localization_output, selected, *, auto_incremental, auto_global,
    incremental_paths, require_render_inventory,
):
    if auto_incremental:
        selection = _select_auto_incremental_tasks(registry, global_structure=auto_global)
    elif incremental_paths is not None:
        selection = _select_incremental_tasks(incremental_paths, registry)
    else:
        return _run_full_build(
            snapshot, localization_source, graph, document_tasks, report_task_name,
            localization_output, selected, require_render_inventory=require_render_inventory,
        )

    if localization_output.exists() and not localization_output.is_dir():
        raise ValueError("incremental localization output is not a directory")
    if not localization_output.is_dir() and not selection["global"]:
        raise ValueError("incremental build requires an existing localization output directory")
    names = [
        name for name in selection["localization"]
        if name != "export-reports" or report_task_name is not None
    ]
    localization_output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".sorcery-incremental-", dir=localization_output.parent) as temporary:
        staged = Path(temporary)
        results: dict[str, TaskResult] = {}
        for name in names:
            result = graph._run(name, results, set())
            materialize_task(result, staged)

        # Automatic mode only recompiles aggregate reports after a translation miss.
        translation_miss = any(
            not results[name].hit for name in names
            if name == "translation-export" or name.startswith("locale:")
        )
        if auto_incremental and translation_miss:
            for name in ("template-artifacts", "coverage-report", report_task_name):
                if name is None or name in names:
                    continue
                result = graph._run(name, results, set())
                materialize_task(result, staged)
                names.append(name)

        character_count = _character_count(staged)
        _publish_incremental_overlays(((staged, localization_output),))
    return {
        "status": "ok",
        "mode": "incremental",
        "policy": selection["policy"],
        "targets": selection["targets"],
        "profiles": list(selected),
        "executed": {"localization": tuple(names)},
        "results": {"localization": {
            name: {"hit": results[name].hit, "key": results[name].key}
            for name in sorted(names)
        }},
        "character_count": character_count,
    }


def _run_full_build(
    snapshot, localization_source, graph, document_tasks, report_task_name,
    localization_output, selected, *, require_render_inventory,
):
    localization_output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".sorcery-build-", dir=localization_output.parent) as temporary:
        staged = Path(temporary) / "localization"
        results = graph.run_all()
        for result in results.values():
            materialize_task(result, staged)
        character_count = _character_count(staged)
        coverage = json.loads((staged / "coverage.json").read_bytes())
        template_summary, render_inventory, final_artifacts = _final_template_artifacts(
            staged, require_render_inventory=require_render_inventory,
        )
        _publish_directories(((staged, localization_output),))

    locale_hits = sum(results[name].hit for name in document_tasks.values())
    return {
        "status": "ok",
        "profiles": list(selected),
        "snapshot": snapshot,
        "authoritative_localization": localization_source.manifest(include_root=True),
        "coverage": coverage,
        "coverage_paths": [str(localization_output / f"coverage.{extension}") for extension in ("json", "txt")],
        "character_count": character_count,
        "locale": {"documents": len(document_tasks)},
        "template_artifacts": template_summary,
        "render_inventory": render_inventory,
        **_build_artifact_paths(localization_output, final_artifacts, report_task_name),
        "incremental": {
            "charset": {"hit": results["localization-charset"].hit, "key": results["localization-charset"].key},
            "template_artifacts": {
                "hit": results["template-artifacts"].hit,
                "key": results["template-artifacts"].key,
                "receipt": template_summary,
            },
            "localization_hits": locale_hits,
            "localization_keys": {
                document_id: results[task_name].key for document_id, task_name in sorted(document_tasks.items())
            },
            "localization_misses": len(document_tasks) - locale_hits,
        },
    }


def build(
    project_root: Path,
    profiles: Iterable[str] | None = None,
    *,
    fallback_font: Path | None = None,
    no_cache: bool = False,
    incremental_paths: Iterable[str | os.PathLike[str]] | None = None,
    full: bool = False,
    preview_templates: bool = False,
) -> dict:
    """Build developer artifacts incrementally from one input snapshot.

    A normal invocation selects the existing localization graph from its
    authoritative source marker and lets each task cache decide whether work
    is needed.  ``incremental_paths`` narrows that selection to explicit
    changed paths.  ``full=True`` is reserved for maintenance/bootstrap work
    that intentionally uses the staged complete graph.
    """
    if full and incremental_paths is not None:
        raise ValueError("full build cannot be combined with incremental paths")
    root, font, localization, modules = _layout(project_root)
    prior_registry = _resolve(root, localization.output_dir) / "paratranz-registry.json"
    if prior_registry.is_file():
        prior_preview = json.loads(prior_registry.read_bytes()).get("preview_templates") is True
        if prior_preview != preview_templates:
            full = True
            incremental_paths = None
    elif preview_templates:
        full = True
    fallback = _fallback_font(fallback_font)
    translation_context = _translations(root, localization)
    if full or incremental_paths is not None:
        snapshot = _snapshot(
            root,
            localization,
            fallback,
            localization_source=translation_context[1],
        )
    else:
        snapshot = _snapshot_for_auto_incremental(
            root,
            localization,
            fallback,
            translation_context[1],
        )
    selected_paths = None if full else (
        tuple(incremental_paths) if incremental_paths is not None else None
    )
    return _build(
        root,
        font,
        localization,
        modules,
        snapshot,
        profiles,
        fallback,
        no_cache,
        selected_paths,
        translation_context=translation_context,
        auto_incremental=not full and incremental_paths is None,
        preview_templates=preview_templates,
    )
