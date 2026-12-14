"""Render localized documents and materialize compiler output."""

from __future__ import annotations

import hashlib
import json
import sys
from collections import defaultdict
from pathlib import Path, PurePosixPath

from packages.packager.build_contracts import canonical_json_bytes


_TEMPLATE_ARTIFACT_RECEIPT = ".template-artifacts-result.json"
_FINAL_RENDER_INVENTORY = Path("reports/render-inventory")


def _omit_untranslated_maps_without_source(snapshot, source_root: Path):
    """Keep optional map routes in the snapshot until their source arrives."""
    from packages.packager.core import _document_for, effective_text_stage
    from packages.packager.release_inputs import _snapshot

    missing = {}
    for route in ("Sorcery1/map.csv.json", "Sorcery2/map.csv.json"):
        if route not in snapshot.relative_paths:
            continue
        document = _document_for(route)
        source = source_root / document.source_tree / document.relative_path
        if not source.exists():
            missing[route] = source
    if not missing:
        return snapshot

    retained = []
    for row in snapshot.rows:
        if row.relative_path not in missing:
            retained.append(row)
        elif effective_text_stage(row.translation, row.stage) > 0:
            raise FileNotFoundError(
                f"localized map source is missing: {missing[row.relative_path]} ({row.key})"
            )
    for source in missing.values():
        print(f"Skipping untranslated map with missing source: {source}", file=sys.stderr)
    return _snapshot(retained, snapshot.relative_paths, digest=False)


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
    fixed_changes=None,
) -> None:
    """Render one registry document without scanning or rebuilding sibling members."""
    for relative, data in _render_registry_document(
        snapshot, registry, source_root, document_id, document_inputs=document_inputs,
        fixed_changes=fixed_changes,
    ).items():
        destination = output_root / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(data)


def _render_registry_document(
    snapshot, registry, source_root, document_id, *,
    document_inputs=None, render_source=None, fixed_changes=None,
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
    from packages.packager.fixed_template_projection import plan_template_rewrites, project_fixed_templates
    if document_inputs is None:
        rows = {row.exact_identity: row for row in snapshot.rows}
        entries = [
            entry for category in (registry["entries"], registry.get("template_owned", []))
            for entry in category if entry.get("document") == document_id
        ]
    else:
        rows, entries = document_inputs
    if fixed_changes is None:
        fixed_changes = project_fixed_templates(snapshot, registry).get(document_id, ())
    fixed_pointers = {change.pointer for change in fixed_changes}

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
            if entry.get("target_kind", "string") == "string" and entry["json_pointer"] in fixed_pointers:
                continue
            row = row_for(entry)
            changes.append(Change(entry["json_pointer"], row.original, row.translation, row.stage,
                                  entry.get("target_kind", "string")))
        changes.extend(fixed_changes)
    preview = registry.get("preview_templates") is True
    diagnostics = []
    bindings = (item for item in registry.get("fixed_templates", ()) if item["document"] == document_id)
    concat_plans, body_plans = plan_template_rewrites(
        rows, entries, bindings, preview_templates=preview, diagnostics=diagnostics,
    )
    for issue in diagnostics:
        route, key, _ = issue["identity"]
        print(f"{route}::{key}: {issue['reason']}", file=sys.stderr)
    layout_pointers = _published_layout_pointers(entries, rows, preview_templates=preview)
    layout_windows = _published_layout_windows(entries, rows)
    render_options = dict(
        layout_managed_pointers=layout_pointers, layout_managed_windows=layout_windows,
        concat_plans=concat_plans, body_plans=body_plans,
    )
    source_tree = container["source_tree"]
    source_base = Path(source_root) / source_tree
    outputs = _registry_document_outputs(registry, document_id)
    if render_source is not None:
        encoded = _render_frozen_locale_document(
            adapter, render_source, changes, rows, layout_pointers, layout_windows, fixed_changes,
            concat_plans, body_plans,
        )
    elif adapter == "story-reference":
        main_path = source_base / document["derived_main"]
        ink_path = source_base / document["derived_inkcontent"]
        main = _parse_json_bytes(main_path.read_bytes(), str(main_path))
        reference = join_story(main, ink_path.read_bytes())
        apply_changes(reference, changes, **render_options)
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
        encoded = (_apply_fight_scene(source_path, changes, **render_options),)
    else:
        source_path = source_base.joinpath(*PurePosixPath(document["relative_path"]).parts)
        value = _parse_json_bytes(source_path.read_bytes(), str(source_path))
        apply_changes(value, changes, **render_options)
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


def _render_frozen_locale_document(
    adapter, source, changes, rows, layout_pointers, layout_windows, fixed_changes, concat_plans=(), body_plans=(),
):
    import marshal

    from packages.packager.apply import _apply_html_blocks, _parent, remove_structured_cjk_glue_spaces
    from packages.packager.core import effective_text_stage
    from packages.packager.fixed_template_projection import apply_ast_template_rewrites
    from packages.packager.primitives import resolve_pointer
    from packages.packager.story_io import split_story

    encoded_source, slots = source
    value = marshal.loads(encoded_source)
    if adapter == "html-blocks":
        return (_apply_html_blocks(value, changes).encode("utf-8"),)
    if adapter == "story-reference":
        value, indexed_content = value
    elif adapter == "fight-scenes":
        value, original, before = value
    fixed_pointers = set()
    for change in fixed_changes:
        if resolve_pointer(value, change.pointer) != change.original:
            raise ValueError(f"original mismatch at {change.pointer}")
        fixed_pointers.add(change.pointer)
    published = False
    proper = False
    space_pointers = set()
    for identity, pointer, path in slots:
        if pointer in fixed_pointers:
            continue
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
    for change in fixed_changes:
        parent, key = _parent(value, change.pointer)
        parent[key] = change.translation
        published = True
        if change.translation == " ":
            space_pointers.add(change.pointer)
    if concat_plans or body_plans:
        apply_ast_template_rewrites(value, concat_plans, body_plans)
    if published or concat_plans or body_plans:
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
