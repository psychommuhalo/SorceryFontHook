"""Build and publish a localization update archive and feed."""

from __future__ import annotations

import json
import tempfile
from collections import defaultdict
from datetime import datetime
from pathlib import Path, PurePosixPath

from packages.packager import release_verify
from packages.packager.build_contracts import _sha256_file, canonical_json_bytes, load_localization_build_config, sha256_tree
from packages.packager.build_graph import (
    _CACHE_ROOT, _LOCALIZATION_CONFIG, _NATIVE_UI, _canonical_registry_sha256,
    _load_modules, _localization_source_snapshot, _native_ui_dictionary, _prepare_localization_inputs,
    _resolve, _source_root, _translation_character_bytes,
)
from packages.packager.document_render import (
    _freeze_locale_sources, _omit_untranslated_maps_without_source, _render_registry_document,
)
from packages.packager.incremental_selection import _replace_package_directory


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
    counts = ("total", "translated", "reviewed", *(key for key in ("disputed", "hidden") if key in progress))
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
    from packages.packager.release_inputs import load_release_snapshot, load_template_context
    from packages.packager.source_graph import SourceGraph, input_key, snapshot_key

    source = _localization_source_snapshot(root)
    if Path(localization.paratranz_root) != Path("utf8"):
        discovery = {}
        with _source_document_reads():
            _, _, registry, _, rows, _, _, _ = _prepare_localization_inputs(
                root, localization, modules, source,
                preview_templates=preview_templates, locale_update_only=True,
                source_discovery=discovery, no_cache=no_cache,
            )
        digest = registry.pop("_cached_canonical_sha256", None) or _canonical_registry_sha256(registry)
        return rows, registry, digest, discovery, {}

    registry_path = _resolve(root, localization.registry_path)
    registry_bytes = registry_path.read_bytes()
    translations = root / "utf8"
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
        contexts, migrated_rows = load_template_context(context_root, base) if context_root is not None else ({}, {})
        source_index = {}
    else:
        base_registry, contexts, source_index = graph.base_registry, graph.contexts, graph.source_index
        migrated_rows = graph.migrated_rows
    with _source_document_reads():
        rows = load_release_snapshot(
            translations, registry=base_registry, excluded_route=_NATIVE_UI,
            cache_dir=None if no_cache else graph_path.parent / "translation-inputs",
            source_digest=key.hex(), source_index=source_index, contexts=contexts, migrated_rows=migrated_rows,
            digest=False,
        )
        rows = _omit_untranslated_maps_without_source(rows, _source_root(root))
        topology = snapshot_key(rows)
        if graph is not None and topology == graph.snapshot:
            return rows, graph.registry, graph.registry_sha256, graph.discovery, graph.render_sources

        discovery = {}
        _, _, registry, _, _, _, _, _ = _prepare_localization_inputs(
            root, localization, modules, source,
            preview_templates=preview_templates, locale_update_only=True,
            source_discovery=discovery, no_cache=True, release_snapshot=rows,
            registry_input=(registry_bytes, base if base is not None else json.loads(registry_bytes)),
        )
    digest = registry.pop("_cached_canonical_sha256")
    frozen = _freeze_locale_sources(registry, _source_root(root), discovery)
    graph = SourceGraph(topology, base_registry, registry, digest, discovery, source_index, contexts, migrated_rows, frozen)
    graph.write(graph_path, key)
    return rows, registry, digest, discovery, frozen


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
    locale_pak: bool = True,
    context_root: Path | None = None,
) -> dict:
    """Compile the release localization and publish only the update ZIP and feed."""
    # Keep the option accepted for existing callers. All updates use PAK.
    from packages.packager import release_lock
    from packages.packager.build_obb_install_payload import prepare_payload_from_metadata
    from packages.packager.fixed_template_projection import project_fixed_templates
    from packages.packager.template_compiler import _runtime_document, compile_publication_groups

    root = Path(project_root).resolve(strict=True)
    output = Path(output_dir).resolve()
    paratranz_meta = _read_paratranz_status(paratranz_status_json) if paratranz_status_json is not None else None

    localization = load_localization_build_config(root / _LOCALIZATION_CONFIG)
    modules = _load_modules()
    rows, registry, registry_digest, discovery, frozen = _locale_source_graph(
        root, localization, modules, preview_templates=preview_templates, no_cache=no_cache,
        context_root=context_root,
    )
    source_root = _source_root(root)
    rows_by_identity = {row.exact_identity: row for row in rows.rows}
    fixed_changes = project_fixed_templates(rows, registry)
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
            fixed_changes=fixed_changes.get(document_id, ()),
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
    if game_metadata is not None:
        prepare_payload_from_metadata(game_metadata, tuple(members))
    files = {"localization/locale.sfhpak": release_verify._build_locale_pak(members, runtime, metadata)}
    payload = {"status": "verified", "replacements": len(members), "format": "SFHPAK01"}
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
        _replace_package_directory(staged, output)
    return {
        "status": "ok",
        "output_dir": str(output),
        "locale_update": str(output / release_verify.UPDATE_ARCHIVE),
        "feed": str(output / release_verify.LOCALE_FEED),
        "payload": payload,
    }
