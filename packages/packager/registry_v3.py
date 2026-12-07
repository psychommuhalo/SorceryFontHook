"""Build the exact-identity registry for source leaves, templates and audited branches."""

from __future__ import annotations

import copy
from pathlib import Path
from typing import Any, Mapping, Sequence

from .branch_flush import audit_branch_flush, inventory_digest
from .core import (
    ImportValidationError,
    TranslationRow,
    TranslationSnapshot,
    _container_record,
    _document_entry_names,
    _is_synthetic_template_key,
    _read_source_document,
    _sha_bytes,
    _sha_text,
    _snapshot_digest,
    load_translation_snapshot,
)
from .branch_bindings import (
    _BRANCH_FLUSH_FILES,
    _branch_captures,
    _is_branch_flush_template_key,
    branch_flush_leaf_bindings,
    branch_flush_layout_id,
    branch_flush_template_key,
    branch_flush_template_original,
)
from .render_inventory import backend_evidence_for_layout
from .review_only import _review_only_identity, partition_review_only_snapshot, review_only_entry_for_row
from .source_order import _classify_targets, _resolve_rows, source_pointer_ordinal
from .source_order import _execution_path
from .story_routes import AUTHORITATIVE_TRANSLATION_PATHS
from .structured_templates import TemplateSpec, discover_templates, template_spec_allows_publication
from .template_contracts import SCHEMA_V3
from .structured_templates import indexed_template_relations


EXPORTER_V3 = "sorcery-structured-template-registry/3"

HOOK_CONTRACT = {
    "contract_id": "sorcery-branch-flush-hook-contract/v1",
    "pointer_size": 4,
    "methods": [
        {
            "owner_class": "INKStoryChunk",
            "selector": "appendString:",
            "type_encoding": "v12@0:4@8",
            "role": "append-capture",
            "hooked": True,
            "direct_owner_required": True,
            "unique_swizzle_owner_required": True,
        },
        {
            "owner_class": "INKLiteralValueContentElement",
            "selector": "evaluateInChunk:",
            "type_encoding": "v12@0:4@8",
            "role": "literal-identity",
            "hooked": True,
            "direct_owner_required": True,
        },
        {
            "owner_class": "INKConditionContentElement",
            "selector": "evaluateInChunk:",
            "type_encoding": "v12@0:4@8",
            "role": "branch-identity",
            "hooked": True,
            "direct_owner_required": True,
        },
        {
            "owner_class": "INKDivertContentElement",
            "selector": "evaluateInChunk:",
            "type_encoding": "v12@0:4@8",
            "role": "exit-identity",
            "hooked": True,
            "direct_owner_required": True,
        },
        {
            "owner_class": "INKArrayContentElement",
            "selector": "evaluateInChunk:",
            "type_encoding": "v12@0:4@8",
            "role": "window-graph-binding",
            "hooked": True,
            "direct_owner_required": True,
        },
    ],
    "activation": {
        "atomic_five_hook_transaction": True,
        "fail_closed": True,
    },
    "introspection": {
        "ivars": [
            {
                "owner_class": "INKArrayContentElement",
                "owner_superclass": "INKContentElement",
                "name": "_contentArray",
                "type_encoding": "@",
                "relative_offset": 0,
                "runtime_offset": 4,
                "owner_instance_size": 8,
                "direct_owner_required": True,
            },
        ],
        "accessors": [
            {
                "owner_class": "INKLiteralValueContentElement",
                "selector": "contentValue",
                "type_encoding": "@8@0:4",
                "result_class": "INKLogicLiteralValue",
                "exact_result_class_required": True,
            },
            {
                "owner_class": "INKLogicLiteralValue",
                "selector": "value",
                "type_encoding": "@8@0:4",
                "result_kind_of_class": "NSString",
            },
            {
                "owner_class": "INKConditionContentElement",
                "selector": "condition",
                "type_encoding": "@8@0:4",
            },
            {
                "owner_class": "INKConditionContentElement",
                "selector": "then",
                "type_encoding": "@8@0:4",
            },
            {
                "owner_class": "INKConditionContentElement",
                "selector": "otherwise",
                "type_encoding": "@8@0:4",
            },
            {
                "owner_class": "INKDivertContentElement",
                "selector": "destinationPath",
                "type_encoding": "@8@0:4",
                "result_kind_of_class": "NSString",
            },
            {
                "owner_class": "INKStoryChunk",
                "selector": "currentEvaluatedString",
                "type_encoding": "@8@0:4",
                "result_kind_of_class": "NSMutableString",
                "stable_result_identity_during_capture": True,
            },
            {
                "owner_class": "NSArray",
                "selector": "count",
                "type_encoding": "I8@0:4",
            },
            {
                "owner_class": "NSArray",
                "selector": "objectAtIndex:",
                "type_encoding": "@12@0:4I8",
            },
        ],
    },
}


def _sentinel(value: str) -> dict[str, str]:
    return {"type": "string", "value": value, "utf8_sha256": _sha_text(value)}


def _entry_order(entry: Mapping[str, Any]) -> tuple[str, str, str]:
    return entry["translation_file"], entry["key"], entry["original_sentinel"]["value"]


def registry_branch_flush_windows(registry: Mapping[str, object]) -> list[Mapping[str, Any]]:
    """Read branch windows from entries or from a legacy registry section."""
    if "branch_flush_windows" in registry:
        records = registry["branch_flush_windows"]
        if not isinstance(records, list):
            raise ImportValidationError("registry branch_flush_windows must be an array")
        if any(not isinstance(record, Mapping) for record in records):
            raise ImportValidationError("registry branch-flush window is invalid")
        return records
    entries = registry.get("entries", [])
    if not isinstance(entries, list):
        raise ImportValidationError("registry entries must be an array")
    return [
        entry for entry in entries
        if isinstance(entry, Mapping) and entry.get("target_kind") == "branch-flush-layout"
    ]


def register_review_only_rows(
    registry: Mapping[str, object],
    rows: Sequence[TranslationRow],
) -> dict[str, object]:
    """Return a registry whose source-only body identities are explicitly closed.

    These records are registry identities, not runtime targets.  Consequently
    they are intentionally absent from ``entries`` and all publication groups.
    """

    result = dict(registry)
    existing = result.get("review_only_entries", [])
    if not isinstance(existing, list):
        raise ImportValidationError("review-only registry entries must be an array")
    by_identity: dict[tuple[str, str, str], dict[str, object]] = {}
    for raw in existing:
        if not isinstance(raw, Mapping):
            raise ImportValidationError("review-only registry entry must be an object")
        identity = _review_only_identity(raw)
        if identity in by_identity:
            raise ImportValidationError("duplicate review-only registry identity")
        by_identity[identity] = dict(raw)
    runtime_identities: set[tuple[str, str, str]] = set()
    for field in ("entries", "template_owned", "shadowed_entries"):
        raw_entries = result.get(field, [])
        if not isinstance(raw_entries, list):
            raise ImportValidationError(f"registry {field} must be an array")
        for raw in raw_entries:
            if not isinstance(raw, Mapping):
                raise ImportValidationError(f"registry {field} entry must be an object")
            sentinel = raw.get("original_sentinel")
            identity = (
                raw.get("translation_file"),
                raw.get("key"),
                sentinel.get("value") if isinstance(sentinel, Mapping) else None,
            )
            if all(isinstance(value, str) for value in identity):
                runtime_identities.add(identity)  # type: ignore[arg-type]
    for row in rows:
        if row.exact_identity in runtime_identities:
            raise ImportValidationError("review-only identity is already a runtime registry identity")
        by_identity[row.exact_identity] = review_only_entry_for_row(row)
    result["review_only_entries"] = [
        by_identity[identity] for identity in sorted(by_identity)
    ]
    counts = result.get("counts")
    if not isinstance(counts, dict):
        counts = {}
        result["counts"] = counts
    counts["review_only_rows"] = len(by_identity)
    return result


def _validate_windows(audit: object) -> None:
    previous: dict[tuple[str, str], tuple[int, int]] = {}
    identities: set[tuple[str, str, tuple[int, int]]] = set()
    for window in audit.accepted:
        identity = (window.document, window.source_pointer, window.window)
        if identity in identities:
            raise ImportValidationError("duplicate branch-flush registry window")
        identities.add(identity)
        key = (window.document, window.source_pointer)
        prior = previous.get(key)
        if prior is not None and window.window[0] < prior[1]:
            raise ImportValidationError("overlapping branch-flush registry windows")
        previous[key] = window.window
        paths = [leaf.path for leaf in window.leaves]
        if len(paths) != len(set(paths)):
            raise ImportValidationError("duplicate branch-flush leaf capture")


def _validate_supplied_snapshot(snapshot: TranslationSnapshot) -> None:
    if snapshot.relative_paths != tuple(sorted(AUTHORITATIVE_TRANSLATION_PATHS)):
        raise ImportValidationError("registry snapshot does not contain the authoritative translation paths")
    identities = [row.exact_identity for row in snapshot.rows]
    if identities != sorted(identities):
        raise ImportValidationError("registry snapshot rows are not canonically sorted")
    if len(identities) != len(set(identities)):
        raise ImportValidationError("registry snapshot has duplicate exact identities")
    if any(row.relative_path not in snapshot.relative_paths for row in snapshot.rows):
        raise ImportValidationError("registry snapshot row has a non-authoritative path")
    if snapshot.canonical_sha256 != _snapshot_digest(snapshot.rows, snapshot.relative_paths):
        raise ImportValidationError("registry snapshot digest mismatch")


def _build_registry_entries(
    snapshot: TranslationSnapshot,
    source_root: Path,
    obb_root: Path | None,
    retained_containers: Mapping[str, Mapping[str, object]] | None,
    *, preview_templates: bool = False,
    source_discovery: dict[str, tuple[object, tuple[TemplateSpec, ...]]] | None = None,
) -> dict[str, Any]:
    source_root = Path(source_root).resolve(strict=True)
    if retained_containers is None:
        if obb_root is None:
            raise ImportValidationError("registry requires OBB sources without retained container records")
        obb_root = Path(obb_root).resolve(strict=True)
    relative_specs, documents, resolved = _resolve_rows(snapshot.rows, source_root)
    legacy_active_targets, shadowed_rows = _classify_targets(resolved)
    shadowed_exact = {row.exact_identity for row in shadowed_rows}
    template_rows = {
        row.exact_identity: row for row in snapshot.rows
        if row.key.endswith(".__template__") and not _is_branch_flush_template_key(row.key)
    }
    review_only = [
        review_only_entry_for_row(row) for row in snapshot.rows
        if _is_synthetic_template_key(row.key) and not row.key.endswith(".__template__")
    ]
    matched = set()
    specs = []
    by_route = {}
    for relative, document_spec in relative_specs.items():
        by_route[relative] = {}
        document = documents[document_spec.id]
        discovered = discover_templates(relative, document_spec.id, document)
        if source_discovery is not None and discovered:
            source_discovery[relative] = (document, discovered)
        for spec in discovered:
            identity = (relative, spec.key, spec.canonical_original)
            row = template_rows.get(identity)
            if row is None:
                continue
            matched.add(identity)
            if template_spec_allows_publication(spec):
                specs.append(spec)
                by_route[relative].setdefault(spec.source_pointer, []).append(spec)
            else:
                review_only.append(review_only_entry_for_row(row))
    stale = template_rows.keys() - matched
    if stale:
        relative, key, _ = min(stale)
        raise ImportValidationError(f"stale template sentinel: {relative}::{key}")
    del documents
    if len({spec.layout_id for spec in specs}) != len(specs):
        raise ImportValidationError("duplicate template layout_id")
    parents, children, roots = indexed_template_relations(specs)

    containers = {}
    document_records = {}
    document_specs = {spec.id: spec for spec in relative_specs.values()}
    if retained_containers is None:
        targets = {}
        for document in document_specs.values():
            targets.setdefault(document.container, set()).update(_document_entry_names(document, source_root))
        for container_id, names in targets.items():
            containers[container_id] = _container_record(
                container_id, obb_root, source_root=source_root, target_names=tuple(sorted(names))
            )
    for document in document_specs.values():
        if retained_containers is not None:
            retained = retained_containers.get(document.container)
            if not isinstance(retained, Mapping):
                raise ImportValidationError(f"retained registry container is missing: {document.container}")
            if (
                retained.get("id") != document.container
                or not isinstance(retained.get("source_obb"), str)
                or not isinstance(retained.get("source_tree"), str)
            ):
                raise ImportValidationError(f"retained registry container is invalid: {document.container}")
            containers[document.container] = dict(retained)
        source_bytes, _ = _read_source_document(source_root, document)
        record = {
            "id": document.id, "container": document.container, "relative_path": document.relative_path,
            "source_sha256": _sha_bytes(source_bytes), "adapter": document.adapter, "adapter_version": 2,
        }
        if document.derived_main is not None:
            record.update(derived_main=document.derived_main, derived_inkcontent=document.derived_inkcontent)
        document_records[document.id] = record

    entries, owned, shadowed = [], [], []
    for item in resolved:
        row = item.row
        entry = {
            "translation_file": row.relative_path, "key": row.key, "document": item.document_id,
            "json_pointer": item.pointer, "original_sentinel": _sentinel(row.original),
        }
        if item.target_kind != "string":
            entry["target_kind"] = item.target_kind
        if row.exact_identity in shadowed_exact:
            shadowed.append(entry)
            continue
        containing = []
        ancestor = item.pointer
        while ancestor:
            ancestor = ancestor.rpartition("/")[0]
            containing.extend(by_route[row.relative_path].get(ancestor, ()))
        parent, _, index = item.pointer.rpartition("/")
        if index.isdigit() and any(
            parent == spec.source_pointer and int(index) not in spec.source_slot_indices
            for spec in containing
        ):
            entry["reason"] = "template-owned"
            owned.append(entry)
            continue
        groups = {
            roots[spec.layout_id] for spec in containing if any(
                item.pointer == slot.source_pointer or item.pointer.startswith(slot.source_pointer + "/")
                for slot in spec.slots
            )
        }
        if len(groups) > 1:
            raise ImportValidationError(f"leaf belongs to multiple publication groups: {row.relative_path}::{row.key}")
        if groups:
            entry["publication_group"] = next(iter(groups))
        entries.append(entry)
    active_leaves = len(entries)
    for spec in specs:
        document = relative_specs[spec.relative_path]
        entry = {
            "translation_file": spec.relative_path, "key": spec.key, "document": document.id,
            "json_pointer": spec.source_pointer, "original_sentinel": _sentinel(spec.canonical_original),
            "target_kind": "concat-layout", "layout_id": spec.layout_id,
            "runtime_path": document.id + spec.source_pointer, "publication_group": roots[spec.layout_id],
            "parent_layout_id": parents[spec.layout_id], "dependencies": list(children[spec.layout_id]),
            "captures": [{"slot": slot.number, "runtime_path": document.id + slot.runtime_path} for slot in spec.slots],
            "source_fingerprint": spec.source_fingerprint, "adapter": document.adapter, "adapter_version": 2,
            "source_document_sha256": document_records[document.id]["source_sha256"],
            "backend_evidence": backend_evidence_for_layout(
                "concat-v2", document.id, spec.source_pointer, spec.source_fingerprint,
                spec if preview_templates else None,
            ),
        }
        source_obb_sha256 = containers[document.container].get("source_obb_sha256")
        if isinstance(source_obb_sha256, str) and source_obb_sha256:
            entry["source_obb_sha256"] = source_obb_sha256
        entries.append(entry)
    legacy_leaves = sum(not _is_synthetic_template_key(row.key) for row in snapshot.rows)
    if legacy_leaves != active_leaves + len(owned) + len(shadowed):
        raise ImportValidationError("registry leaf classifications are not mutually exclusive")
    counts = {
        "legacy_leaf_rows": legacy_leaves, "legacy_active_leaf_targets": legacy_active_targets,
        "template_owned_rows": len(owned), "shadowed_aliases": len(shadowed), "template_rows": len(specs),
        "publication_groups": len(set(roots.values())), "physical_files": len(snapshot.relative_paths),
        "v3_active_targets": len(entries), "branch_flush_template_rows": 0, "branch_flush_windows": 0,
        "branch_flush_excluded": 0,
    }
    if review_only:
        counts["review_only_rows"] = len(review_only)
    return {
        **({"preview_templates": True} if preview_templates else {}),
        "schema": SCHEMA_V3, "exporter_version": EXPORTER_V3, "translation_paths": list(snapshot.relative_paths),
        "containers": [containers[key] for key in sorted(containers)],
        "documents": [document_records[key] for key in sorted(document_records)],
        "entries": sorted(entries, key=_entry_order),
        **({"template_owned": sorted(owned, key=_entry_order)} if owned else {}),
        "shadowed": sorted(f"{row.relative_path}::{row.key}" for row in shadowed_rows),
        "shadowed_entries": sorted(shadowed, key=_entry_order),
        "review_only_entries": sorted(review_only, key=_entry_order), "counts": counts,
    }


def build_registry_v3(
    translations_root: Path,
    source_root: Path,
    obb_root: Path | None,
    *,
    frozen_inventory: Mapping[str, object] | None = None,
    story_documents: Mapping[str, object] | None = None,
    snapshot: TranslationSnapshot | None = None,
    retained_containers: Mapping[str, Mapping[str, object]] | None = None,
    preview_templates: bool = False,
    source_discovery: dict[str, tuple[object, tuple[TemplateSpec, ...]]] | None = None,
) -> dict[str, object]:
    """Build v3, binding branch rows only with paired inventory and source evidence."""

    if (frozen_inventory is None) != (story_documents is None):
        raise ImportValidationError("branch-flush inventory and story documents must be supplied together")
    if snapshot is None:
        snapshot = load_translation_snapshot(
            Path(translations_root).resolve(strict=True), allowlist=AUTHORITATIVE_TRANSLATION_PATHS,
        )
    else:
        _validate_supplied_snapshot(snapshot)
    actual_branch = {row.exact_identity for row in snapshot.rows if _is_branch_flush_template_key(row.key)}
    if frozen_inventory is None:
        if actual_branch:
            raise ImportValidationError("branch-flush rows require inventory and story documents")
        return _build_registry_entries(snapshot, source_root, obb_root, retained_containers,
                                       preview_templates=preview_templates, source_discovery=source_discovery)

    audit = audit_branch_flush(story_documents, frozen_inventory)
    _validate_windows(audit)
    source_inventory_sha256 = audit.current_inventory_digest
    expected = set()
    for window in audit.accepted:
        relative = _BRANCH_FLUSH_FILES.get(window.document)
        if relative is None:
            raise ImportValidationError(
                f"branch-flush document has no translation route: {window.document}"
            )
        expected.add((relative, branch_flush_template_key(window), branch_flush_template_original(window)))
    missing = expected - actual_branch
    extra = actual_branch - expected
    if missing:
        relative, key, _ = min(missing)
        raise ImportValidationError(
            f"branch-flush synthetic translation row is missing: {relative}::{key}"
        )
    if extra:
        relative, key, _ = min(extra)
        raise ImportValidationError(
            f"stale branch-flush synthetic translation row: {relative}::{key}"
        )

    registry = _build_registry_entries(snapshot, source_root, obb_root, retained_containers,
                                       preview_templates=preview_templates, source_discovery=source_discovery)
    # ``branch_flush_inventory_sha256`` is part of the native v3 ABI and
    # therefore remains the digest of the persisted inventory supplied as
    # provenance.  The source-reproved digest is exposed by
    # ``BranchFlushAudit.current_inventory_digest`` for diagnostics; it must
    # not silently replace this frozen value when source and inventory drift.
    frozen_digest = getattr(audit, "frozen_inventory_digest", None)
    # A few callers inject a precomputed audit object (for example, migration
    # tooling and focused tests).  Recompute the frozen digest in that case so
    # the ABI field still carries explicit persisted provenance.
    if frozen_digest is None:
        frozen_digest = inventory_digest(frozen_inventory)
    registry["branch_flush_inventory_sha256"] = frozen_digest
    registry["source_inventory_sha256"] = source_inventory_sha256
    registry["branch_flush_contract"] = copy.deepcopy(HOOK_CONTRACT)

    entries = registry["entries"]
    leaf_entries: dict[tuple[str, str], dict[str, object]] = {}
    for entry in entries:
        if not isinstance(entry, dict) or entry.get("target_kind", "string") != "string":
            continue
        identity = (entry.get("document"), entry.get("json_pointer"))
        if not all(isinstance(value, str) for value in identity):
            continue
        if identity in leaf_entries:
            raise ImportValidationError("duplicate branch-flush registry leaf")
        leaf_entries[identity] = entry

    for window in audit.accepted:
        relative = _BRANCH_FLUSH_FILES[window.document]
        key = branch_flush_template_key(window)
        original = branch_flush_template_original(window)
        layout_id = branch_flush_layout_id(window)
        document_id = f"{window.document}-reference"
        captures = []
        members: list[dict[str, str]] = []
        slots: list[dict[str, object]] = []
        for binding in branch_flush_leaf_bindings(window):
            capture: dict[str, object] = {
                "kind": binding.kind,
                "path": binding.path,
                "branch": binding.branch,
                "occurrences": 1,
            }
            if binding.kind == "literal":
                capture["value"] = binding.text
                captures.append(capture)
                continue
            entry = leaf_entries.get((document_id, binding.path))
            if entry is None:
                raise ImportValidationError(
                    f"branch-flush registry leaf is missing: {document_id}{binding.path}"
                )
            sentinel = entry.get("original_sentinel")
            if not isinstance(sentinel, Mapping) or sentinel.get("value") != binding.text:
                raise ImportValidationError(
                    f"branch-flush registry leaf sentinel mismatch: {document_id}{binding.path}"
                )
            current_group = entry.get("publication_group")
            if current_group is not None and current_group != layout_id:
                raise ImportValidationError(
                    "branch-flush leaf belongs to multiple publication groups"
                )
            entry["publication_group"] = layout_id
            capture["slot"] = binding.slot
            captures.append(capture)
            member = {
                "relative_path": str(entry["translation_file"]),
                "key": str(entry["key"]),
                "original": str(sentinel["value"]),
            }
            if member in members:
                raise ImportValidationError(
                    "branch-flush slots do not have exact member closure"
                )
            members.append(member)
            slots.append(
                {
                    "slot": binding.slot,
                    "token": binding.token,
                    "source_pointer": binding.path,
                    "member": copy.deepcopy(member),
                }
            )
        document = story_documents[window.document]
        root_identity = {
            "relative_path": relative,
            "key": key,
            "original": original,
        }
        record = {
            "backend": "branch-flush-v1",
            "translation_file": relative,
            "key": key,
            "document": document_id,
            "json_pointer": window.source_pointer,
            "original_sentinel": _sentinel(original),
            "target_kind": "branch-flush-layout",
            "layout_id": layout_id,
            "publication_group": layout_id,
            "root": root_identity,
            "parent_runtime_path": window.document + window.source_pointer,
            "source_owner": window.document,
            "source_pointer": window.source_pointer,
            "source_window": list(window.window),
            "execution_path": _execution_path(document, window.source_pointer),
            "source_ordinal": [*source_pointer_ordinal(document, window.source_pointer), window.window[0]],
            "source_inventory_sha256": source_inventory_sha256,
            "window": list(window.window),
            "source_fingerprint": window.source_fingerprint,
            "members": members,
            "slots": slots,
            "captures": captures,
            "branch_captures": _branch_captures(window),
            "branch_paths": list(window.branch_paths),
            "hook_contract_id": HOOK_CONTRACT["contract_id"],
            "backend_evidence": backend_evidence_for_layout(
                "branch-flush-v1", document_id, window.source_pointer,
                window.source_fingerprint,
            ),
        }
        entries.append(record)

    entries.sort(key=_entry_order)
    counts = registry["counts"]
    branch_count = len(audit.accepted)
    counts["branch_flush_template_rows"] = branch_count
    counts["branch_flush_windows"] = branch_count
    counts["branch_flush_excluded"] = len(audit.excluded)
    counts["publication_groups"] += branch_count
    counts["v3_active_targets"] = len(entries)
    return registry


def rebuild_registry_v3_for_snapshot(
    snapshot: TranslationSnapshot,
    source_root: Path,
    prior_registry: Mapping[str, object],
    *,
    frozen_inventory: Mapping[str, object] | None = None,
    story_documents: Mapping[str, object] | None = None,
    review_only_rows: Sequence[TranslationRow] | None = None,
    preview_templates: bool = False,
    source_discovery: dict[str, tuple[object, tuple[TemplateSpec, ...]]] | None = None,
) -> dict[str, object]:
    """Rebuild the v3 registry for one exporter-owned output snapshot.

    The prior registry is migration evidence only: its retained OBB records are
    carried forward while source documents and every exact translation identity
    are rebuilt from ``snapshot``.  This keeps the compiler from comparing a
    newly discovered synthetic set with a stale registry.
    """

    if prior_registry.get("schema") != SCHEMA_V3:
        raise ImportValidationError("snapshot registry rebuild requires a v3 migration registry")
    containers_raw = prior_registry.get("containers")
    if not isinstance(containers_raw, list):
        raise ImportValidationError("migration registry containers are missing")
    retained: dict[str, Mapping[str, object]] = {}
    for record in containers_raw:
        if not isinstance(record, Mapping) or not isinstance(record.get("id"), str):
            raise ImportValidationError("migration registry container is invalid")
        if record["id"] in retained:
            raise ImportValidationError("duplicate migration registry container")
        retained[record["id"]] = record
    if registry_branch_flush_windows(prior_registry) and frozen_inventory is None:
        raise ImportValidationError(
            "rebuilding registered branch-flush windows requires inventory and story documents"
        )
    review_registry = prior_registry
    if review_only_rows is not None:
        # The exporter has already reconciled the input registry against the
        # source AST. Its output identities may replace retired input roots.
        review_registry = register_review_only_rows({"review_only_entries": []}, review_only_rows)
    runtime_snapshot, review_rows = partition_review_only_snapshot(snapshot, review_registry)
    registry = build_registry_v3(
        source_root,
        source_root,
        None,
        frozen_inventory=frozen_inventory,
        story_documents=story_documents,
        snapshot=runtime_snapshot,
        retained_containers=retained,
        preview_templates=preview_templates,
        source_discovery=source_discovery,
    )
    return register_review_only_rows(registry, review_rows)


__all__ = (
    "EXPORTER_V3",
    "HOOK_CONTRACT",
    "SCHEMA_V3",
    "build_registry_v3",
    "register_review_only_rows",
    "rebuild_registry_v3_for_snapshot",
    "registry_branch_flush_windows",
)
