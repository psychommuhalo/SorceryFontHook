"""Thin, fail-closed entrypoint for the SorceryFontHook build toolchain."""

from __future__ import annotations

import argparse
import hashlib
import inspect
import json
import os
import pickle
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import uuid
from collections import defaultdict
from datetime import datetime
from pathlib import Path, PurePosixPath
from types import SimpleNamespace
from typing import Any, Iterable, Mapping, Sequence

from packages.packager import release_verify
from packages.packager.ui_strings import compile_ui_strings
from packages.packager.build_contracts import (
    _sha256_file,
    canonical_json_bytes,
    load_font_build_config,
    load_localization_build_config,
    safe_relative,
    sha256_tree,
)
from packages.packager.incremental_tasks import (
    ContentAddressedCache,
    IncrementalTaskGraph,
    LocalizationIdentity,
    TaskResult,
    developer_workspace_root,
    materialize_task,
    localization_identity,
    resolve_authoritative_localization,
)


_REPO_ROOT = Path(__file__).resolve().parents[2]
_FONT_CONFIG = Path("config/font-build.toml")
_LOCALIZATION_CONFIG = Path("config/localization-build.toml")
_LOCALIZATION_SOURCE = Path("localization/source")
_NATIVE_UI = "common/native_ui.json"
_BRANCH_FLUSH_INVENTORY = "body-branch-flush-v1-inventory.json"
_COVERAGE_REPORT = "coverage"
_CACHE_ROOT = Path(".generated/cache/localization-toolchain")
_RELEASE_LOCALIZATION = Path(".generated/release-localization")
_AUTHORITATIVE_CHARSET_TASK = "fonts-authoritative-charset-v1"
_AUTHORITATIVE_CHARSET_MODE = "authoritative-localization/v1"
_TEMPLATE_ARTIFACT_RECEIPT = ".template-artifacts-result.json"
_FINAL_RENDER_INVENTORY = Path("reports/render-inventory")
_DISTANCE_FONT_CACHE_SCHEMA = "distance-fonts-v2"
_DISTANCE_FONT_PROFILE_REPORT = ".distance-profile-report.json"
_DISTANCE_FONT_GENERATOR_PATHS = (
    Path("packages/packager/build_distance_fonts.py"),
    Path("packages/packager/build_profile_fallbacks.py"),
    Path("packages/packager/font_converter/distance.py"),
    Path("packages/packager/font_converter/ktx.py"),
    Path("packages/packager/font_converter/model.py"),
    Path("packages/packager/font_converter/plan.py"),
    Path("packages/packager/font_converter/calibration.py"),
    Path("packages/packager/font_converter/format_profiles/sfhsdf01.py"),
    Path("packages/packager/font_converter/profile_config.py"),
    Path("packages/packager/font_converter/source_font.py"),
)
# ``build`` is an incremental developer entry point.  Automatic selection does
# not use a fake changed path: ``localization/source`` is a real structural
# input, and treating it as a sentinel incorrectly widened every ordinary
# build to the global graph.  ``None`` in the public API means automatic
# selection; ``full=True`` remains the explicit complete-graph mode.


# These labels intentionally describe validation targets, not build modes.  The
# policy is kept independent from ``build``/``package`` so callers can choose a
# narrow check for a set of changed repository paths without changing release
# semantics (or forcing a clean rebuild).
_CHANGED_PATH_CATEGORIES = (
    "python-only",
    "native-source",
    "native-header",
    "release-assets",
)
_CHANGED_PATH_TARGETS = {
    "python-only": "python-localization",
    "native-source": "native-tests",
    "native-header": "native-tests",
    "release-assets": "release-assets",
}
_NATIVE_SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx"}
_NATIVE_HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx", ".inl"}
def _incremental_path_parts(path: str) -> tuple[str, str]:
    """Return a normalized path and its path below the authoritative locale root."""

    normalized = PurePosixPath(path).as_posix()
    prefix = "localization/"
    if normalized.casefold().startswith(prefix):
        # The CLI accepts paths as they appear in a checkout.  The authoritative
        # Localization tree lives beside that checkout, so strip that one
        # conventional directory component for registry matching.
        relative = normalized[len(prefix) :]
    else:
        relative = normalized
    return normalized, relative


def _registry_translation_documents(registry: dict) -> dict[str, tuple[str, ...]]:
    """Map translation-file paths to registry document ids.

    Registry rows are occurrence-addressed; a document can therefore own more
    than one translation file while a file can contribute rows to multiple
    documents.  Keep all owners and let task selection deduplicate them.
    """

    owners: dict[str, set[str]] = {}
    for field in ("entries", "template_owned", "shadowed_entries"):
        rows = registry.get(field, ())
        if not isinstance(rows, list):
            continue
        for row in rows:
            if not isinstance(row, dict):
                continue
            relative = row.get("translation_file")
            document = row.get("document")
            if isinstance(relative, str) and isinstance(document, str):
                owners.setdefault(PurePosixPath(relative).as_posix(), set()).add(document)
    return {
        relative: tuple(sorted(documents))
        for relative, documents in sorted(owners.items())
    }


def _select_incremental_tasks(
    changed_paths: Iterable[str | os.PathLike[str]],
    registry: dict,
    *,
    document_outputs: Mapping[str, tuple[str, ...]] | None = None,
) -> dict[str, object]:
    """Select existing localization graph nodes for a set of changed paths.

    This selector intentionally knows nothing about native test or release
    commands.  A path is executable here only when it is a Python source file
    or an authoritative ``Localization/<translation>.json`` member.  Anything
    else is reported as ``external-target-required`` by the caller instead of
    silently widening to the regular full build.
    """

    policy = changed_path_policy(changed_paths)
    paths = tuple(policy["paths"])
    if not paths:
        raise ValueError("incremental build requires at least one changed path")
    owners = _registry_translation_documents(registry)
    translation_paths = {
        PurePosixPath(value).as_posix()
        for value in registry.get("translation_paths", ())
        if isinstance(value, str)
    }
    selected_documents: set[str] = set()
    global_python = False
    global_structure = False
    unsupported: list[str] = []
    for path in paths:
        normalized, locale_relative = _incremental_path_parts(path)
        if PurePosixPath(normalized).suffix.casefold() == ".py":
            global_python = True
            continue
        # Source documents, template inputs, the frozen branch inventory, and
        # the generated registry are localization graph inputs rather than
        # native/release targets.  A change to any of them invalidates the
        # structural graph; select its existing aggregate nodes below instead
        # of pretending that a document-local task can refresh every layout.
        normalized_folded = normalized.casefold()
        if (
            normalized_folded == "config/paratranz-registry.json"
            or normalized_folded == "localization/source"
            or normalized_folded.startswith("localization/source/")
            or normalized_folded == f"localization/{_BRANCH_FLUSH_INVENTORY}".casefold()
            or normalized_folded == "utf8/模版句"
            or normalized_folded.startswith("utf8/模版句/")
            or normalized_folded == "utf8/完整句"
            or normalized_folded.startswith("utf8/完整句/")
        ):
            global_structure = True
            continue
        # Only files under the conventional authoritative Localization root are
        # accepted as Python localization inputs.  Do not classify arbitrary
        # JSON/data paths as executable localization tasks.
        if normalized.casefold().startswith("localization/"):
            locale_relative = PurePosixPath(locale_relative).as_posix()
            if locale_relative not in translation_paths:
                unsupported.append(path)
                continue
            selected_documents.update(owners.get(locale_relative, ()))
            continue
        unsupported.append(path)
    if unsupported:
        raise ValueError(
            "external-target-required: " + ", ".join(sorted(unsupported))
        )
    if not global_python and not global_structure and not selected_documents:
        raise ValueError("external-target-required: changed path is not mapped to a localization document")

    documents = registry.get("documents", ())
    all_document_ids = tuple(
        sorted(
            item["id"]
            for item in documents
            if isinstance(item, dict) and isinstance(item.get("id"), str)
        )
    )
    if global_python or global_structure:
        selected_documents.update(all_document_ids)
    selected_documents.intersection_update(all_document_ids)
    localization = ["translation-export"]
    localization.extend(f"locale:{document}" for document in sorted(selected_documents))
    # Aggregate nodes are selected only for a global Python change.  Their
    # dependencies intentionally widen execution to every locale document;
    # document-scoped translation edits stay on the selected locale/payload
    # nodes and preserve the existing aggregate baseline.
    global_nodes = global_python or global_structure
    if global_nodes:
        localization.append("template-artifacts")
        localization.append("coverage-report")
        if registry.get("schema") == "sorcery-localization-import-manifest/v3":
            localization.append("export-reports")

    payload_members: set[str] = set()
    if document_outputs:
        for document in selected_documents:
            for relative in document_outputs.get(document, ()):
                try:
                    payload_members.add(
                        PurePosixPath(relative).relative_to("locale/zh").as_posix()
                    )
                except ValueError:
                    continue
    payload = [f"payload:{member}" for member in sorted(payload_members)]
    if payload_members:
        payload.append("payload-manifest")
    return {
        "paths": paths,
        "policy": policy,
        "targets": ("python-localization",),
        "global": global_nodes,
        "documents": tuple(sorted(selected_documents)),
        "localization": tuple(localization),
        "payload": tuple(payload),
        "font": ("localization-charset", _AUTHORITATIVE_CHARSET_TASK),
    }


def _select_auto_incremental_tasks(
    registry: Mapping[str, object],
    *,
    global_structure: bool,
    document_outputs: Mapping[str, tuple[str, ...]] | None = None,
) -> dict[str, object]:
    """Select the graph for a path-less incremental build.

    There is no reliable changed-path signal for a developer invocation that
    simply runs ``build``.  The graph therefore visits each existing document
    task independently; ``ContentAddressedCache.run`` then turns each visit
    into a hit or miss.  This is deliberately not ``run_all``: a miss rebuilds
    only that document (and its payload), while the aggregate template graph
    is added only when the caller has established that structural preparation
    is required (normally the first build or a missing aggregate baseline).
    """

    documents = registry.get("documents", ())
    all_document_ids = tuple(
        sorted(
            item["id"]
            for item in documents
            if isinstance(item, Mapping) and isinstance(item.get("id"), str)
        )
    )
    localization = ["translation-export"]
    localization.extend(f"locale:{document}" for document in all_document_ids)
    if global_structure:
        localization.extend(("template-artifacts", "coverage-report"))
        if registry.get("schema") == "sorcery-localization-import-manifest/v3":
            localization.append("export-reports")

    selected_members: set[str] = set()
    if document_outputs:
        for document in all_document_ids:
            for relative in document_outputs.get(document, ()):
                try:
                    selected_members.add(
                        PurePosixPath(relative).relative_to("locale/zh").as_posix()
                    )
                except ValueError:
                    continue
    payload = [f"payload:{member}" for member in sorted(selected_members)]
    if selected_members:
        payload.append("payload-manifest")
    return {
        "paths": (),
        "policy": {
            "mode": "cache-miss",
            "reason": "automatic incremental selection",
        },
        "targets": ("python-localization",),
        "global": global_structure,
        "documents": all_document_ids,
        "localization": tuple(localization),
        "payload": tuple(payload),
        "font": ("localization-charset", _AUTHORITATIVE_CHARSET_TASK),
    }


def changed_path_policy(changed_paths: Iterable[str | os.PathLike[str]]) -> dict[str, object]:
    """Classify repository-relative paths and return the narrow validation targets.

    This is a pure helper: it performs no filesystem access and is deliberately
    not consulted by :func:`build` or :func:`package`.  Paths are normalized to
    slash-separated, repository-relative form, duplicate entries are removed,
    and the returned target tuple is the minimal deterministic set needed to
    validate the changed categories.

    Unknown extensions are treated as release assets conservatively because
    configuration, scripts, and data files can affect the shipped package.
    Absolute paths and traversal components are rejected rather than resolved
    against the current working directory.
    """

    normalized: set[str] = set()
    for value in changed_paths:
        raw = os.fspath(value)
        if not isinstance(raw, str):
            raise TypeError("changed paths must be path-like strings")
        candidate = raw.replace("\\", "/")
        # Permit one conventional relative prefix, but do not normalize away
        # repeated prefixes or malformed components.  ``PurePosixPath``
        # collapses empty and dot components, so validate the raw slash
        # components before constructing it.
        if candidate.startswith("./"):
            candidate = candidate[2:]
        components = candidate.split("/")
        if (
            not candidate
            or not components
            or any(part in ("", ".", "..") for part in components)
            or any(":" in part for part in components)
        ):
            raise ValueError(f"changed path must be repository-relative: {raw!r}")
        path = PurePosixPath(candidate)
        if not path.parts or path.is_absolute():
            raise ValueError(f"changed path must be repository-relative: {raw!r}")
        normalized.add(path.as_posix())

    categories: dict[str, list[str]] = {name: [] for name in _CHANGED_PATH_CATEGORIES}
    for relative in sorted(normalized):
        path = PurePosixPath(relative)
        suffix = path.suffix.lower()
        if suffix == ".py":
            category = "python-only"
        elif suffix in _NATIVE_SOURCE_SUFFIXES:
            category = "native-source"
        elif suffix in _NATIVE_HEADER_SUFFIXES:
            category = "native-header"
        else:
            category = "release-assets"
        categories[category].append(relative)

    target_names: list[str] = []
    for category in _CHANGED_PATH_CATEGORIES:
        target = _CHANGED_PATH_TARGETS[category]
        if categories[category] and target not in target_names:
            target_names.append(target)
    return {
        "paths": tuple(sorted(normalized)),
        "categories": {name: tuple(categories[name]) for name in _CHANGED_PATH_CATEGORIES},
        "targets": tuple(target_names),
    }


def _auto_incremental_needs_global(
    localization_output: Path,
    font_output: Path,
    registry: Mapping[str, object],
) -> bool:
    """Return whether automatic mode needs to establish a global baseline.

    This is intentionally a small output-presence check, not a source
    snapshot or freshness gate.  Once the baseline exists, document tasks can
    use their normal cache keys independently.  Missing aggregate artifacts
    are the one case where a path-less build must prepare the global graph so
    a first build remains usable.
    """

    if not localization_output.is_dir() or not font_output.is_dir():
        return True
    required = (
        localization_output / "paratranz-registry.json",
        localization_output / "coverage.json",
        # ``write_payload_manifest`` receives the payload task output root and
        # writes the package-relative manifest below ``payload/localization``.
        # The encoded replacement files themselves live one level deeper at
        # ``payload/localization/payload``; including that component here made
        # every automatic invocation believe its baseline was incomplete.
        localization_output / "payload" / "localization" / "install.manifest",
    )
    if any(not path.is_file() for path in required):
        return True
    if registry.get("schema") == "sorcery-localization-import-manifest/v3":
        # A v3 baseline is usable only when all artifacts emitted by the
        # aggregate template/export pass are present.  Checking presence here
        # is a bootstrap check, not a freshness gate: content changes still
        # flow through the normal task keys.  Without these files an automatic
        # invocation could treat a partial directory as complete and never
        # schedule the missing reports/layouts again.
        aggregate_artifacts = (
            localization_output / "coverage.txt",
            localization_output / "runtime-layouts.json",
            localization_output / ".template-artifacts-result.json",
            localization_output / "reports" / "templates.json",
            localization_output / "reports" / "templates.txt",
            localization_output / "reports" / "migration.json",
            localization_output / "reports" / "migration.txt",
            localization_output / "reports" / "diff.json",
            localization_output / "reports" / "diff.txt",
            localization_output / "reports" / "render-inventory.json",
            localization_output / "reports" / "render-inventory.txt",
        )
        if any(not path.is_file() for path in aggregate_artifacts):
            return True
    return False


def _snapshot_for_auto_incremental(
    root: Path,
    font: object,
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

    profile_root = _resolve(root, font.profile_root)
    manifest = getattr(localization_source, "manifest", None)
    snapshot: dict[str, Any] = {
        "font_build_config": _sha256_file(root / _FONT_CONFIG),
        "localization_build_config": _sha256_file(root / _LOCALIZATION_CONFIG),
        "profiles": _font_profile_snapshot(profile_root, font.release_profiles),
        "authoritative_localization": (
            manifest(include_root=True) if callable(manifest) else {}
        ),
        "registry": _sha256_file(_resolve(root, localization.registry_path)),
    }
    if fallback_font is not None:
        snapshot["fallback_font"] = _sha256_file(fallback_font)
    return snapshot


def _load_modules(*, include_fonts: bool = True) -> SimpleNamespace:
    """Import implementation modules lazily so doctor can report dependency errors."""
    from packages.packager.build_localization_charset import collect_translation_characters
    from packages.packager.build_obb_install_payload import (
        encode_payload_member,
        payload_member_inputs,
        prepare_payload,
        verify_payload_source,
        write_payload_manifest,
    )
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

    modules = SimpleNamespace(
        load_manifest=load_manifest,
        load_translation_rows=load_translation_rows,
        build_coverage_report=build_coverage_report,
        build_migration_report=build_migration_report,
        build_translation_diff=build_translation_diff,
        write_report_pair=write_report_pair,
        collect_translation_characters=collect_translation_characters,
        prepare_payload=prepare_payload,
        payload_member_inputs=payload_member_inputs,
        encode_payload_member=encode_payload_member,
        write_payload_manifest=write_payload_manifest,
        verify_payload_source=verify_payload_source,
        load_translation_snapshot=load_translation_snapshot,
        compile_publication_groups=compile_publication_groups,
        rebuild_registry_v3_for_snapshot=rebuild_registry_v3_for_snapshot,
        load_story_documents=load_story_documents,
        export_registry_document=_export_registry_document,
        compile_template_artifacts=_compile_template_artifacts,
    )
    if include_fonts:
        from packages.packager.font_pipeline import build_font_batch, run_font_doctor

        modules.build_font_batch = build_font_batch
        modules.run_font_doctor = run_font_doctor
    return modules


def _registry_document_outputs(registry: dict, document_id: str) -> tuple[str, ...]:
    documents = {item["id"]: item for item in registry.get("documents", [])}
    containers = {item["id"]: item for item in registry.get("containers", [])}
    try:
        document = documents[document_id]
        container = containers[document["container"]]
        stem = Path(container["source_obb"]).stem
    except (KeyError, TypeError) as error:
        raise ValueError(f"invalid registry document: {document_id}") from error
    relative_paths = (
        (document.get("derived_main"), document.get("derived_inkcontent"))
        if document.get("adapter") == "story-reference"
        else (document.get("relative_path"),)
    )
    outputs: list[str] = []
    for relative in relative_paths:
        if not isinstance(relative, str):
            raise ValueError(f"registry document output is invalid: {document_id}")
        safe = PurePosixPath(relative)
        if safe.is_absolute() or any(part in ("", ".", "..") for part in safe.parts):
            raise ValueError(f"registry document output is unsafe: {document_id}")
        outputs.append(PurePosixPath("locale", "zh", stem, *safe.parts).as_posix())
    return tuple(outputs)


def _export_registry_document(
    snapshot: object,
    registry: dict,
    source_root: Path,
    document_id: str,
    output_root: Path,
    *,
    document_inputs=None,
) -> None:
    """Render one registry document without scanning or rebuilding sibling members."""
    for relative, data in _render_registry_document(
        snapshot, registry, source_root, document_id, document_inputs=document_inputs,
    ).items():
        destination = output_root / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(data)


def _render_registry_document(
    snapshot, registry, source_root, document_id, *, document_inputs=None, render_source=None,
) -> dict[str, bytes]:
    from packages.packager.apply import (
        _apply_fight_scene,
        _apply_html_blocks,
        _published_layout_pointers,
        _published_layout_windows,
        apply_changes,
    )
    from packages.packager.story_io import Change, join_story, split_story
    from packages.packager.core import _parse_json_bytes
    from packages.packager.fixed_template_projection import project_fixed_templates
    if document_inputs is None:
        snapshot = project_fixed_templates(snapshot, registry)
        rows = {row.exact_identity: row for row in snapshot.rows}
        entries = [
            entry for category in (registry["entries"], registry.get("template_owned", []))
            for entry in category if entry.get("document") == document_id
        ]
    else:
        rows, entries = document_inputs

    documents = {item["id"]: item for item in registry["documents"]}
    containers = {item["id"]: item for item in registry["containers"]}
    document = documents[document_id]
    container = containers[document["container"]]

    def row_for(entry: dict):
        sentinel = entry.get("original_sentinel")
        if not isinstance(sentinel, dict) or not isinstance(sentinel.get("value"), str):
            raise ValueError(f"registry sentinel is invalid: {document_id}")
        identity = (entry["translation_file"], entry["key"], sentinel["value"])
        try:
            return rows[identity]
        except KeyError as error:
            raise ValueError(f"registry row is missing: {document_id}") from error

    adapter = document["adapter"]
    changes = []
    if render_source is None or adapter == "html-blocks":
        for entry in entries:
            row = row_for(entry)
            changes.append(Change(entry["json_pointer"], row.original, row.translation, row.stage,
                                  entry.get("target_kind", "string")))
    layout_pointers = _published_layout_pointers(entries, rows)
    layout_windows = _published_layout_windows(entries, rows)
    source_tree = container["source_tree"]
    source_base = Path(source_root) / source_tree
    outputs = _registry_document_outputs(registry, document_id)
    if render_source is not None:
        encoded = _render_frozen_locale_document(
            adapter, render_source, changes, rows, layout_pointers, layout_windows,
        )
    elif adapter == "story-reference":
        main_path = source_base / document["derived_main"]
        ink_path = source_base / document["derived_inkcontent"]
        main = _parse_json_bytes(main_path.read_bytes(), str(main_path))
        reference = join_story(main, ink_path.read_bytes())
        apply_changes(
            reference,
            changes,
            layout_managed_pointers=layout_pointers,
            layout_managed_windows=layout_windows,
        )
        rebuilt_main, rebuilt_ink = split_story(reference, main["indexed-content"])
        encoded = (
            json.dumps(rebuilt_main, ensure_ascii=False, separators=(",", ":")).encode("utf-8"),
            rebuilt_ink,
        )
    elif adapter == "html-blocks":
        text = (source_base / document["relative_path"]).read_bytes().decode("utf-8")
        encoded = (_apply_html_blocks(text, changes).encode("utf-8"),)
    elif adapter == "fight-scenes":
        source_path = source_base.joinpath(*PurePosixPath(document["relative_path"]).parts)
        encoded = (_apply_fight_scene(
            source_path, changes,
            layout_managed_pointers=layout_pointers,
            layout_managed_windows=layout_windows,
        ),)
    else:
        source_path = source_base.joinpath(*PurePosixPath(document["relative_path"]).parts)
        value = _parse_json_bytes(source_path.read_bytes(), str(source_path))
        apply_changes(
            value,
            changes,
            layout_managed_pointers=layout_pointers,
            layout_managed_windows=layout_windows,
        )
        encoded = (json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8"),)
    return dict(zip(outputs, encoded, strict=True))


def _freeze_locale_sources(registry, source_root, discovery):
    import marshal

    from packages.packager.apply import _parent
    from packages.packager.core import _document_for, _parse_json_bytes
    from packages.packager.primitives import _pointer_tokens, resolve_pointer
    from packages.packager.story_io import join_story

    stories = {_document_for(route).id: source for route, (source, _) in discovery.items()}
    containers = {item["id"]: item for item in registry["containers"]}
    entries_by_document = defaultdict(list)
    for collection in ("entries", "template_owned"):
        for entry in registry.get(collection, ()):
            entries_by_document[entry["document"]].append(entry)
    result = {}
    for document in registry["documents"]:
        base = source_root / containers[document["container"]]["source_tree"]
        adapter = document["adapter"]
        if adapter == "story-reference":
            path = base / document["derived_main"]
            main = _parse_json_bytes(path.read_bytes(), str(path))
            value = stories.get(document["id"])
            if value is None:
                value = join_story(main, (base / document["derived_inkcontent"]).read_bytes())
            source = (value, main["indexed-content"])
        else:
            path = base / document["relative_path"]
            original = path.read_bytes()
            if adapter == "html-blocks":
                source = original.decode("utf-8")
            else:
                value = _parse_json_bytes(original, str(path))
                source = (
                    (value, original, json.dumps(value, ensure_ascii=False, separators=(",", ":")))
                    if adapter == "fight-scenes" else value
                )
        slots = []
        if adapter != "html-blocks":
            for entry in entries_by_document[document["id"]]:
                kind = entry.get("target_kind", "string")
                if kind not in {"string", "display-name"}:
                    continue
                pointer = entry["json_pointer"]
                original = entry["original_sentinel"]["value"]
                if kind == "display-name":
                    parent, key = _parent(value, pointer)
                    if not isinstance(parent, dict) or key != original or key not in parent:
                        raise ValueError(f"display-name mismatch at {pointer}")
                    continue
                if resolve_pointer(value, pointer) != original:
                    raise ValueError(f"original mismatch at {pointer}")
                current = value
                path = []
                for token in _pointer_tokens(pointer):
                    key = int(token) if isinstance(current, list) else token
                    path.append(key)
                    current = current[key]
                slots.append(((entry["translation_file"], entry["key"], original), pointer, tuple(path)))
        result[document["id"]] = marshal.dumps(source), tuple(slots)
    return result


def _render_frozen_locale_document(adapter, source, changes, rows, layout_pointers, layout_windows):
    import marshal

    from packages.packager.apply import _apply_html_blocks, remove_structured_cjk_glue_spaces
    from packages.packager.core import effective_text_stage
    from packages.packager.story_io import split_story

    encoded_source, slots = source
    value = marshal.loads(encoded_source)
    if adapter == "html-blocks":
        return (_apply_html_blocks(value, changes).encode("utf-8"),)
    if adapter == "story-reference":
        value, indexed_content = value
    elif adapter == "fight-scenes":
        value, original, before = value
    published = False
    proper = False
    space_pointers = set()
    for identity, pointer, path in slots:
        row = rows[identity]
        if effective_text_stage(row.translation, row.stage) <= 0:
            continue
        if not path:
            raise ValueError("the document root cannot be replaced")
        parent = value
        for key in path[:-1]:
            parent = parent[key]
        parent[path[-1]] = row.translation
        published = True
        if row.translation == " ":
            space_pointers.add(pointer)
        if adapter == "fight-scenes" and pointer in {"/name", "/possessive"}:
            proper |= bool(row.translation.strip() and row.translation != row.original)
    if published:
        remove_structured_cjk_glue_spaces(
            value, layout_managed_pointers=layout_pointers, layout_managed_windows=layout_windows,
            space_pointers=space_pointers,
        )
    if adapter == "story-reference":
        main, ink = split_story(value, indexed_content)
        return json.dumps(main, ensure_ascii=False, separators=(",", ":")).encode("utf-8"), ink
    if proper:
        value["proper"] = True
    encoded = json.dumps(value, ensure_ascii=False, separators=(",", ":"))
    return (original if adapter == "fight-scenes" and before == encoded else encoded.encode("utf-8"),)


def _compile_template_artifacts(
    snapshot: object,
    registry: dict,
    source_root: Path,
    output_root: Path,
    *,
    registry_sha256: str | None = None,
    export_inputs: object | None = None,
    runtime_only: bool = False,
    source_discovery=None,
) -> object:
    from packages.packager.render_inventory import build_final_render_inventory
    from packages.packager.template_compiler import (
        build_template_report,
        compile_publication_groups,
        write_report_pair,
        write_runtime_layouts,
    )

    compilation = compile_publication_groups(
        snapshot, registry, source_root, preview_templates=registry.get("preview_templates") is True,
        source_discovery=source_discovery,
    )
    registry_digest = registry_sha256 or hashlib.sha256(canonical_json_bytes(registry)).hexdigest()
    receipt = write_runtime_layouts(
        output_root / "runtime-layouts.json", compilation, registry_digest
    )
    if runtime_only:
        return receipt
    write_report_pair(
        output_root / "reports" / "templates",
        build_template_report(registry, compilation),
    )
    emitted_layouts = getattr(receipt, "emitted_layouts", None)
    layouts = getattr(emitted_layouts, "layouts", None)
    if not isinstance(layouts, tuple):
        raise ValueError("runtime layout writer did not return an emission receipt")
    identities = [
        {
            "layout_id": layout.layout_id,
            "backend": layout.backend,
            "document_id": layout.document_id,
            "source_pointer": layout.source_pointer,
            "window": list(layout.window) if layout.window is not None else None,
            "source_fingerprint": layout.source_fingerprint,
        }
        for layout in layouts
    ]
    artifact_result: dict[str, object] = {"emitted_layouts": identities}
    if export_inputs is not None:
        render_inventory_inputs = getattr(export_inputs, "render_inventory_inputs", None)
        if render_inventory_inputs is None:
            raise ValueError("missing authoritative render inventory inputs")
        final_inventory = build_final_render_inventory(
            render_inventory_inputs, emitted_layouts
        )
        final_report = final_inventory.to_report()
        write_report_pair(output_root / _FINAL_RENDER_INVENTORY, final_report)
        artifact_result["render_inventory"] = final_report
    (output_root / _TEMPLATE_ARTIFACT_RECEIPT).write_bytes(
        canonical_json_bytes(artifact_result)
    )
    return receipt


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
        directories = (root / "utf8/模版句", root / "utf8/完整句")
    else:
        directories = (developer_workspace_root(root) / "Localization",)
    rows = next((json.loads(path.read_bytes()) for directory in directories
                 if (path := directory / _NATIVE_UI).is_file()), [])
    dictionary, rejected = compile_ui_strings(rows, preview_templates=preview_templates)
    for item in rejected:
        print(f"{_NATIVE_UI}: {item}", file=sys.stderr)
    return dictionary


def _translations(
    project_root: Path, localization: object
) -> tuple[Path, LocalizationIdentity]:
    configured = Path(localization.paratranz_root)
    if configured == Path("utf8"):
        from packages.packager.release_inputs import load_release_inputs, write_snapshot
        registry = json.loads(_resolve(project_root, localization.registry_path).read_bytes())
        inputs = load_release_inputs(project_root / configured, registry=registry)
        digest = hashlib.sha256((inputs.templates.canonical_sha256 + inputs.fallback.canonical_sha256).encode()).hexdigest()
        prepared = project_root / ".generated" / "release-inputs" / digest
        write_snapshot(_obb_translation_snapshot(inputs.effective), prepared / "effective")
        write_snapshot(inputs.templates, prepared / "Localization" / "模版句")
        write_snapshot(inputs.fallback, prepared / "Localization" / "完整句")
        identity = localization_identity(prepared / "effective")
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


def _sha256_files(root: Path, relatives: Iterable[str]) -> str:
    """Digest a stable set of files by path and raw bytes in one stream.

    This is used for graph inputs that span several files.  Feeding one
    per-file SHA-256 into a second digest makes a hash-of-hashes and performs
    needless intermediate work; the relative path and file bytes are already
    sufficient content identity for the task key.
    """

    digest = hashlib.sha256()
    for relative in sorted(relatives, key=lambda value: value.encode("utf-8")):
        path = root.joinpath(*PurePosixPath(relative).parts)
        if not path.is_file():
            raise ValueError(f"snapshot input is not a file: {path}")
        digest.update(relative.encode("utf-8"))
        digest.update(b"\0")
        with path.open("rb") as source:
            for chunk in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(chunk)
        digest.update(b"\0")
    return digest.hexdigest()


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


def _write_export_snapshot(output: Path, snapshot: object) -> None:
    """Materialize the exporter-owned 67-file snapshot without rereading Localization."""

    relative_paths = getattr(snapshot, "relative_paths", None)
    rows = getattr(snapshot, "rows", None)
    if not isinstance(relative_paths, tuple) or not isinstance(rows, tuple):
        raise ValueError("template export output snapshot is invalid")
    by_relative: dict[str, list[object]] = {relative: [] for relative in relative_paths}
    if len(by_relative) != len(relative_paths):
        raise ValueError("template export output snapshot has duplicate paths")
    for row in rows:
        relative = getattr(row, "relative_path", None)
        if relative not in by_relative:
            raise ValueError("template export output snapshot row escapes its paths")
        record = {
            "key": getattr(row, "key", None),
            "original": getattr(row, "original", None),
            "translation": getattr(row, "translation", None),
            "stage": getattr(row, "stage", None),
        }
        context = getattr(row, "context", None)
        if context is not None:
            record["context"] = context
        if not isinstance(record["key"], str) or not isinstance(record["original"], str):
            raise ValueError("template export output snapshot row is invalid")
        if not isinstance(record["translation"], str) or type(record["stage"]) is not int:
            raise ValueError("template export output snapshot row is invalid")
        if context is not None and not isinstance(context, str):
            raise ValueError("template export output snapshot row is invalid")
        by_relative[relative].append(record)
    for relative in sorted(by_relative):
        safe = PurePosixPath(relative)
        if safe.is_absolute() or any(part in ("", ".", "..") for part in safe.parts):
            raise ValueError("template export output snapshot path is unsafe")
        destination = output.joinpath("paratranz", *safe.parts)
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_text(
            json.dumps(by_relative[relative], ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )


def _is_reparse_point(path: Path) -> bool:
    metadata = os.lstat(path)
    return stat.S_ISLNK(metadata.st_mode) or bool(
        getattr(metadata, "st_file_attributes", 0) & 0x400
    )


def _font_profile_snapshot(profile_root: Path, release_profiles: Iterable[str]) -> str:
    from packages.packager.font_converter.converter import _input_paths
    from packages.packager.font_converter.profile_config import _load_profile, profile_input_name

    digest = hashlib.sha256()
    seen = set()
    for name in release_profiles:
        profile = Path(profile_root) / name
        if not profile.exists():
            digest.update(name.encode("utf-8"))
            digest.update(b"\0missing\0")
            continue
        config = _load_profile(profile)
        for path in _input_paths(config):
            relative = profile_input_name(config.directory, path)
            if relative in {"characters.txt", "../../font-shared/characters.txt"}:
                continue
            digest.update(name.encode("utf-8"))
            digest.update(b"/")
            digest.update(relative.encode("utf-8"))
            digest.update(b"\0")
            if path not in seen:
                with path.open("rb") as source:
                    for chunk in iter(lambda: source.read(1024 * 1024), b""):
                        digest.update(chunk)
                seen.add(path)
            digest.update(b"\0")
    return digest.hexdigest()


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


def _snapshot(
    root: Path,
    font: object,
    localization: object,
    fallback_font: Path | None = None,
    *,
    localization_source: LocalizationIdentity | None = None,
) -> dict[str, Any]:
    """Capture every mutable build input before any output is published."""
    profile_root = _resolve(root, font.profile_root)
    if localization_source is None:
        _, localization_source = _translations(root, localization)
    snapshot = {
        "font_build_config": _sha256_file(root / _FONT_CONFIG),
        "localization_build_config": _sha256_file(root / _LOCALIZATION_CONFIG),
        "profiles": _font_profile_snapshot(profile_root, font.release_profiles),
        "authoritative_localization": localization_source.manifest(include_root=True),
        "registry": _sha256_file(_resolve(root, localization.registry_path)),
        **_localization_source_snapshot(root),
    }
    if fallback_font is not None:
        snapshot["fallback_font"] = _sha256_file(fallback_font)
    return snapshot


def _assert_snapshot(
    root: Path,
    font: object,
    localization: object,
    expected: dict[str, Any],
    fallback_font: Path | None = None,
    *,
    localization_source: LocalizationIdentity | None = None,
) -> None:
    """Compatibility shim for callers of the old end-of-build freshness gate.

    The build consumes the inputs it reads while constructing each staged
    task.  Re-reading every source, font, and translation tree after each
    stage made a normal translation refresh fail when an editor updated a
    file during the build, without improving the staged/atomic publication
    guarantees.  Keep the symbol for external callers and older tests, but do
    not rescan or reject a build based on a changed input.
    """
    del root, font, localization, expected, fallback_font, localization_source


def _require_valid_coverage(report: dict) -> None:
    if report.get("valid") is not True:
        raise ValueError("coverage report is invalid")


def _require_valid_font_report(report: dict) -> None:
    if report.get("status") != "ok":
        raise ValueError("font doctor failed")


def _final_template_artifacts(
    localization_root: Path, *, require_render_inventory: bool
) -> tuple[dict[str, object], dict[str, object] | None, dict[str, str]]:
    """Load retained template evidence after task materialization."""

    receipt_path = localization_root / _TEMPLATE_ARTIFACT_RECEIPT
    if not receipt_path.is_file():
        if require_render_inventory:
            raise ValueError("template artifacts omitted the final render inventory receipt")
        return {"emitted_layouts": []}, None, {}
    try:
        receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError("template artifacts receipt is invalid") from error
    if not isinstance(receipt, dict) or not isinstance(receipt.get("emitted_layouts"), list):
        raise ValueError("template artifacts receipt is invalid")
    if not require_render_inventory:
        return receipt, None, {}

    report_path = localization_root / _FINAL_RENDER_INVENTORY.with_suffix(".json")
    report_text_path = localization_root / _FINAL_RENDER_INVENTORY.with_suffix(".txt")
    final_report = receipt.get("render_inventory")
    if not isinstance(final_report, dict) or not report_path.is_file() or not report_text_path.is_file():
        raise ValueError("template artifacts omitted the final render inventory report")
    try:
        persisted_report = json.loads(report_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError("final render inventory report is invalid") from error
    if persisted_report != final_report:
        raise ValueError("final render inventory receipt does not match its report")
    return receipt, final_report, {
        "template_artifacts_receipt": str(receipt_path),
        "render_inventory_report": str(report_path),
        "render_inventory_text_report": str(report_text_path),
    }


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
    profiles: Iterable[str] | None = None,
    *, preview_templates: bool = False,
) -> dict:
    selected = _selected_profiles(font.release_profiles, profiles)
    coverage = _coverage(root, localization, modules, preview_templates=preview_templates)
    _require_valid_coverage(coverage)
    translations, _ = _translations(root, localization)
    with tempfile.TemporaryDirectory(prefix=".sorcery-doctor-") as temporary:
        character_source = Path(temporary) / "characters.txt"
        character_source.write_bytes(
            _translation_character_bytes(translations, modules, _native_ui_dictionary(root, localization, preview_templates))
        )
        font_report = modules.run_font_doctor(
            _resolve(root, font.profile_root),
            profiles=selected,
            config_path=root / _FONT_CONFIG,
            character_source_override=character_source,
        )
    _require_valid_font_report(font_report)
    return {
        "status": "ok",
        "profiles": list(selected),
        "coverage": coverage,
        "fonts": font_report,
    }


def doctor(project_root: Path) -> dict:
    """Run all read-only configuration, coverage, and font coverage checks."""
    root, font, localization, modules = _layout(project_root)
    return _doctor(root, font, localization, modules)


def _files_are_identical(left: Path, right: Path) -> bool:
    """Compare regular-file bytes directly, without introducing a hash pass."""

    if left.stat().st_size != right.stat().st_size:
        return False
    with left.open("rb") as left_stream, right.open("rb") as right_stream:
        while True:
            left_chunk = left_stream.read(1024 * 1024)
            right_chunk = right_stream.read(len(left_chunk))
            if left_chunk != right_chunk:
                return False
            if not left_chunk:
                return True


def _publish_directories(pairs: Iterable[tuple[Path, Path]]) -> None:
    """Promote a complete staged build, restoring every old directory on error."""
    prepared = tuple((Path(staged), Path(output).resolve(strict=False)) for staged, output in pairs)
    if not prepared or len({output for _, output in prepared}) != len(prepared):
        raise ValueError("staged publish destinations must be unique")
    backups: list[tuple[Path, Path]] = []
    published: list[tuple[Path, Path]] = []
    try:
        for staged, output in prepared:
            if not staged.is_dir():
                raise ValueError(f"staged output is missing: {staged}")
            output.parent.mkdir(parents=True, exist_ok=True)
            if output.exists() and not output.is_dir():
                raise ValueError(f"build output is not a directory: {output}")
            if output.exists():
                backup = output.with_name(f".{output.name}.{uuid.uuid4().hex}.previous")
                os.replace(output, backup)
                backups.append((output, backup))
            os.replace(staged, output)
            published.append((staged, output))
    except BaseException:
        for _, output in reversed(published):
            if output.exists():
                shutil.rmtree(output, ignore_errors=True)
        for output, backup in reversed(backups):
            if backup.exists() and not output.exists():
                os.replace(backup, output)
        raise
    else:
        for _, backup in backups:
            if backup.exists():
                shutil.rmtree(backup)


def _publish_incremental_overlays(
    pairs: Iterable[tuple[Path, Path]],
) -> None:
    """Commit staged incremental files with rollback on the first failure.

    Incremental builds must retain the untouched files in the existing output
    roots, so replacing an entire directory would both be unnecessarily costly
    and disturb their timestamps.  We therefore prepare every selected task in
    an isolated overlay, validate the complete destination set, and then swap
    files one by one while retaining sibling backups until the transaction
    succeeds.  A failure restores every destination that was already swapped.
    """

    overlays = tuple((Path(source), Path(destination)) for source, destination in pairs)
    if not overlays:
        raise ValueError("incremental publish requires at least one overlay")
    publications: list[tuple[Path, Path]] = []
    seen_destinations: set[Path] = set()
    for source_root, destination_root in overlays:
        if not source_root.is_dir():
            raise ValueError(f"incremental staged output is missing: {source_root}")
        if destination_root.exists() and not destination_root.is_dir():
            raise ValueError(f"incremental output root is not a directory: {destination_root}")
        for source in sorted(
            (entry for entry in source_root.rglob("*") if entry.is_file()),
            key=lambda entry: entry.relative_to(source_root).as_posix(),
        ):
            relative = source.relative_to(source_root)
            destination = destination_root.joinpath(*relative.parts)
            if destination in seen_destinations:
                raise ValueError(f"incremental staged outputs overlap: {destination}")
            seen_destinations.add(destination)
            publications.append((source, destination))

    # Validate all destination parent chains before the first write.  This
    # catches an existing junction/symlink and avoids a partial commit for the
    # common unsafe-path failures.
    for _, destination in publications:
        parent = destination.parent
        while True:
            if parent.exists() and _is_reparse_point(parent):
                raise ValueError(f"incremental output destination is a reparse point: {parent}")
            if parent == parent.parent:
                break
            parent = parent.parent
        if destination.exists():
            if _is_reparse_point(destination):
                raise ValueError(f"incremental output destination is a reparse point: {destination}")
            if not destination.is_file():
                raise ValueError(f"incremental output destination is not a file: {destination}")

    swapped: list[tuple[Path, Path | None]] = []
    current: tuple[Path, Path | None] | None = None
    try:
        for source, destination in publications:
            destination.parent.mkdir(parents=True, exist_ok=True)
            if _is_reparse_point(destination.parent):
                raise ValueError(
                    f"incremental output destination is a reparse point: {destination.parent}"
                )
            backup: Path | None = None
            if destination.exists():
                if _is_reparse_point(destination):
                    raise ValueError(
                        f"incremental output destination is a reparse point: {destination}"
                    )
                # A cache hit can still materialize an overlay whose bytes are
                # already present in the developer output.  Leave that file
                # in place so its mtime (and any other filesystem metadata)
                # remains untouched, and avoid creating a needless backup.
                if _files_are_identical(source, destination):
                    continue
                backup = destination.with_name(
                    f".{destination.name}.{uuid.uuid4().hex}.previous"
                )
                os.replace(destination, backup)
            current = (destination, backup)
            descriptor, temporary_name = tempfile.mkstemp(
                prefix=f".{destination.name}.", suffix=".tmp", dir=destination.parent
            )
            os.close(descriptor)
            try:
                shutil.copy2(source, temporary_name)
                os.replace(temporary_name, destination)
            except BaseException:
                try:
                    os.unlink(temporary_name)
                except FileNotFoundError:
                    pass
                if backup is not None and backup.exists() and not destination.exists():
                    os.replace(backup, destination)
                current = None
                raise
            swapped.append((destination, backup))
            current = None
    except BaseException:
        if current is not None:
            destination, backup = current
            if destination.exists():
                try:
                    destination.unlink()
                except IsADirectoryError:
                    shutil.rmtree(destination, ignore_errors=True)
            if backup is not None and backup.exists() and not destination.exists():
                os.replace(backup, destination)
        for destination, backup in reversed(swapped):
            if destination.exists():
                try:
                    destination.unlink()
                except IsADirectoryError:
                    shutil.rmtree(destination, ignore_errors=True)
            if backup is not None and backup.exists() and not destination.exists():
                os.replace(backup, destination)
        raise
    else:
        for _, backup in swapped:
            if backup is not None and backup.exists():
                backup.unlink()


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
    """Build registry-v3 outputs through real document and payload task nodes."""

    if incremental_paths is not None:
        incremental_paths = tuple(incremental_paths)
    selected = _selected_profiles(font.release_profiles, profiles)
    localization_output = _resolve(root, _RELEASE_LOCALIZATION if release_package else localization.output_dir)
    font_output = _resolve(root, font.output_dir)
    prepared = _prepare_localization_inputs(
        root, font, localization, modules, snapshot, translation_context,
        localization_output, font_output, fallback_font,
        auto_incremental=auto_incremental, preview_templates=preview_templates,
        no_cache=no_cache,
    )
    translations, localization_source, registry, registry_bytes, translation_snapshot, export_inputs, auto_global, snapshot = prepared
    cache = ContentAddressedCache(_resolve(root, _CACHE_ROOT), f"v{getattr(localization, 'schema_version', 1)}")
    graph, document_tasks, document_outputs, report_task_name = _configure_localization_tasks(
        root, modules, snapshot, translations, localization_source, registry, registry_bytes,
        translation_snapshot, export_inputs, cache, no_cache=no_cache,
        ui_dictionary=_native_ui_dictionary(root, localization, preview_templates),
    )
    return _execute_build_tasks(
        root, font, modules, snapshot, localization_source, registry, registry_bytes,
        graph, document_tasks, document_outputs, report_task_name,
        localization_output, font_output, selected, fallback_font, cache,
        auto_incremental=auto_incremental, auto_global=auto_global,
        incremental_paths=incremental_paths, no_cache=no_cache,
        release_package=release_package, require_render_inventory=export_inputs is not None,
    )


_STRUCTURAL_CACHE_MODULES = (
    "packages/packager/registry_v3.py",
    "packages/packager/fixed_template_projection.py",
    "packages/packager/structured_templates.py",
    "packages/packager/source_order.py",
    "packages/packager/branch_flush.py",
    "packages/packager/release_inputs.py",
    "packages/packager/core.py",
)


def _structural_registry_cache_key(
    root: Path,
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
    root, font, localization, modules, snapshot, translation_context,
    localization_output, font_output, fallback_font, *, auto_incremental, preview_templates,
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
        "prepare_payload",
        "payload_member_inputs",
        "encode_payload_member",
        "write_payload_manifest",
        "verify_payload_source",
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
    auto_global = auto_incremental and _auto_incremental_needs_global(
        localization_output, font_output, registry
    )
    if auto_global:
        # Automatic mode starts with the light snapshot.  Only a missing
        # baseline requires the source/branch inventory to be walked.
        snapshot = {
            **snapshot,
            **_snapshot(
                root,
                font,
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
                    root, snapshot, registry_bytes, translation_snapshot, preview_templates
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
            from packages.packager.fixed_template_projection import bind_fixed_templates, project_fixed_templates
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
                    tmp_cache.write_bytes(pickle.dumps((registry, fixed_warnings, cached_registry_digest), protocol=pickle.HIGHEST_PROTOCOL))
                    os.replace(tmp_cache, structural_cache_path)
                    for stale in structural_cache_path.parent.glob("*.pkl"):
                        if stale != structural_cache_path:
                            stale.unlink(missing_ok=True)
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
    translation_snapshot, export_inputs, cache, *, no_cache, ui_dictionary, locale_update_only=False,
    source_discovery=None,
):
    export_snapshot_sha256 = _snapshot_canonical_sha256(
        translation_snapshot,
        "template export output snapshot" if export_inputs is not None else "translation snapshot",
    )
    export_input_snapshot_sha256 = _snapshot_canonical_sha256(
        getattr(export_inputs, "input_snapshot", translation_snapshot),
        "template export input snapshot" if export_inputs is not None else "translation snapshot",
    )
    cached_digest = registry.pop("_cached_canonical_sha256", None)
    registry_digest = (
        cached_digest if (registry_bytes is None and isinstance(cached_digest, str))
        else (_canonical_registry_sha256(registry) if registry_bytes is None
              else hashlib.sha256(registry_bytes).hexdigest())
    )

    entries_by_document = defaultdict(list)
    files_by_document = defaultdict(set)
    for field in ("entries", "template_owned", "shadowed_entries"):
        for item in registry.get(field, []):
            if isinstance(item, dict):
                if field != "shadowed_entries":
                    entries_by_document[item.get("document")].append(item)
                if isinstance(item.get("translation_file"), str):
                    files_by_document[item.get("document")].add(item["translation_file"])
    projected_rows = None
    projector_sha256 = _sha256_file(_REPO_ROOT / "packages/packager/fixed_template_projection.py")
    translation_hashes_by_set = {}
    documents = registry.get("documents")
    if not isinstance(documents, list):
        raise ValueError("localization registry documents must be an array")
    document_tasks: dict[str, str] = {}
    document_outputs: dict[str, tuple[str, ...]] = {}
    output_owners: dict[str, str] = {}
    graph = IncrementalTaskGraph(cache, no_cache=no_cache)

    def export_snapshot(output: Path, _dependencies: dict) -> None:
        if not locale_update_only:
            _write_export_snapshot(output, translation_snapshot)
            (output / "paratranz-registry.json").write_bytes(registry_bytes)
        (output / "ui-strings.json").write_bytes(canonical_json_bytes(ui_dictionary))

    graph.add(
        "translation-export",
        {
            "native_ui": ui_dictionary,
            "locale_update_only": locale_update_only,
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
        document_outputs[document_id] = outputs
        translation_files = tuple(sorted(files_by_document[document_id]))
        if isinstance(translations, Path) and translation_files not in translation_hashes_by_set:
            translation_hashes_by_set[translation_files] = _sha256_files(translations, translation_files)

        def export_document(
            output: Path,
            _dependencies: dict,
            *,
            selected_document: str = document_id,
        ) -> None:
            nonlocal projected_rows
            kwargs = {}
            if modules.export_registry_document is _export_registry_document:
                if projected_rows is None:
                    from packages.packager.fixed_template_projection import project_fixed_templates

                    projected = project_fixed_templates(translation_snapshot, registry)
                    projected_rows = {row.exact_identity: row for row in projected.rows}
                kwargs["document_inputs"] = (projected_rows, entries_by_document[selected_document])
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
                "translations": translation_hashes_by_set.get(translation_files),
                "frozen_branch_inventory_sha256": snapshot.get("branch_flush_inventory"),
                "export_input_snapshot_sha256": export_input_snapshot_sha256,
                "export_output_snapshot_sha256": export_snapshot_sha256,
                "whitespace_rules": "structured-cjk/v3",
                "fixed_template_projector_sha256": projector_sha256,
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
        if locale_update_only and "runtime_only" in parameters:
            kwargs["runtime_only"] = True
        if source_discovery and "source_discovery" in parameters:
            kwargs["source_discovery"] = source_discovery
        modules.compile_template_artifacts(
            translation_snapshot, registry, _source_root(root), output, **kwargs
        )

    graph.add(
        "template-artifacts",
        {
            "authoritative_localization": localization_source.digest,
            "runtime_only": locale_update_only,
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

    if not locale_update_only:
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
    if export_inputs is not None and not locale_update_only:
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
    return graph, document_tasks, document_outputs, report_task_name


def _build_bitmap_fonts(root, font, modules, snapshot, selected, fallback_font,
                        characters, staged_fonts, cache, *, no_cache):
    from packages.packager.font_pipeline import _tool_source_hash

    report_name = ".font-task-result.json"

    def build_fonts(output: Path) -> None:
        with tempfile.TemporaryDirectory(prefix=".font-fallbacks-", dir=output.parent) as fallback_dir:
            report = modules.build_font_batch(
                _resolve(root, font.profile_root), output, profiles=selected,
                config_path=root / _FONT_CONFIG, fallback_font=fallback_font,
                allow_staging_output=True, character_source_override=characters,
                generated_fallback_dir=Path(fallback_dir) if fallback_font else None,
                use_cache=False,
            )
        _require_valid_font_report(report)
        (output / report_name).write_bytes(canonical_json_bytes(report))

    result = cache.run(
        _AUTHORITATIVE_CHARSET_TASK,
        {"charset_mode": _AUTHORITATIVE_CHARSET_MODE,
         "characters_sha256": _sha256_file(characters),
         "fallback_font": snapshot.get("fallback_font"),
         "font_build_config": snapshot.get("font_build_config"),
         "profiles": snapshot.get("profiles"),
         "selected_profiles": list(selected),
         "converter_sha256": _tool_source_hash()},
        build_fonts, no_cache=no_cache,
    )
    materialize_task(result, staged_fonts)
    receipt = staged_fonts / report_name
    report = json.loads(receipt.read_text(encoding="utf-8"))
    receipt.unlink()
    report["cache"] = "hit" if result.hit else "miss"
    return report, result


def _execute_build_tasks(
    root, font, modules, snapshot, localization_source, registry, registry_bytes,
    graph, document_tasks, document_outputs, report_task_name,
    localization_output, font_output, selected, fallback_font, cache, *,
    auto_incremental, auto_global, incremental_paths, no_cache, release_package,
    require_render_inventory,
):
    registry_digest = hashlib.sha256(registry_bytes).hexdigest()

    def run_incremental(selection: dict[str, object]) -> dict[str, object]:
        """Run and materialize only selected localization graph nodes.

        The graph still supplies dependency keys and cache verification, but no
        ``run_all`` call is made.  Existing output roots are treated as the
        baseline for untouched documents and payload members; missing baselines
        fail closed rather than silently producing a partial build.
        """

        allow_missing_outputs = bool(selection.get("global"))
        for output, label in (
            (localization_output, "localization"),
            (font_output, "font"),
        ):
            if output.exists() and not output.is_dir():
                raise ValueError(f"incremental {label} output is not a directory")
            if not output.exists() and not allow_missing_outputs:
                raise ValueError(
                    f"incremental build requires an existing {label} output directory"
                )
        localization_names = tuple(selection.get("localization", ()))
        payload_names = tuple(selection.get("payload", ()))
        font_names = tuple(selection.get("font", ()))
        # Build every selected node in an isolated overlay first.  The output
        # roots are touched only after all graph nodes and payload checks
        # succeed; this keeps incremental execution transactional while
        # retaining untouched baseline files in place.
        incremental_staging = Path(
            tempfile.mkdtemp(prefix=".sorcery-incremental-", dir=root)
        )
        staged_localization = incremental_staging / "localization"
        staged_fonts = incremental_staging / "fonts"
        staged_localization.mkdir()
        staged_fonts.mkdir()
        try:
            localization_results: dict[str, TaskResult] = {}
            executed_localization_names = list(localization_names)
            for name in localization_names:
                if name not in graph._tasks:
                    raise ValueError(f"incremental localization task is unavailable: {name}")
                localization_results[name] = graph.run(name)
                materialize_task(localization_results[name], staged_localization)

            # A changed translation invalidates the aggregate artifacts even
            # when the caller selected only its document task.  Automatic mode
            # intentionally avoids running these expensive nodes on a cache
            # hit, so promote them only after a translation/export miss.  Use a
            # shared dependency-result map to avoid resolving every sibling
            # document twice when both aggregate nodes are needed.
            translation_miss = any(
                name == "translation-export" or name.startswith("locale:")
                for name, result in localization_results.items()
                if not result.hit
            )
            if auto_incremental and translation_miss:
                aggregate_results = dict(localization_results)
                for name in ("template-artifacts", "coverage-report", "export-reports"):
                    if name not in graph._tasks or name in localization_results:
                        continue
                    result = graph._run(name, aggregate_results, set())
                    localization_results[name] = result
                    executed_localization_names.append(name)
                    materialize_task(result, staged_localization)

            if "localization-charset" in font_names:
                if "localization-charset" not in graph._tasks:
                    raise ValueError("incremental localization charset task is unavailable")
                localization_results["localization-charset"] = graph.run(
                    "localization-charset"
                )
                materialize_task(
                    localization_results["localization-charset"], staged_localization
                )

            character_count = None
            character_count_path = staged_localization / ".character-count.json"
            if "localization-charset" in font_names:
                if not character_count_path.is_file():
                    raise ValueError("incremental charset task did not produce a character count")
                try:
                    character_count = json.loads(
                        character_count_path.read_text(encoding="utf-8")
                    )["count"]
                except (OSError, UnicodeDecodeError, json.JSONDecodeError, KeyError, TypeError):
                    raise ValueError("incremental charset task produced an invalid character count")
                character_count_path.unlink()

            # Build a complete member index for manifest baseline validation.
            # Only selected members receive graph execution; untouched members
            # point at their already-materialized locale/payload files.
            all_members: dict[str, tuple[str, str]] = {}
            for document_id, outputs in document_outputs.items():
                for relative in outputs:
                    member = PurePosixPath(relative).relative_to("locale/zh").as_posix()
                    all_members[member] = (document_id, relative)
            selected_members = {
                name.removeprefix("payload:")
                for name in payload_names
                if name.startswith("payload:")
            }
            if selected_members:
                payload_context = modules.prepare_payload(
                    _game_root(root), tuple(sorted(all_members))
                )
                payload_graph = IncrementalTaskGraph(cache, no_cache=no_cache)
                payload_task_names: dict[str, str] = {}
                payload_outputs: dict[str, str] = {}
                payload_sources: dict[str, tuple[TaskResult, str]] = {}
                for member in sorted(selected_members):
                    try:
                        document_id, locale_relative = all_members[member]
                        locale_result = localization_results[document_tasks[document_id]]
                    except KeyError as error:
                        raise ValueError(
                            f"incremental payload member has no selected locale task: {member}"
                        ) from error
                    task_name = f"payload:{member}"
                    payload_task_names[member] = task_name
                    payload_sources[member] = (locale_result, locale_relative)
                    member_inputs = modules.payload_member_inputs(payload_context, member)
                    policy_name = member_inputs["policy"]
                    payload_relative = PurePosixPath(
                        "payload", "localization", "payload", member + "." + policy_name
                    ).as_posix()
                    payload_outputs[member] = payload_relative

                    def encode_member(
                        output: Path,
                        _dependencies: dict,
                        *,
                        selected_member: str = member,
                        selected_source: TaskResult = locale_result,
                        selected_relative: str = locale_relative,
                        selected_output: str = payload_relative,
                    ) -> None:
                        modules.encode_payload_member(
                            payload_context,
                            selected_member,
                            selected_source.path.joinpath(
                                *PurePosixPath(selected_relative).parts
                            ),
                            output.joinpath(*PurePosixPath(selected_output).parts),
                        )

                    payload_graph.add(
                        task_name,
                        {
                            "locale_key": locale_result.key,
                            "member": member,
                            "payload": member_inputs,
                        },
                        encode_member,
                    )

                # The manifest is an aggregate output, but its builder receives
                # baseline files for untouched members and selected cache results
                # for changed members.  Thus only selected payload encoders
                # execute.
                def write_manifest(output: Path, dependencies: dict[str, TaskResult]) -> None:
                    records = []
                    for member, (document_id, locale_relative) in sorted(all_members.items()):
                        if member in selected_members:
                            locale_result, _ = payload_sources[member]
                            packed = dependencies[payload_task_names[member]].path.joinpath(
                                *PurePosixPath(payload_outputs[member]).parts
                            )
                            decoded = locale_result.path.joinpath(
                                *PurePosixPath(locale_relative).parts
                            )
                        else:
                            decoded = localization_output.joinpath(
                                *PurePosixPath("locale", "zh", member).parts
                            )
                            member_inputs = modules.payload_member_inputs(payload_context, member)
                            packed = localization_output.joinpath(
                                *PurePosixPath(
                                    "payload",
                                    "localization",
                                    "payload",
                                    member + "." + member_inputs["policy"],
                                ).parts
                            )
                            if not decoded.is_file() or not packed.is_file():
                                raise ValueError(
                                    "incremental build requires existing locale and payload baselines: "
                                    + member
                                )
                        records.append(
                            {"decoded": decoded, "member": member, "packed": packed}
                        )
                    modules.write_payload_manifest(
                        payload_context,
                        tuple(records),
                        output / "payload" / "localization" / "install.manifest",
                    )

                payload_graph.add(
                    "payload-manifest",
                    {
                        "authoritative_localization": localization_source.digest,
                        "registry_sha256": registry_digest,
                    },
                    write_manifest,
                    dependencies=tuple(payload_task_names.values()),
                )
                payload_results: dict[str, TaskResult] = {}
                for name in payload_names:
                    if name not in payload_graph._tasks:
                        raise ValueError(f"incremental payload task is unavailable: {name}")
                    payload_results[name] = payload_graph.run(name)
                    materialize_task(payload_results[name], staged_localization)
                modules.verify_payload_source(payload_context)
            else:
                payload_results = {}

            fonts = None
            font_results: dict[str, TaskResult] = {}
            if _AUTHORITATIVE_CHARSET_TASK in font_names:
                characters = staged_localization / "characters.txt"
                if not characters.is_file():
                    raise ValueError("incremental font task requires materialized localization charset")
                fonts, font_results[_AUTHORITATIVE_CHARSET_TASK] = _build_bitmap_fonts(
                    root, font, modules, snapshot, selected, fallback_font,
                    characters, staged_fonts, cache, no_cache=no_cache,
                )

            _publish_incremental_overlays(
                (
                    (staged_localization, localization_output),
                    (staged_fonts, font_output),
                )
            )
            return {
                "status": "ok",
                "mode": "incremental",
                "policy": selection["policy"],
                "targets": selection["targets"],
                "executed": {
                    "localization": tuple(executed_localization_names),
                    "payload": payload_names,
                    "font": font_names,
                },
                "results": {
                    "localization": {
                        name: {"hit": result.hit, "key": result.key}
                        for name, result in sorted(localization_results.items())
                    },
                    "payload": {
                        name: {"hit": result.hit, "key": result.key}
                        for name, result in sorted(payload_results.items())
                    },
                    "font": {
                        name: {"hit": result.hit, "key": result.key}
                        for name, result in sorted(font_results.items())
                    },
                },
                "character_count": character_count,
                "fonts": fonts,
            }
        finally:
            if incremental_staging.exists():
                shutil.rmtree(incremental_staging, ignore_errors=True)

    if auto_incremental:
        selection = _select_auto_incremental_tasks(
            registry,
            global_structure=auto_global,
            document_outputs=document_outputs,
        )
        if report_task_name is None:
            selection['localization'] = tuple(name for name in selection['localization'] if name != 'export-reports')
        return run_incremental(selection)

    if incremental_paths is not None:
        selection = _select_incremental_tasks(
            incremental_paths, registry, document_outputs=document_outputs
        )
        return run_incremental(selection)

    return _run_full_build(
        root, font, modules, snapshot, localization_source, registry, registry_digest,
        graph, document_tasks, document_outputs, report_task_name,
        localization_output, font_output, selected, fallback_font, cache,
        no_cache=no_cache, release_package=release_package,
        require_render_inventory=require_render_inventory,
    )


def _run_full_build(
    root, font, modules, snapshot, localization_source, registry, registry_digest,
    graph, document_tasks, document_outputs, report_task_name,
    localization_output, font_output, selected, fallback_font, cache, *,
    no_cache, release_package, require_render_inventory,
):
    localization_output.parent.mkdir(parents=True, exist_ok=True)
    staging_root = Path(tempfile.mkdtemp(prefix=".sorcery-build-", dir=localization_output.parent))
    staged_fonts = staging_root / "fonts"
    staged_localization = staging_root / "localization"
    try:
        localization_results = graph.run_all()
        for result in localization_results.values():
            materialize_task(result, staged_localization)
        character_count_path = staged_localization / ".character-count.json"
        character_count = json.loads(character_count_path.read_text(encoding="utf-8"))["count"]
        character_count_path.unlink()
        coverage = json.loads((staged_localization / "coverage.json").read_text(encoding="utf-8"))
        template_summary, render_inventory, final_artifacts = _final_template_artifacts(
            staged_localization, require_render_inventory=require_render_inventory
        )

        if release_package:
            _publish_directories(((staged_localization, localization_output),))
            return {
                "status": "ok",
                "profiles": list(selected),
                "snapshot": snapshot,
                "authoritative_localization": localization_source.manifest(include_root=True),
                "coverage": coverage,
                "character_count": character_count,
                "template_artifacts": template_summary,
                "render_inventory": render_inventory,
                **_build_artifact_paths(localization_output, final_artifacts, report_task_name),
            }

        member_sources: dict[str, tuple[TaskResult, str]] = {}
        for document_id, task_name in document_tasks.items():
            result = localization_results[task_name]
            for relative in document_outputs[document_id]:
                member = PurePosixPath(relative).relative_to("locale/zh").as_posix()
                member_sources[member] = (result, relative)
        payload_context = modules.prepare_payload(
            _game_root(root), tuple(sorted(member_sources))
        )
        payload_graph = IncrementalTaskGraph(cache, no_cache=no_cache)
        payload_task_names: dict[str, str] = {}
        payload_outputs: dict[str, str] = {}
        for member, (locale_result, locale_relative) in sorted(member_sources.items()):
            task_name = f"payload:{member}"
            payload_task_names[member] = task_name
            member_inputs = modules.payload_member_inputs(payload_context, member)
            policy = member_inputs["policy"]
            payload_relative = PurePosixPath(
                "payload", "localization", "payload", member + "." + policy
            ).as_posix()
            payload_outputs[member] = payload_relative

            def encode_member(
                output: Path,
                _dependencies: dict,
                *,
                selected_member: str = member,
                selected_source: TaskResult = locale_result,
                selected_relative: str = locale_relative,
                selected_output: str = payload_relative,
            ) -> None:
                modules.encode_payload_member(
                    payload_context,
                    selected_member,
                    selected_source.path.joinpath(*PurePosixPath(selected_relative).parts),
                    output.joinpath(*PurePosixPath(selected_output).parts),
                )

            payload_graph.add(
                task_name,
                {
                    "locale_key": locale_result.key,
                    "member": member,
                    "payload": member_inputs,
                },
                encode_member,
            )

        def write_manifest(output: Path, dependencies: dict[str, TaskResult]) -> None:
            records = []
            for member, task_name in sorted(payload_task_names.items()):
                locale_result, locale_relative = member_sources[member]
                records.append(
                    {
                        "decoded": locale_result.path.joinpath(
                            *PurePosixPath(locale_relative).parts
                        ),
                        "member": member,
                        "packed": dependencies[task_name].path.joinpath(
                            *PurePosixPath(payload_outputs[member]).parts
                        ),
                    }
                )
            modules.write_payload_manifest(
                payload_context,
                tuple(records),
                output / "payload" / "localization" / "install.manifest",
            )

        payload_graph.add(
            "payload-manifest",
            {
                "authoritative_localization": localization_source.digest,
                "registry_sha256": registry_digest,
            },
            write_manifest,
            dependencies=tuple(payload_task_names.values()),
        )

        payload_results = payload_graph.run_all()
        for name, result in payload_results.items():
            if name.startswith("payload:") or name == "payload-manifest":
                materialize_task(result, staged_localization)
        modules.verify_payload_source(payload_context)

        fonts, _ = _build_bitmap_fonts(
            root, font, modules, snapshot, selected, fallback_font,
            staged_localization / "characters.txt", staged_fonts, cache, no_cache=no_cache,
        )
        _publish_directories(
            ((staged_fonts, font_output), (staged_localization, localization_output))
        )
    finally:
        if staging_root.exists():
            shutil.rmtree(staging_root, ignore_errors=True)

    locale_hits = sum(
        localization_results[name].hit for name in document_tasks.values()
    )
    payload_hits = sum(
        payload_results[name].hit for name in payload_task_names.values()
    )
    payload = {
        "status": "verified",
        "containers": len(registry.get("containers", [])),
        "replacements": len(payload_task_names),
    }
    return {
        "status": "ok",
        "profiles": list(selected),
        "snapshot": snapshot,
        "authoritative_localization": localization_source.manifest(include_root=True),
        "coverage": coverage,
        "coverage_paths": [
            str(localization_output / "coverage.json"),
            str(localization_output / "coverage.txt"),
        ],
        "character_count": character_count,
        "fonts": fonts,
        "locale": {"documents": len(document_tasks)},
        "payload": payload,
        "template_artifacts": template_summary,
        "render_inventory": render_inventory,
        **_build_artifact_paths(localization_output, final_artifacts, report_task_name),
        "incremental": {
            "charset": {
                "hit": localization_results["localization-charset"].hit,
                "key": localization_results["localization-charset"].key,
            },
            "template_artifacts": {
                "hit": localization_results["template-artifacts"].hit,
                "key": localization_results["template-artifacts"].key,
                "receipt": template_summary,
            },
            "localization_hits": locale_hits,
            "localization_keys": {
                document_id: localization_results[task_name].key
                for document_id, task_name in sorted(document_tasks.items())
            },
            "localization_misses": len(document_tasks) - locale_hits,
            "payload_hits": payload_hits,
            "payload_keys": {
                member: payload_results[task_name].key
                for member, task_name in sorted(payload_task_names.items())
            },
            "payload_misses": len(payload_task_names) - payload_hits,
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
            font,
            localization,
            fallback,
            localization_source=translation_context[1],
        )
    else:
        snapshot = _snapshot_for_auto_incremental(
            root,
            font,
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


def _replace_directory(staged: Path, output: Path) -> None:
    output = output.resolve(strict=False)
    if output.exists() and not output.is_dir():
        raise ValueError(f"package output is not a directory: {output}")
    backup = output.with_name(f".{output.name}.previous")
    if backup.exists():
        raise ValueError(f"package backup path already exists: {backup}")
    published = False
    try:
        if output.exists():
            os.replace(output, backup)
        os.replace(staged, output)
        published = True
    except BaseException:
        if published and output.exists():
            shutil.rmtree(output, ignore_errors=True)
        if backup.exists() and not output.exists():
            os.replace(backup, output)
        raise
    else:
        if backup.exists():
            shutil.rmtree(backup)


def _stage_final_template_artifacts(staged: Path, built: dict[str, Any]) -> None:
    """Copy final template evidence into the release handoff beside build-report.json."""

    sources = built.get("final_artifacts", {})
    render_inventory = built.get("render_inventory")
    if render_inventory is None:
        if sources not in ({}, None):
            raise ValueError("build has unexpected final template artifacts")
        return
    if not isinstance(render_inventory, dict) or not isinstance(sources, dict):
        raise ValueError("build omitted final template artifacts")
    destinations = {
        "template_artifacts_receipt": Path("build-artifacts/template-artifacts-receipt.json"),
        "render_inventory_report": Path("build-artifacts/render-inventory.json"),
        "render_inventory_text_report": Path("build-artifacts/render-inventory.txt"),
    }
    if set(sources) != set(destinations):
        raise ValueError("build omitted final template artifacts")
    for name, destination in destinations.items():
        source = Path(sources[name]).resolve(strict=True)
        if not source.is_file():
            raise ValueError("build final template artifact is not a file")
        target = staged.joinpath(*destination.parts)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)

    developer_sources = built.get("developer_artifacts")
    if developer_sources is None:
        return
    if not isinstance(developer_sources, dict):
        raise ValueError("build developer artifacts are invalid")
    developer_destinations = {
        "coverage_report": Path("build-artifacts/coverage.json"),
        "coverage_text_report": Path("build-artifacts/coverage.txt"),
        "migration_report": Path("build-artifacts/migration.json"),
        "migration_text_report": Path("build-artifacts/migration.txt"),
        "diff_report": Path("build-artifacts/diff.json"),
        "diff_text_report": Path("build-artifacts/diff.txt"),
    }
    missing = set(developer_destinations) - set(developer_sources)
    if missing:
        raise ValueError("build developer artifacts are incomplete")
    for name, destination in developer_destinations.items():
        source = Path(developer_sources[name]).resolve(strict=True)
        if not source.is_file():
            raise ValueError("build developer artifact is not a file")
        target = staged.joinpath(*destination.parts)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)


def _distance_font_profile_inputs(
    profiles_root: Path,
    obb_path: Path,
    tool_path: Path,
    release_profiles: Sequence[str],
    *,
    character_source_override: Path,
    fallback_font: Path,
    em_size: int,
) -> list[tuple[str, str, str | None, dict[str, Any]]]:
    from packages.packager.font_converter.converter import _input_paths
    from packages.packager.font_converter.profile_config import _load_profile
    from packages.packager.apply import read_obb_index

    obb_entries = {entry.name: entry for entry in read_obb_index(obb_path)}
    file_hashes: dict[Path, str] = {}

    def file_sha(path: Path) -> str:
        resolved = path.resolve()
        cached = file_hashes.get(resolved)
        if cached is None:
            cached = _sha256_file(resolved)
            file_hashes[resolved] = cached
        return cached

    common_inputs = {
        "em_size": em_size,
        "characters_sha256": file_sha(character_source_override),
        "fallback_sha256": file_sha(fallback_font),
        "tool_sha256": file_sha(tool_path),
        "generator_sha256": _sha256_files(_REPO_ROOT, (p.as_posix() for p in _DISTANCE_FONT_GENERATOR_PATHS)),
    }
    specs = []
    with obb_path.open("rb") as obb_stream:
        for profile in release_profiles:
            config = _load_profile(profiles_root / profile, character_source_override=character_source_override)
            generated = config.fallback_source_fonts[0] if config.fallback_source_fonts else None
            atlas_name = config.template_font.with_suffix(".ktx").name
            atlas_entry = obb_entries[atlas_name]
            obb_stream.seek(atlas_entry.data_offset)
            atlas_bytes = obb_stream.read(atlas_entry.packed_size)
            specs.append(
                (
                    profile,
                    config.output_name,
                    generated.name if generated else None,
                    {
                        **common_inputs,
                        "inputs": [[p.name, file_sha(p)] for p in _input_paths(config)
                                   if p != generated and p.name != "characters.txt"],
                        "obb_atlas": {
                            "name": atlas_name,
                            "compressed": bool(atlas_entry.compressed),
                            "sha256": hashlib.sha256(atlas_bytes).hexdigest(),
                        },
                    },
                )
            )
    return specs


def _build_distance_fonts_cached(
    root: Path,
    profiles_root: Path,
    font_output: Path,
    obb_path: Path,
    tool_path: Path,
    release_profiles: Iterable[str],
    *,
    character_source_override: Path,
    fallback_font: Path,
    no_cache: bool = False,
    em_size: int = 60,
) -> dict[str, Any]:
    """Build or reuse content-addressed RGB distance fonts per profile."""
    from packages.packager.build_distance_fonts import build_distance_fonts
    from packages.packager.build_profile_fallbacks import build_profile_fallbacks

    specs = _distance_font_profile_inputs(
        profiles_root,
        obb_path,
        tool_path,
        tuple(release_profiles),
        character_source_override=character_source_override,
        fallback_font=fallback_font,
        em_size=em_size,
    )

    start = time.perf_counter()
    cache = ContentAddressedCache(_resolve(root, _CACHE_ROOT), _DISTANCE_FONT_CACHE_SCHEMA)
    results: dict[str, TaskResult] = {}
    font_reports: list[dict[str, Any]] = []
    hits = 0

    for profile, output_name, subset_name, inputs in specs:
        def build_profile(
            staging: Path,
            *,
            selected_profile: str = profile,
            selected_output: str = output_name,
            selected_subset: str | None = subset_name,
        ) -> None:
            with tempfile.TemporaryDirectory(prefix=".distance-build-", dir=staging.parent) as temporary:
                work = Path(temporary)
                fallbacks = work / "fallbacks" if selected_subset else None
                if selected_subset:
                    build_profile_fallbacks(
                        profiles_root, fallback_font, selected_subset, output_root=fallbacks,
                        profile_names=(selected_profile,), character_source_override=character_source_override,
                    )
                single = build_distance_fonts(
                    profiles_root, work, obb_path, tool_path, (selected_profile,), em_size=em_size,
                    character_source_override=character_source_override, generated_fallback_dir=fallbacks,
                )
                for extension in (".font", ".ktx"):
                    filename = f"{selected_output}{extension}"
                    (work / "distance" / filename).replace(staging / filename)
            (staging / _DISTANCE_FONT_PROFILE_REPORT).write_bytes(
                canonical_json_bytes(single["fonts"][0])
            )

        task_result = cache.run(
            f"distance-font:{profile}",
            inputs,
            build_profile,
            no_cache=no_cache,
        )
        results[profile] = task_result
        if task_result.hit:
            hits += 1
        report_path = task_result.path / _DISTANCE_FONT_PROFILE_REPORT
        profile_report = json.loads(report_path.read_text(encoding="utf-8"))
        profile_report["cache"] = "hit" if task_result.hit else "miss"
        font_reports.append(profile_report)

    combined_report: dict[str, Any] = {
        "fonts": font_reports,
        "seconds": round(time.perf_counter() - start, 2),
        "cache": {
            "hits": hits,
            "misses": len(specs) - hits,
            "profiles": {
                profile: {"hit": task_result.hit, "key": task_result.key}
                for profile, task_result in sorted(results.items())
            },
        },
    }
    font_output.mkdir(parents=True, exist_ok=True)
    staged_distance = Path(tempfile.mkdtemp(prefix=".distance-stage-", dir=font_output))
    try:
        for profile, _, _, _ in specs:
            materialize_task(results[profile], staged_distance)
            marker = staged_distance / _DISTANCE_FONT_PROFILE_REPORT
            if marker.exists():
                marker.unlink()
        (staged_distance / "build-report.json").write_text(
            json.dumps(combined_report, ensure_ascii=False, indent=2),
            encoding="utf-8",
        )
        _publish_directories(((staged_distance, font_output / "distance"),))
    finally:
        if staged_distance.exists():
            shutil.rmtree(staged_distance, ignore_errors=True)
    return combined_report


def package(
    project_root: Path,
    output_dir: Path,
    *,
    fallback_font: Path | None = None,
    no_cache: bool = False,
    ci_evidence: bool = False,
    distance_font_tool: Path | None = None,
    preview_templates: bool = False,
    emit_bitmap_pack: bool = False,
    emit_font_kit: bool = False,
) -> dict:
    """Build the verified archives before replacing the release directory."""
    from packages.packager.build_vector_fonts import build_vector_fonts

    root = Path(project_root).resolve(strict=True)
    output = Path(output_dir).resolve(strict=False)
    _, font, localization, modules = _layout(root)
    fallback = _fallback_font(fallback_font or root / "config/font-shared/ChillDuanHeiSongPro_Regular.otf")
    distance_tool = _resolve(root, distance_font_tool) if distance_font_tool is not None else None
    if distance_tool is not None and not distance_tool.is_file():
        raise ValueError(f"msdf-atlas-gen executable missing: {distance_tool}")
    game_root = _game_root(root)
    translation_context = _translations(root, localization)
    snapshot = _snapshot(
        root,
        font,
        localization,
        fallback,
        localization_source=translation_context[1],
    )
    built = _build(
        root,
        font,
        localization,
        modules,
        snapshot,
        fallback_font=fallback,
        no_cache=no_cache,
        translation_context=translation_context,
        preview_templates=preview_templates,
        release_package=True,
    )
    localization_output = _resolve(root, _RELEASE_LOCALIZATION)
    font_output = _resolve(root, font.output_dir)
    profile_root = _resolve(root, font.profile_root)
    authoritative_characters = localization_output / "characters.txt"
    vector_fonts = build_vector_fonts(
        root / _FONT_CONFIG, profile_root, font_output, game_root / "common.obb",
        authoritative_characters, fallback_font=fallback,
    )
    built["vector_fonts"] = {name: str(path) for name, path in vector_fonts.items()}
    if emit_bitmap_pack:
        built["fonts"] = modules.build_font_batch(
            profile_root, font_output, profiles=font.release_profiles,
            config_path=root / _FONT_CONFIG, fallback_font=fallback,
            allow_staging_output=True, character_source_override=authoritative_characters,
            no_cache=no_cache,
        )
        _require_valid_font_report(built["fonts"])
    if distance_tool is not None:
        built["distance_fonts"] = _build_distance_fonts_cached(
            root, profile_root, font_output, game_root / "common.obb", distance_tool,
            font.release_profiles, no_cache=no_cache,
            character_source_override=authoritative_characters, fallback_font=fallback,
        )
    output.parent.mkdir(parents=True, exist_ok=True)
    staged = Path(tempfile.mkdtemp(prefix=f".{output.name}.stage-", dir=output.parent))
    try:
        built["payload"] = release_verify.stage_release(
            root, game_root, staged, localization_output, font_output,
            profile_root, font.release_profiles, translation_context[1],
            vector_fonts=vector_fonts, emit_distance_fonts=distance_tool is not None, ci_evidence=ci_evidence,
            emit_bitmap_pack=emit_bitmap_pack, emit_font_kit=emit_font_kit,
        )
        _stage_final_template_artifacts(staged, built)
        (staged / "build-report.json").write_bytes(canonical_json_bytes(built))
        _replace_directory(staged, output)
    finally:
        if staged.exists():
            shutil.rmtree(staged, ignore_errors=True)
    result = {
        "status": "ok",
        "output_dir": str(output),
        "package": str(output / release_verify.PLAYER_DIR),
        "archive": str(output / release_verify.PLAYER_ARCHIVE),
        "locale_update": str(output / release_verify.UPDATE_ARCHIVE),
        "build": built,
    }
    if ci_evidence:
        result["attestation"] = str(output / release_verify.ATTESTATION)
    if emit_bitmap_pack:
        result["bitmap_pack"] = str(output / release_verify.BITMAP_ARCHIVE)
    if emit_font_kit:
        result["font_kit"] = str(output / release_verify.FONT_KIT_ARCHIVE)
    return result


def _read_paratranz_status(path: Path) -> dict:
    status = json.loads(path.read_bytes())
    if not isinstance(status, dict):
        raise ValueError(f"expected a ParaTranz status object: {path}")
    project_id = status.get("paratranz_project_id")
    if type(project_id) is not int or project_id <= 0:
        raise ValueError(f"invalid paratranz_project_id: {path}")
    fingerprint = status.get("paratranz_fingerprint")
    if not isinstance(fingerprint, str) or len(fingerprint) != 64 or any(
        char not in "0123456789abcdef" for char in fingerprint
    ):
        raise ValueError(f"invalid paratranz_fingerprint: {path}")
    if "paratranz_updated_at" not in status:
        raise ValueError(f"missing paratranz_updated_at: {path}")
    updated = status["paratranz_updated_at"]
    if updated is not None:
        try:
            parsed = datetime.fromisoformat(updated)
        except (TypeError, ValueError):
            raise ValueError(f"invalid paratranz_updated_at: {path}") from None
        if parsed.tzinfo is None:
            raise ValueError(f"missing timezone in paratranz_updated_at: {path}")
    progress = status.get("progress")
    if not isinstance(progress, dict):
        raise ValueError(f"invalid ParaTranz progress: {path}")
    counts = ("total", "translated", "reviewed") + (("disputed",) if "disputed" in progress else ())
    for name in counts:
        count = progress.get(name)
        if type(count) is not int or count < 0 or count > progress["total"]:
            raise ValueError(f"invalid ParaTranz progress.{name}: {path}")
    percent = progress.get("percent")
    if type(percent) not in (int, float) or not 0 <= percent <= 100:
        raise ValueError(f"invalid ParaTranz progress.percent: {path}")
    return status


def _locale_source_graph(root, localization, modules, *, preview_templates, no_cache, context_root):
    from packages.packager.core import _source_document_reads
    from packages.packager.release_inputs import FALLBACK_DIRECTORY, load_body_contexts, load_release_snapshot
    from packages.packager.source_graph import SourceGraph, input_key, snapshot_key

    source = _localization_source_snapshot(root)
    if Path(localization.paratranz_root) != Path("utf8"):
        discovery = {}
        with _source_document_reads():
            _, _, registry, _, rows, _, _, _ = _prepare_localization_inputs(
                root, None, localization, modules, source, None, None, None, None,
                auto_incremental=False, preview_templates=preview_templates, locale_update_only=True,
                source_discovery=discovery, no_cache=no_cache,
            )
        digest = registry.pop("_cached_canonical_sha256", None) or _canonical_registry_sha256(registry)
        return rows, registry, digest, discovery, {}

    registry_path = _resolve(root, localization.registry_path)
    registry_bytes = registry_path.read_bytes()
    translations = root / "utf8"
    source["fallback"] = sha256_tree(translations / FALLBACK_DIRECTORY)
    if context_root is not None:
        source["template_context"] = sha256_tree(context_root)
    key = input_key(source, registry_bytes, preview_templates=preview_templates)
    graph_root = _resolve(root, _CACHE_ROOT) / "source-graph"
    graph_path = graph_root / key.hex() / "source-graph.bin"
    graph = SourceGraph.load(graph_path, key)
    base = None
    if graph is None:
        base = json.loads(registry_bytes)
        if not isinstance(base, dict) or base.get("schema") != "sorcery-localization-import-manifest/v3":
            raise ValueError(f"expected a v3 localization registry: {registry_path}")
        base_registry = {"entries": [
            entry for entry in base["entries"]
            if entry.get("target_kind") in {"branch-flush-layout", "concat-layout"}
        ]}
        contexts = load_body_contexts(context_root) if context_root is not None else {}
        source_index = {}
    else:
        base_registry, contexts, source_index = graph.base_registry, graph.contexts, graph.source_index
    with _source_document_reads():
        rows = load_release_snapshot(
            translations, registry=base_registry, excluded_route=_NATIVE_UI,
            cache_dir=None if no_cache else graph_path.parent / "translation-inputs",
            source_digest=key.hex(), source_index=source_index, contexts=contexts,
            digest=False,
        )
        topology = snapshot_key(rows)
        if graph is not None and topology == graph.snapshot:
            return rows, graph.registry, graph.registry_sha256, graph.discovery, graph.render_sources

        discovery = {}
        _, _, registry, _, _, _, _, _ = _prepare_localization_inputs(
            root, None, localization, modules, source, None, None, None, None,
            auto_incremental=False, preview_templates=preview_templates, locale_update_only=True,
            source_discovery=discovery, no_cache=True, release_snapshot=rows,
            registry_input=(registry_bytes, base if base is not None else json.loads(registry_bytes)),
        )
    digest = registry.pop("_cached_canonical_sha256")
    frozen = _freeze_locale_sources(registry, _source_root(root), discovery)
    graph = SourceGraph(topology, base_registry, registry, digest, discovery, source_index, contexts, frozen)
    graph.write(graph_path, key)
    return rows, registry, digest, discovery, frozen


def _project_locale_rows(snapshot, registry):
    """Run the fixed-template projector over just its roots and carriers."""
    from packages.packager.core import TranslationSnapshot
    from packages.packager.fixed_template_projection import project_fixed_templates

    rows = {row.exact_identity: row for row in snapshot.rows}
    active = {}
    for binding in registry.get("fixed_templates", ()):
        identity = (binding["translation_file"], binding["key"], binding["original_sentinel"]["value"])
        active[identity] = rows[identity]
        for segment in binding["segments"]:
            for carrier in segment:
                if "key" in carrier:
                    identity = (carrier["translation_file"], carrier["key"], carrier["original"])
                    active[identity] = rows[identity]
    if active:
        projection = project_fixed_templates(
            TranslationSnapshot(tuple(active.values()), snapshot.relative_paths, ""), registry,
        )
        rows.update((row.exact_identity, row) for row in projection.rows)
    return rows


def package_locale_update(
    project_root: Path,
    output_dir: Path,
    *,
    version: str | None = None,
    paratranz_status_json: Path | None = None,
    archive_base_url: str | None = None,
    game_metadata: Path | None = None,
    preview_templates: bool = False,
    no_cache: bool = False,
    locale_pak: bool = False,
    context_root: Path | None = None,
) -> dict:
    """Compile the release localization and publish only the update ZIP and feed."""
    from packages.packager import release_lock
    from packages.packager.build_obb_install_payload import build_locale_payload
    from packages.packager.template_compiler import _runtime_document, compile_publication_groups

    root = Path(project_root).resolve(strict=True)
    output = Path(output_dir).resolve()
    paratranz_meta = _read_paratranz_status(paratranz_status_json) if paratranz_status_json is not None else None

    localization = load_localization_build_config(root / _LOCALIZATION_CONFIG)
    modules = _load_modules(include_fonts=False)
    rows, registry, registry_digest, discovery, frozen = _locale_source_graph(
        root, localization, modules, preview_templates=preview_templates, no_cache=no_cache,
        context_root=context_root,
    )
    source_root = _source_root(root)
    rows_by_identity = _project_locale_rows(rows, registry)
    entries_by_document = defaultdict(list)
    for field in ("entries", "template_owned"):
        for entry in registry.get(field, ()):
            entries_by_document[entry["document"]].append(entry)
    members = {}
    for doc in registry["documents"]:
        document_id = doc["id"]
        rendered = _render_registry_document(
            rows, registry, source_root, document_id,
            document_inputs=(rows_by_identity, entries_by_document[document_id]),
            render_source=frozen.get(document_id),
        )
        for relative, data in rendered.items():
            member = PurePosixPath(relative).relative_to("locale/zh").as_posix()
            if member in members:
                raise ValueError(f"duplicate localized member: {member}")
            members[member] = data
    compilation = compile_publication_groups(
        rows, registry, source_root, preview_templates=registry.get("preview_templates") is True,
        source_discovery=discovery,
    )
    runtime = _runtime_document(compilation, registry_digest)
    ui = _native_ui_dictionary(root, localization, preview_templates)
    metadata = {
        "font-coverage.txt": _translation_character_bytes(rows, modules, ui),
        "ui-strings.json": canonical_json_bytes(ui),
    }
    if locale_pak:
        files = {"localization/locale.sfhpak": release_verify._build_locale_pak(members, runtime, metadata)}
        payload = {"status": "verified", "replacements": len(members), "format": "SFHPAK01"}
    else:
        layouts = json.dumps(runtime, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        if len(layouts) > 16 * 1024 * 1024:
            raise ValueError("runtime layouts file exceeds the output limit")
        metadata["runtime-layouts.json"] = layouts
        files, payload = build_locale_payload(
            None if game_metadata is not None else _game_root(root), game_metadata, members,
        )
        files.update((f"localization/{name}", data) for name, data in metadata.items())
    files.update((f"localization/textures/{path.name}", path.read_bytes())
                 for path in release_verify._locale_textures(root))

    generated = release_verify._publication_time()
    version = version or generated.strftime("locale-%Y%m%d-%H%M")
    meta = paratranz_meta or {}
    manifest = {
        "version": version,
        "generated_at": generated.isoformat(timespec="seconds"),
        "file_count": len(files),
        "paths": sorted(files),
    }
    if paratranz_meta is not None:
        manifest.update((key, meta[key]) for key in ("paratranz_fingerprint", "paratranz_updated_at"))
    files["update.manifest.json"] = canonical_json_bytes(manifest)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f".{output.name}.stage-", dir=output.parent) as temporary:
        staged = Path(temporary) / "publish"
        staged.mkdir()
        archive = staged / release_verify.UPDATE_ARCHIVE
        release_lock.write_locale_zip(files, archive)
        release_verify._verify_zip(archive, set(files))
        release_lock.write_canonical_json(staged / release_verify.LOCALE_FEED, {
            "schema": "sorcery-locale-update-feed/v1",
            "version": version,
            "published_at": generated.isoformat(timespec="seconds").replace("+00:00", "Z"),
            **{key: meta.get(key) for key in (
                "paratranz_project_id", "paratranz_fingerprint", "paratranz_updated_at", "progress",
            )},
            "archive": {
                "filename": archive.name,
                "url": f"{(archive_base_url or release_verify._LOCALE_ARCHIVE_BASE).rstrip('/')}/{archive.name}",
                "size": archive.stat().st_size,
                "sha256": _sha256_file(archive).upper(),
            },
            "notes": "ParaTranz 自动同步更新" if paratranz_meta else "本地译文构建",
        })
        _replace_directory(staged, output)
    return {
        "status": "ok",
        "output_dir": str(output),
        "locale_update": str(output / release_verify.UPDATE_ARCHIVE),
        "feed": str(output / release_verify.LOCALE_FEED),
        "payload": payload,
    }


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Build SorceryFontHook developer artifacts")
    subcommands = parser.add_subparsers(dest="command", required=True)
    for name in ("doctor", "build", "package", "package-locale-update"):
        command = subcommands.add_parser(name)
        command.add_argument("--project-root", type=Path, default=Path.cwd())
        if name == "build":
            command.add_argument("--profile", action="append", dest="profiles")
            command.add_argument(
                "--incremental",
                nargs="+",
                metavar="PATH",
                help="execute selected localization tasks for changed repository paths",
            )
            command.add_argument(
                "--full",
                action="store_true",
                help="maintenance/bootstrap mode: execute the complete staged build",
            )
        if name in ("build", "package", "package-locale-update"):
            command.add_argument("--preview-templates", action="store_true",
                help="enable structurally validated FightScenes layouts and translated stage-zero templates")
            command.add_argument("--no-cache", action="store_true")
        if name in ("build", "package"):
            command.add_argument("--fallback-font", type=Path)
        if name in ("package", "package-locale-update"):
            command.add_argument("--output-dir", type=Path, required=True)
        if name == "package-locale-update":
            command.add_argument("--version")
            command.add_argument("--paratranz-status-json", type=Path)
            command.add_argument("--archive-base-url")
            command.add_argument("--game-metadata", type=Path)
            command.add_argument("--locale-pak", action="store_true",
                                 help="emit a single G2 overlay archive in the update ZIP")
            command.add_argument("--template-context-root", type=Path,
                                 help="checked-in template layer for restoring stripped binding metadata")
        if name == "package":
            command.add_argument("--distance-font-tool", type=Path,
                help="also ship legacy RGB distance fonts built with the specified msdf-atlas-gen executable")
            command.add_argument("--emit-bitmap-pack", action="store_true")
            command.add_argument("--emit-font-kit", action="store_true")
            command.add_argument(
                "--ci-evidence",
                action="store_true",
                help="request CI-only SHA256SUMS and external attestation evidence",
            )
    return parser


def _write_json_result(result: dict) -> None:
    """Emit a machine-readable build result independently of the console code page."""

    payload = (json.dumps(result, ensure_ascii=False, sort_keys=True) + "\n").encode("utf-8")
    buffer = getattr(sys.stdout, "buffer", None)
    if buffer is not None:
        buffer.write(payload)
        buffer.flush()
        return
    sys.stdout.write(payload.decode("utf-8"))


def main(argv: list[str] | None = None) -> int:
    options = _parser().parse_args(argv)
    root = options.project_root.resolve()
    fallback_font = getattr(options, "fallback_font", None)
    if fallback_font is not None and not fallback_font.is_absolute():
        fallback_font = root / fallback_font
    try:
        if options.command == "doctor":
            result = doctor(root)
        elif options.command == "build":
            build_options = {
                "profiles": options.profiles,
                "fallback_font": fallback_font,
            }
            if options.full and options.incremental is not None:
                print("ERROR: --full cannot be combined with --incremental", file=sys.stderr)
                return 2
            if options.incremental is not None:
                build_options["incremental_paths"] = options.incremental
            if options.full:
                build_options["full"] = True
            if options.preview_templates:
                build_options["preview_templates"] = True
            if options.no_cache:
                build_options["no_cache"] = True
            result = build(root, **build_options)
        elif options.command == "package-locale-update":
            result = package_locale_update(
                root, options.output_dir, version=options.version,
                paratranz_status_json=options.paratranz_status_json,
                archive_base_url=options.archive_base_url,
                game_metadata=options.game_metadata,
                locale_pak=options.locale_pak,
                context_root=options.template_context_root,
                preview_templates=options.preview_templates, no_cache=options.no_cache,
            )
        else:
            package_options = {
                "fallback_font": fallback_font,
                "ci_evidence": options.ci_evidence,
            }
            if options.no_cache:
                package_options["no_cache"] = True
            if options.distance_font_tool is not None:
                package_options["distance_font_tool"] = options.distance_font_tool
            if options.preview_templates:
                package_options["preview_templates"] = True
            if options.emit_bitmap_pack:
                package_options["emit_bitmap_pack"] = True
            if options.emit_font_kit:
                package_options["emit_font_kit"] = True
            result = package(root, options.output_dir, **package_options)
    except subprocess.CalledProcessError as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return error.returncode
    except (OSError, ValueError, ImportError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2
    _write_json_result(result)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
