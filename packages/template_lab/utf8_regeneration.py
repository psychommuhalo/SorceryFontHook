"""Staged UTF-8 translation consolidation and structured-template export.

This is intentionally a separate developer-tool target.  It consumes the two
review trees under ``utf8`` and a current structure snapshot, then publishes a
new ParaTranz tree only after the exact-identity merge and current template
export have completed.  The normal localization build never reads these
review trees.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import tempfile
import uuid
from concurrent.futures import ThreadPoolExecutor
from collections import Counter
from dataclasses import dataclass, replace
from datetime import datetime, timezone
from pathlib import Path, PurePosixPath
from typing import Any, Callable, Iterable, Mapping, Sequence

from packages.packager.core import (
    ImportValidationError,
    TranslationRow,
    TranslationSnapshot,
    _pointer_tokens,
    _snapshot_digest as _author_snapshot_digest,
    canonical_pointer,
    resolve_pointer,
)
from .building_block_body_coverage import (
    _postpositive_fragment_text,
    _postpositive_nullable,
)
from .body_boundary_templates import BodyTemplateCandidate
from .body_render_inventory import (
    _assemble_body_render_inventory, build_building_block_source_review_records,
)
from packages.packager.branch_flush import BranchFlushAudit, audit_branch_flush, inventory_digest
from packages.packager.primitives import SourceDocumentDigestCache
from packages.packager.registry_v3 import (
    HOOK_CONTRACT,
    SCHEMA_V3,
    rebuild_registry_v3_for_snapshot,
)
from packages.packager.branch_bindings import _branch_captures
from packages.packager.render_inventory import backend_evidence_for_layout
from packages.packager.review_only import review_only_entry_for_row
from .reports import (
    build_coverage_report,
    build_migration_report,
    build_template_export_diff,
    write_report_pair,
)
from .template_export import BodyReviewDiscovery, TemplateExportResult, discover_body_review, export_template_snapshot
from packages.packager.story_routes import AUTHORITATIVE_TRANSLATION_PATHS
from . import template_export
from .body_export_support import (
    _legacy_seed_index,
    _deterministic_key,
    body_candidate_context,
    refresh_body_row_context,
    seed_body_review_root_from_legacy,
)
from packages.packager.source_order import (
    direct_render_leaf_pointers,
    _building_block_anchors,
    source_occurrence_ordinal,
    source_window_ordinal,
)
from .context_sanitize import sanitize_context
from .utf8_merge import Utf8MergeResult, _logical_template_route, merge_utf8_translations
from .fixed_literal_ownership import (
    FixedLiteralOwnershipPlan,
    OWNERSHIP_SCHEMA,
    build_fixed_literal_ownership_plan,
    write_fixed_literal_ownership_plan,
)
from packages.packager.template_contracts import validate_no_template_fixed_literal_rows
from .review_index_schema import load_review_index, validate_review_index
from .template_content_audit import audit_candidate as audit_template_content


SCHEMA = "sorcery-utf8-paratranz-regeneration/v1"
RETIRED_ARCHIVE_SCHEMA = "sorcery-retired-fixed-translations/v1"
_TEMPLATE_TOKEN = re.compile(r"⟦[^⟦⟧]*⟧")
_FATAL_MERGE_CONFLICTS = frozenset(
    {
        "invalid_shard_set",
        "incomplete_shard_set",
        "duplicate_canonical_route",
        "duplicate_shard_part",
        "duplicate_template_route",
        "duplicate_template_source_route",
        "duplicate_complete_identity",
        "duplicate_template_identity",
    }
)
DEFAULT_WORKERS = 8


@dataclass(frozen=True)
class Utf8RegenerationResult:
    output_dir: Path
    routes: int
    rows: int
    merge: Utf8MergeResult
    registry_path: Path
    manifest_path: Path


def _read_json(path: Path) -> object:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ImportValidationError(f"invalid JSON input: {path}") from exc


def _load_exact_authority(path: Path) -> object:
    value = _read_json(path)
    # The merge helper accepts either a snapshot-like object exposing rows or
    # a sequence/mapping of exact identities.  Keep JSON as plain structures;
    # its identity reader deliberately ignores translation/context metadata.
    if isinstance(value, dict) and "rows" not in value:
        return value
    if isinstance(value, (dict, list)):
        return value
    raise ImportValidationError(
        "template snapshot or expected identity input must be a JSON array/object"
    )


def _validate_prior_ownership_payload(value: object, *, label: str) -> object:
    """Validate the serialized shape used for cumulative ownership input.

    ``FixedLiteralOwnershipPlan`` remains accepted for Python callers.  Files
    supplied by the production CLI must be the formal report so a flattened
    removal list cannot be smuggled in as prior authority.
    """

    if isinstance(value, FixedLiteralOwnershipPlan):
        return value
    if not isinstance(value, Mapping):
        raise ImportValidationError(f"{label} must be a fixed-literal ownership object")
    if value.get("schema") != OWNERSHIP_SCHEMA:
        raise ImportValidationError(f"{label} has unsupported schema")
    claims = value.get("claims")
    if not isinstance(claims, list) or not all(isinstance(item, Mapping) for item in claims):
        raise ImportValidationError(f"{label} claims must be an array")
    removal_plan = value.get("removal_plan")
    if not isinstance(removal_plan, Mapping):
        raise ImportValidationError(f"{label} requires removal_plan")
    if removal_plan.get("schema") != OWNERSHIP_SCHEMA:
        raise ImportValidationError(f"{label} removal_plan has unsupported schema")
    removals = removal_plan.get("allowed_removed_active")
    if not isinstance(removals, list) or not all(
        isinstance(item, Mapping) for item in removals
    ):
        raise ImportValidationError(f"{label} removal_plan must contain an array")
    return value


def _validate_prior_retired_archive_payload(value: object, *, label: str) -> object:
    """Validate the serialized retired-translation archive envelope."""

    if not isinstance(value, Mapping):
        raise ImportValidationError(f"{label} must be a retired-translation object")
    if value.get("schema") != RETIRED_ARCHIVE_SCHEMA:
        raise ImportValidationError(f"{label} has unsupported schema")
    records = value.get("records")
    if not isinstance(records, list) or not all(
        isinstance(item, Mapping) for item in records
    ):
        raise ImportValidationError(f"{label} records must be an array")
    return value


def _validate_prior_inputs(
    prior_ownership: object | Path | None,
    prior_retired_archive: object | Path | None,
    *,
    output_dir: Path | None = None,
) -> tuple[object | None, object | None]:
    """Load and validate the paired prior ownership inputs.

    Prior ownership and its retired-value archive form one provenance unit.  A
    path is checked against the output before reading it; this also lets the
    CLI reject unsafe arguments when the generator is mocked in a test.
    """

    if (prior_ownership is None) != (prior_retired_archive is None):
        raise ImportValidationError(
            "prior ownership and prior retired archive must be supplied together"
        )
    if prior_ownership is None:
        return None, None

    output = Path(output_dir).resolve(strict=False) if output_dir is not None else None

    def load(value: object, *, label: str, schema: str) -> object:
        if isinstance(value, (str, Path)):
            path = Path(value).resolve(strict=False)
            if output is not None and (
                path == output
                or path.is_relative_to(output)
                or output.is_relative_to(path)
            ):
                raise ImportValidationError(
                    f"{label} must not overlap output: {path} <> {output}"
                )
            if not path.is_file():
                raise ImportValidationError(f"{label} must be a file: {value}")
            loaded = _read_json(path)
        else:
            loaded = value
        if schema == OWNERSHIP_SCHEMA:
            return _validate_prior_ownership_payload(loaded, label=label)
        return _validate_prior_retired_archive_payload(loaded, label=label)

    return (
        load(prior_ownership, label="prior ownership", schema=OWNERSHIP_SCHEMA),
        load(
            prior_retired_archive,
            label="prior retired archive",
            schema=RETIRED_ARCHIVE_SCHEMA,
        ),
    )


def _validate_prior_review_inputs(
    prior_review_root: object | Path | None,
    prior_template_groups: object | Path | None,
    prior_review_index: object | Path | None,
    *,
    output_dir: Path | None = None,
) -> tuple[Path | None, Path | None, object | None]:
    """Resolve one explicit prior review-artifact source.

    A prior candidate root is a self-contained pair of reports.  Callers that
    keep reports separately must provide both template-groups and review-index
    paths.  This boundary deliberately never treats ``structure_root`` as a
    prior review source.
    """

    explicit_values = (prior_template_groups, prior_review_index)
    if prior_review_root is not None and any(value is not None for value in explicit_values):
        raise ImportValidationError(
            "prior review root cannot be combined with prior template groups or review index"
        )
    if (prior_template_groups is None) != (prior_review_index is None):
        raise ImportValidationError(
            "prior template groups and prior review index must be supplied together"
        )
    if prior_review_root is None and prior_template_groups is None:
        return None, None, None

    output = Path(output_dir).resolve(strict=False) if output_dir is not None else None

    def resolve_path(value: object, *, label: str, directory: bool) -> Path:
        if not isinstance(value, (str, Path)):
            raise ImportValidationError(f"{label} must be a filesystem path")
        path = Path(value).resolve(strict=False)
        if output is not None and (
            path == output
            or path.is_relative_to(output)
            or output.is_relative_to(path)
        ):
            raise ImportValidationError(f"{label} must not overlap output: {path} <> {output}")
        if directory:
            if not path.is_dir():
                raise ImportValidationError(f"{label} must be a directory: {value}")
        elif not path.is_file():
            raise ImportValidationError(f"{label} must be a file: {value}")
        return path

    def read_review_index(path: Path) -> Mapping:
        try:
            return load_review_index(path)
        except (OSError, UnicodeError, ValueError, json.JSONDecodeError) as exc:
            raise ImportValidationError(f"invalid prior review index: {path}") from exc

    if prior_review_root is not None:
        root = resolve_path(prior_review_root, label="prior review root", directory=True)
        groups = resolve_path(
            root / "reports" / "template-groups.json",
            label="prior template groups",
            directory=False,
        )
        index = resolve_path(
            root / "reports" / "review-index.json",
            label="prior review index",
            directory=False,
        )
        return root, None, read_review_index(index)

    groups = resolve_path(
        prior_template_groups,
        label="prior template groups",
        directory=False,
    )
    if isinstance(prior_review_index, (str, Path)):
        index = resolve_path(
            prior_review_index,
            label="prior review index",
            directory=False,
        )
        payload = read_review_index(index)
    else:
        try:
            payload = validate_review_index(prior_review_index)
        except (TypeError, ValueError) as exc:
            raise ImportValidationError("prior review index must be a valid object") from exc
    return None, groups, payload


def _ensure_inputs(
    complete_root: Path,
    template_root: Path,
    source_root: Path,
    structure_root: Path,
    output_dir: Path,
    authority_paths: Sequence[Path] = (),
) -> tuple[Path, Path, Path, Path, Path]:
    roots = []
    for label, value in (
        ("complete", complete_root),
        ("template", template_root),
        ("source", source_root),
        ("structure", structure_root),
    ):
        resolved = Path(value).resolve(strict=True)
        if not resolved.is_dir():
            raise ImportValidationError(f"{label} input must be a directory: {value}")
        roots.append(resolved)
    output = Path(output_dir).resolve(strict=False)
    if output.exists():
        raise ImportValidationError(f"output already exists: {output_dir}")
    for root in roots:
        if output.is_relative_to(root) or root.is_relative_to(output):
            raise ImportValidationError(f"output overlaps input: {output_dir} <> {root}")
    for authority_path in authority_paths:
        authority = Path(authority_path).resolve(strict=True)
        if not authority.is_file():
            raise ImportValidationError(f"identity authority must be a file: {authority_path}")
        if output.is_relative_to(authority) or authority.is_relative_to(output):
            raise ImportValidationError(f"output overlaps identity authority: {output_dir}")
        if any(authority.is_relative_to(root) for root in roots):
            raise ImportValidationError(
                f"identity authority must not be inside an input root: {authority_path}"
            )
    output.parent.mkdir(parents=True, exist_ok=True)
    return (*roots, output)


def _registry_route_order(path: Path | None) -> tuple[str, ...]:
    """Return the prior registry's route presentation order when available.

    A registry is allowed to be stale: regeneration follows the files that
    are actually present in ``structure_root`` and merely uses this order as
    a hint for routes that still exist.  New routes are appended in stable
    path order and removed routes disappear naturally.
    """

    if path is None:
        return ()
    value = _read_json(path)
    if not isinstance(value, Mapping):
        return ()
    raw = value.get("translation_paths")
    if not isinstance(raw, list):
        return ()
    routes: list[str] = []
    for route in raw:
        if not isinstance(route, str):
            continue
        parsed = PurePosixPath(route)
        if parsed.is_absolute() or any(part in ("", ".", "..") for part in parsed.parts):
            continue
        if route not in routes:
            routes.append(route)
    return tuple(routes)


def _validated_workers(workers: int) -> int:
    if isinstance(workers, bool) or not isinstance(workers, int) or workers < 1:
        raise ImportValidationError("workers must be a positive integer")
    return min(workers, DEFAULT_WORKERS)


def _parallel_ordered(
    values: Sequence[Any],
    worker: Callable[[Any], Any],
    *,
    workers: int = DEFAULT_WORKERS,
) -> list[Any]:
    """Apply independent work in input order with a bounded worker pool.

    ``Executor.map`` is deliberately used instead of completion-order
    collection: route order is part of the regeneration contract, while the
    actual sorting and all writes remain in the calling thread.  Small inputs
    stay synchronous so a one-route regeneration pays no thread setup cost.
    """

    worker_count = _validated_workers(workers)
    items = tuple(values)
    if len(items) <= 1 or worker_count == 1:
        return [worker(value) for value in items]
    with ThreadPoolExecutor(
        max_workers=min(worker_count, len(items)),
        thread_name_prefix="utf8-regeneration",
    ) as executor:
        return list(executor.map(worker, items))


def _read_structure_route(
    root: Path,
    relative: str,
) -> tuple[tuple[TranslationRow, ...], dict[tuple[str, str, str], int]]:
    """Read and validate one independent structure route."""

    path = root.joinpath(*PurePosixPath(relative).parts)
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ImportValidationError(f"invalid structure JSON: {path}") from exc
    if not isinstance(raw, list):
        raise ImportValidationError(f"structure route must be a JSON array: {relative}")
    rows: list[TranslationRow] = []
    ordinals: dict[tuple[str, str, str], int] = {}
    for index, value in enumerate(raw):
        if not isinstance(value, dict):
            raise ImportValidationError(f"structure row must be an object: {relative}[{index}]")
        required = {"key", "original", "translation", "stage"}
        allowed = required | {"context"}
        if set(value) - allowed or not required <= set(value):
            raise ImportValidationError(f"invalid structure row fields: {relative}[{index}]")
        if any(type(value[field]) is not str for field in ("key", "original", "translation")):
            raise ImportValidationError(f"structure row text fields must be strings: {relative}[{index}]")
        if isinstance(value["stage"], bool) or not isinstance(value["stage"], int):
            raise ImportValidationError(f"structure row stage must be an integer: {relative}[{index}]")
        context = value.get("context")
        if context is not None and not isinstance(context, str):
            raise ImportValidationError(f"structure row context must be a string: {relative}[{index}]")
        row = TranslationRow(
            relative,
            value["key"],
            value["original"],
            value["translation"],
            value["stage"],
            context,
        )
        if row.exact_identity in ordinals:
            raise ImportValidationError(
                f"duplicate structure identity: {relative}::{row.key}"
            )
        ordinals[row.exact_identity] = index
        rows.append(row)
    return tuple(rows), ordinals


def _load_physical_structure(
    root: Path,
    *,
    route_order: Sequence[str] = (),
    workers: int = DEFAULT_WORKERS,
) -> tuple[TranslationSnapshot, dict[tuple[str, str, str], int]]:
    """Load the current structure tree without sorting rows by identity.

    ``core.load_translation_snapshot`` is intentionally canonical and sorts
    rows for registry identity.  The structure seed also needs the physical
    ParaTranz order, however, so this developer target reads each JSON array
    directly and records a per-route ordinal.  The canonical snapshot digest
    remains independent of this presentation detail.
    """

    actual_set = {
        path.relative_to(root).as_posix()
        for path in root.rglob("*.json")
        if path.is_file()
    }
    if not actual_set:
        raise ImportValidationError("structure root contains no JSON translation routes")
    # The current structure tree is the route authority.  A prior registry is
    # only a presentation hint, so it cannot reject added/removed routes.
    preferred = tuple(route for route in route_order if route in actual_set)
    actual = preferred + tuple(sorted(actual_set - set(preferred)))
    rows: list[TranslationRow] = []
    ordinals: dict[tuple[str, str, str], int] = {}
    route_values = _parallel_ordered(
        actual,
        lambda relative: _read_structure_route(root, relative),
        workers=workers,
    )
    for route_rows, route_ordinals in route_values:
        rows.extend(route_rows)
        ordinals.update(route_ordinals)
    relative_paths = tuple(actual)
    return TranslationSnapshot(tuple(rows), relative_paths, _snapshot_digest(rows, relative_paths)), ordinals


def _rows_by_identity(
    result: Utf8MergeResult,
    expected_routes: Sequence[str] = (),
) -> dict[tuple[str, str, str], dict[str, Any]]:
    rows: dict[tuple[str, str, str], dict[str, Any]] = {}
    expected = set(expected_routes)
    for route in result.routes:
        # ``merge_utf8_translations`` reports the complete-route basename,
        # while canonical ParaTranz routes append ``.json`` (including the
        # historical ``.json.json`` Sorcery1/Sorcery2 documents).  Prefer the
        # exact current structure route before applying the generic alias.
        logical_route = (
            route.route
            if route.route in expected
            else f"{route.route}.json"
            if f"{route.route}.json" in expected
            else _logical_template_route(route.route)
        )
        for row in route.rows:
            identity = (logical_route, str(row["key"]), str(row["original"]))
            if identity in rows:
                raise ImportValidationError(f"duplicate merged identity: {identity[0]}::{identity[1]}")
            rows[identity] = dict(row)
    return rows


def _ordinary_source_pointers(
    snapshot: TranslationSnapshot,
    source_root: Path,
    *,
    audit_out: dict[str, Any] | None = None,
) -> dict[tuple[str, str, str], str]:
    """Resolve ordinary rows to their exact current-source JSON pointers."""

    synthetic_suffixes = (
        ".__template__",
        ".__body_template__",
        ".__postpositive_template__",
    )
    ordinary = tuple(
        row for row in snapshot.rows if not row.key.endswith(synthetic_suffixes)
    )
    if not ordinary:
        return {}
    audit = audit_out if audit_out is not None else {}
    audit.update(schema="sorcery-source-pointer-input-roles/v1", status="RESOLVING",
                 ordinary_rows=len(ordinary), static_catalog_routes={}, resolved_story_rows=0)
    by_route: dict[str, list[TranslationRow]] = {}
    for row in snapshot.rows:
        by_route.setdefault(row.relative_path, []).append(row)
    try:
        # Static inventory transport intentionally collapses occurrences. Use
        # the exporter's native, no-template catalog proof; never make one
        # ambiguous catalog key erase exact story ownership for every route.
        catalog = template_export._catalog_passthrough_routes(by_route, source_root)
        audit["static_catalog_routes"] = {
            relative: {"role": "static-catalog-transport", "physical_rows_preserved": True,
                       "occurrence_pointer_claim": False,
                       "identities": [{"key": row.key, "original": row.original} for row in rows]}
            for relative, rows in catalog.items()
        }
        story_rows = tuple(row for row in ordinary if row.relative_path not in catalog)
        _, _, resolved = template_export._resolve_rows(story_rows, source_root) if story_rows else ({}, {}, ())
    except OSError as exc:
        # Lightweight fixture/adapter callers may have no resolvable story
        # document. Record this non-proof explicitly; it authorizes no removal.
        audit.update(status="UNBOUND", diagnostic=str(exc))
        return {}
    except ImportValidationError as exc:
        audit.update(status="FAIL", diagnostic=str(exc))
        raise ImportValidationError(f"ordinary story source-pointer resolution failed: {exc}") from exc
    audit.update(status="SOURCE_RESOLVED" if by_route else "UNQUALIFIED_LEGACY",
                 resolved_story_rows=len(resolved))
    return {item.row.exact_identity: item.pointer for item in resolved}


def _write_snapshot(root: Path, snapshot: TranslationSnapshot) -> None:
    by_route: dict[str, list[TranslationRow]] = {
        relative: [] for relative in snapshot.relative_paths
    }
    for row in snapshot.rows:
        if row.relative_path not in by_route:
            raise ImportValidationError(f"snapshot row has an unknown route: {row.relative_path}")
        by_route[row.relative_path].append(row)
    for relative, rows in by_route.items():
        target = root.joinpath(*PurePosixPath(relative).parts)
        target.parent.mkdir(parents=True, exist_ok=True)
        records = [
            {
                "key": row.key,
                "original": row.original,
                "translation": row.translation,
                "stage": row.stage,
                **({"context": row.context} if row.context is not None else {}),
            }
            for row in rows
        ]
        target.write_text(
            json.dumps(records, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
            newline="\n",
        )


def _root_translation_has_chinese_body(translation: object) -> bool:
    """Require translated fixed prose outside template tokens and markup.

    This migration targets the Chinese locale.  A non-empty skeleton made
    only of slots, BR tags, punctuation, or English is not a replacement for
    retired fixed translations, even when its slot identities are valid.
    """

    if not isinstance(translation, str):
        return False
    body = re.sub(r"<[^>]*>", "", _TEMPLATE_TOKEN.sub("", translation))
    return bool(re.search(r"[\u3400-\u4dbf\u4e00-\u9fff]", body))


def _merged_root_has_usable_translation(
    root: TranslationRow,
    merged: Mapping[tuple[str, str, str], Mapping[str, Any]],
    replacements: Mapping[tuple[str, str, str], TranslationRow],
) -> bool:
    """Require an exact merged carrier before absorbing fixed legacy rows.

    Ownership discovery intentionally works from the current structure/source
    snapshot.  That is enough to identify *which* fixed rows a root could own,
    but it is not enough to prove that the staged UTF-8 merge actually carried
    the root translation forward.  A stale structure root must therefore not
    authorize deletion by itself.  Generic legacy body keys are accepted only
    through the explicit replacement relation recorded by discovery; no text
    or key-prefix matching is involved.
    """

    root_identities = [root.exact_identity]
    root_identities.extend(
        legacy_identity
        for legacy_identity, replacement in replacements.items()
        if replacement.exact_identity == root.exact_identity
    )
    for identity in root_identities:
        source = merged.get(identity)
        if source is None:
            continue
        translation = source.get("translation")
        # Match migration's exact-carrier precedence: a present canonical
        # row wins over a legacy alias, including when it is unusable.  An
        # older alias must not authorize removal for a broken current root.
        return (
            translation != root.original
            and _root_translation_has_chinese_body(translation)
            and _root_translation_has_exact_tokens(root, translation)
        )
    return False


def _normalize_retired_archive(value: object | None) -> tuple[dict[str, Any], ...]:
    """Read prior retired rows as provenance, never as active-row authority."""

    if value is None:
        return ()
    if isinstance(value, Mapping):
        raw = value.get("records")
    elif isinstance(value, Sequence) and not isinstance(value, (str, bytes, bytearray)):
        raw = value
    else:
        return ()
    if not isinstance(raw, Sequence) or isinstance(raw, (str, bytes, bytearray)):
        return ()
    records: list[dict[str, Any]] = []
    seen: set[str] = set()
    for item in raw:
        if not isinstance(item, Mapping):
            continue
        record = dict(item)
        identity = record.get("identity")
        root = record.get("root_identity")
        pointer = record.get("source_pointer")
        translation = record.get("translation")
        stage = record.get("stage")
        context = record.get("context")
        if (
            not isinstance(identity, Mapping)
            or not isinstance(root, Mapping)
            or not all(isinstance(identity.get(field), str) for field in ("translation_file", "key", "original"))
            or not all(isinstance(root.get(field), str) for field in ("translation_file", "key", "original"))
            or not isinstance(pointer, str)
            or not pointer.startswith("/")
            or not isinstance(translation, str)
            or isinstance(stage, bool)
            or not isinstance(stage, int)
            or (context is not None and not isinstance(context, str))
        ):
            continue
        serialized = json.dumps(record, ensure_ascii=False, sort_keys=True)
        if serialized in seen:
            continue
        seen.add(serialized)
        records.append(record)
    return tuple(records)


def _merge_export_source_retirement_archive(
    existing: Sequence[Mapping[str, Any]], export_result: object,
    output_snapshot: TranslationSnapshot,
) -> list[dict[str, Any]]:
    """Bind final exporter source-role evidence into the normal archive.

    This is provenance, not a removal or author-approval authority. The final
    exporter callback may retire empty source occurrences after seed migration;
    those exact pristine/current fields must not disappear from the normal report.
    """
    records = [dict(record) for record in existing]
    physical = {row.exact_identity: row for row in output_snapshot.rows}
    for removed in getattr(export_result, "removed_legacy_literals", ()):
        try:
            proof = json.loads(removed.evidence)
        except (TypeError, ValueError):
            continue  # Older translation migrations retain their own archive.
        if not isinstance(proof, Mapping) or proof.get("contract") != "source-only-current-parent-empty-fixed-retirement/v1":
            continue
        identity = (removed.relative_path, removed.key, removed.original)
        parent_identity = (removed.template_relative_path, removed.template_key, removed.template_original)
        parent = physical.get(parent_identity)
        matching = [item for item in proof.get("fixed_carriers", ())
                    if isinstance(item, Mapping) and isinstance(item.get("current_carrier_five_fields"), Mapping)
                    and tuple(item["current_carrier_five_fields"].get(field)
                              for field in ("relative_path", "key", "original")) == identity]
        if (identity in physical or parent is None or len(matching) != 1
            or proof.get("current_parent_identity") != list(parent_identity)
            or proof.get("author_approval_or_stage_promotion") is not False
            or (parent.translation, parent.stage) != (removed.template_translation, removed.template_stage)):
            raise ImportValidationError("final source retirement archive physical binding mismatch: " + repr(identity))
        item = matching[0]
        current, pristine = item["current_carrier_five_fields"], item.get("pristine_author_five_fields")
        if (not isinstance(pristine, Mapping) or not isinstance(item.get("source_pointer"), str)
            or tuple(pristine.get(field) for field in ("relative_path", "key", "original")) != identity
            or (current.get("translation"), current.get("stage")) != (removed.translation, removed.stage)
            or current.get("translation") != "" or current.get("stage") != 0
            or pristine.get("translation") != "" or pristine.get("stage") != 0):
            raise ImportValidationError("final source retirement archive pristine binding mismatch: " + repr(identity))
        for role, value in (("export-current", current), ("pristine-author", pristine)):
            records.append({"identity": dict(zip(("translation_file", "key", "original"), identity)),
                "source_pointer": item["source_pointer"],
                **{field: value.get(field) for field in ("translation", "stage", "context")},
                "root_identity": dict(zip(("translation_file", "key", "original"), parent_identity)),
                "root_translation": parent.translation, "reason": proof["contract"],
                "source_snapshot": role, "source_binding": proof})
    return _dedupe_archive_records(records)


def _archive_records_for_segment(
    archive: Sequence[Mapping[str, Any]],
    segment: object,
    root_identity: tuple[str, str, str],
) -> tuple[dict[str, Any], ...]:
    """Return prior archive variants matching one exact historical occurrence."""

    identity = getattr(segment, "identity", None)
    pointer = getattr(segment, "source_pointer", None)
    if not isinstance(identity, tuple) or not isinstance(pointer, str):
        return ()
    result: list[dict[str, Any]] = []
    for raw in archive:
        item = dict(raw)
        if (
            item.get("identity") == {
                "translation_file": identity[0],
                "key": identity[1],
                "original": identity[2],
            }
            and item.get("root_identity") == {
                "translation_file": root_identity[0],
                "key": root_identity[1],
                "original": root_identity[2],
            }
            and item.get("source_pointer") == pointer
        ):
            result.append(item)
    return tuple(result)


def _dedupe_archive_records(records: Iterable[Mapping[str, Any]]) -> list[dict[str, Any]]:
    """Deduplicate byte-equivalent archive records deterministically."""

    unique: dict[str, dict[str, Any]] = {}
    for record in records:
        item = dict(record)
        unique.setdefault(
            json.dumps(item, ensure_ascii=False, sort_keys=True), item
        )
    return list(unique.values())


def _root_translation_has_exact_tokens(root: TranslationRow, translation: object) -> bool:
    """Check a merged root skeleton before it can authorize fixed removal."""

    if not isinstance(translation, str) or (translation != " " and not translation.strip()):
        return False
    expected_tokens = Counter(_TEMPLATE_TOKEN.findall(root.original))
    actual_tokens = Counter(_TEMPLATE_TOKEN.findall(translation))
    return (
        actual_tokens == expected_tokens
        and translation.count("⟦") == len(actual_tokens)
        and translation.count("⟧") == len(actual_tokens)
    )


def _migrate_into_structure(
    structure: TranslationSnapshot,
    merged: Mapping[tuple[str, str, str], Mapping[str, Any]],
    *,
    ordinary_source_pointers: Mapping[tuple[str, str, str], str] | None = None,
    claimed_legacy_identities: set[tuple[str, str, str]] | None = None,
    legacy_replacements: Mapping[
        tuple[str, str, str], TranslationRow
    ] | None = None,
    source_documents: Mapping[str, object] | None = None,
    root_rows: Sequence[TranslationRow] | None = None,
    ownership_plan_out: dict[str, Any] | None = None,
    prior_ownership: object | None = None,
    prior_retired_archive: object | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> tuple[TranslationSnapshot, int]:
    """Migrate exact rows, replacing any claimed legacy body identity in place.

    A complete body/postpositive root exclusively owns every direct literal in
    its source window.  Those fixed strings remain editable inside the root
    and must never also survive as ordinary translator-facing rows.  Exact
    source pointers identify only direct ``/window/index`` children; branch,
    sequence and shared-BuildingBlock leaves use deeper/other pointers and are
    therefore preserved.

    A body root may have been exported with the generic ``.__template__``
    suffix before the canonical ``.__body_template__`` key existed.  The
    discovery pass records that exact claim (route, source text, pointer and
    window) and supplies the replacement row.  Keeping the claim here means
    the old row is never copied into the seed and the replacement retains its
    translation while the normal body refresh can update its context later.
    """

    claimed = claimed_legacy_identities or set()
    if document_digest_cache is None:
        document_digest_cache = SourceDocumentDigestCache()
    replacements = legacy_replacements or {}
    source_pointers = ordinary_source_pointers or {}
    prior_archive = _normalize_retired_archive(prior_retired_archive)
    if claimed and not claimed <= set(replacements):
        missing = sorted(claimed - set(replacements))
        raise ImportValidationError(
            "legacy body claim has no replacement row: "
            + ", ".join(f"{route}::{key}" for route, key, _ in missing)
        )
    structure_identities = {row.exact_identity for row in structure.rows}
    replacement_identities = [
        replacement.exact_identity
        for replacement in replacements.values()
        if replacement.exact_identity not in claimed
    ]
    if len(replacement_identities) != len(set(replacement_identities)):
        raise ImportValidationError("duplicate legacy body replacement identity")
    if set(replacement_identities) & structure_identities:
        raise ImportValidationError("legacy body replacement already exists in structure")

    # The source-AST plan is the sole ownership/removal authority whenever
    # the current documents are available.  Before building the final plan,
    # materialize an empty root from its exact fixed carriers.  This ordering
    # matters: a plan built against the still-empty structure root would mark
    # the whole group preserved forever, while a plan built after a successful
    # AST merge can safely remove the fixed rows.
    covered_fixed_identities: set[tuple[str, str, str]] = set()
    if source_documents is not None:
        selected_roots = tuple(root_rows or (*structure.rows, *replacements.values()))
        initial_plan = build_fixed_literal_ownership_plan(
            structure.rows,
            source_documents=source_documents,
            ordinary_source_pointers=source_pointers,
            root_rows=selected_roots,
            prior_ownership=prior_ownership,
            document_digest_cache=document_digest_cache,
        )
        structure_rows = list(structure.rows)
        original_structure_by_identity = {row.exact_identity: row for row in structure.rows}
        structure_by_identity = {
            row.exact_identity: row for row in structure_rows
        }
        merged_for_migration: dict[tuple[str, str, str], Mapping[str, Any]] = dict(merged)
        carrier_stages = {row.exact_identity: row.stage for row in structure.rows}
        claims_by_template = {
            claim.template: claim for claim in initial_plan.claims
        }
        # Discovery can find complete source roots that have never existed in
        # the physical structure.  Process that exact union before deciding
        # ownership; iterating only structure_rows leaves those roots blank.
        migration_candidates = dict(structure_by_identity)
        for row in selected_roots:
            migration_candidates.setdefault(row.exact_identity, row)
        replacement_sources = {
            replacement.exact_identity: identity for identity, replacement in replacements.items()
        }
        for row in migration_candidates.values():
            claim = claims_by_template.get(row.exact_identity)
            merged_row = merged.get(row.exact_identity)
            if merged_row is None and row.exact_identity in replacement_sources:
                merged_row = merged.get(replacement_sources[row.exact_identity])
            candidate = row
            if merged_row is not None and _root_translation_has_exact_tokens(
                row, merged_row.get("translation")
            ):
                # A valid merged root is the authoritative carrier even when
                # the physical structure snapshot still has an empty draft.
                candidate = replace(row, translation=merged_row["translation"])
            if (
                claim is not None
                and not claim.excluded
                and claim.disposition != "ambiguous"
                and (
                    (candidate.translation == "" and candidate.stage == 0)
                    or candidate.translation == candidate.original
                )
            ):
                seeded = _seed_empty_root_from_fixed_claim(
                    candidate, claim, merged, source_documents, carrier_stages=carrier_stages,
                    document_digest_cache=document_digest_cache,
                )
                if seeded is not None:
                    candidate = seeded
                    # The synthesized root is now a successful merged carrier;
                    # keep its exact identity in this local merge view so the
                    # existing guard cannot remove fixed rows without output.
                    merged_for_migration[row.exact_identity] = {
                        "translation": seeded.translation,
                        "context": row.context,
                    }
            if candidate != row:
                structure_by_identity[candidate.exact_identity] = candidate

        structure_rows = [structure_by_identity[row.exact_identity] for row in structure_rows]

        effective_roots = tuple(
            structure_by_identity.get(row.exact_identity, row)
            for row in selected_roots
        )
        plan = build_fixed_literal_ownership_plan(
            tuple(structure_rows),
            source_documents=source_documents,
            ordinary_source_pointers=source_pointers,
            root_rows=effective_roots,
            prior_ownership=prior_ownership,
            document_digest_cache=document_digest_cache,
        )
        # The ownership plan proves source-level containment, while the
        # merged snapshot proves that the translated root exists in this
        # regeneration.  Keep an absorbed claim all-or-nothing when the
        # latter proof is absent; otherwise a stale structure root could make
        # us delete every fixed fallback row without emitting its replacement.
        roots_by_identity = {row.exact_identity: row for row in effective_roots}

        def preserve_unmigrated_translation(claim: Any) -> Any:
            if claim.disposition != "absorbed":
                return claim
            root = roots_by_identity[claim.template]
            reason = None
            if root.translation == root.original:
                reason = "root-source-copy"
            elif not _root_translation_has_chinese_body(root.translation):
                reason = "root-no-chinese-body"
            elif not _merged_root_has_usable_translation(root, merged_for_migration, replacements):
                reason = "root-merged-translation-missing"
            elif any(
                not _archive_records_for_segment(prior_archive, segment, claim.template)
                for segment in claim.segments
                if getattr(segment, "is_historical", False)
            ):
                # A historical ownership claim without its retired value is
                # incomplete.  Keep the live carriers (if any) and fail closed
                # instead of claiming provenance that cannot be archived.
                reason = "prior-retired-archive-missing"
            # A complete translated root owns the proven fixed structure.
            # Its Chinese may legitimately rephrase an older fragment; the
            # retired exact translations are archived below, never substituted
            # into the authored root or used to discover source ownership.
            return replace(claim, disposition="preserved", reason=reason) if reason else claim

        guarded_claims = tuple(preserve_unmigrated_translation(claim) for claim in plan.claims)
        if guarded_claims != plan.claims:
            plan = FixedLiteralOwnershipPlan(guarded_claims)
        # Materialize a newly translated discovery only after the complete
        # plan accepts it.  Put it at the first retired carrier, preserving
        # existing physical order; the normal source-order pass then places
        # the complete group.  Legacy replacements already have an output
        # position and must not be inserted a second time.
        replacement_targets = {row.exact_identity for row in replacements.values()}
        discovered_insertions: dict[tuple[str, str, str], list[TranslationRow]] = {}
        structure_positions = {row.exact_identity: index for index, row in enumerate(structure_rows)}
        for claim in plan.absorbed:
            if claim.template in structure_positions or claim.template in replacement_targets:
                continue
            anchor = min(claim.segments, key=lambda segment: structure_positions[segment.identity])
            discovered_insertions.setdefault(anchor.identity, []).append(roots_by_identity[claim.template])
        if discovered_insertions:
            structure_rows = [
                candidate
                for row in structure_rows
                for candidate in (*discovered_insertions.get(row.exact_identity, ()), row)
            ]
        if ownership_plan_out is not None:
            ownership_plan_out["plan"] = plan
            retired: list[dict[str, Any]] = []
            for claim in plan.absorbed:
                root = roots_by_identity[claim.template]
                for segment in claim.segments:
                    if segment.is_historical:
                        continue
                    carrier = original_structure_by_identity[segment.identity]
                    original_value = {
                        "translation": carrier.translation,
                        "stage": carrier.stage,
                        "context": carrier.context,
                    }
                    variants = [("structure", original_value)]
                    merged_value = merged.get(segment.identity)
                    if merged_value is not None:
                        effective_value = {
                            field: merged_value.get(field, original_value[field])
                            for field in original_value
                        }
                        if effective_value != original_value:
                            variants.append(("merged", effective_value))
                    for source_snapshot, value in variants:
                        retired.append({
                            "identity": {
                                "translation_file": segment.identity[0],
                                "key": segment.identity[1],
                                "original": segment.identity[2],
                            },
                            "source_pointer": segment.source_pointer,
                            **value,
                            "root_identity": {
                                "translation_file": root.relative_path,
                                "key": root.key,
                                "original": root.original,
                            },
                            "root_translation": root.translation,
                            "reason": "proven-root-authority",
                            "source_snapshot": source_snapshot,
                        })
            if prior_archive:
                # Carry the complete prior archive forward, updating the root
                # translation for revalidated inherited occurrences.  Archive
                # rows are provenance only and never authorize a new removal.
                current_roots = {claim.template: roots_by_identity[claim.template]
                                 for claim in plan.absorbed}
                for item in prior_archive:
                    copied = dict(item)
                    try:
                        archive_root = tuple(
                            copied["root_identity"][field]
                            for field in ("translation_file", "key", "original")
                        )
                    except (KeyError, TypeError):
                        archive_root = ()
                    root_row = current_roots.get(archive_root)
                    if root_row is not None:
                        copied["root_translation"] = root_row.translation
                    retired.append(copied)
            ownership_plan_out["retired_fixed_translations"] = _dedupe_archive_records(retired)
        covered_fixed_identities.update(plan.active_removal_identities)
        structure = TranslationSnapshot(
            tuple(structure_rows),
            structure.relative_paths,
            _snapshot_digest(tuple(structure_rows), structure.relative_paths),
        )
        merged = merged_for_migration
    else:
        # There is deliberately no compatibility deletion path here.  A
        # context-carried pointer/window plus one ordinary pointer is not a
        # complete source-AST ownership proof: it cannot distinguish a
        # missing second fixed carrier from a source window whose other
        # members are dynamic, branch, or shared-definition nodes.  Earlier
        # versions treated "any pointer in the window" as sufficient and
        # could therefore delete the one visible fixed row while its sibling
        # remained unrepresented.  Without ``source_documents`` the AST
        # ownership builder cannot enumerate every non-empty direct child, so
        # retain the entire group.  The source-document branch above is the
        # only removal authority and proves every direct carrier's exact
        # identity and current source occurrence.
        pass

    migrated: list[TranslationRow] = []
    missing = 0
    for row in structure.rows:
        if row.exact_identity in covered_fixed_identities:
            continue
        if row.exact_identity in claimed:
            replacement = replacements[row.exact_identity]
            replacement_source = merged.get(replacement.exact_identity)
            if replacement_source is None:
                # The old exact row is the migration authority when the
                # current merge has not emitted the newly named synthetic
                # identity yet.  This preserves the reviewer's value/stage
                # without allowing any fuzzy text match.
                replacement_source = merged.get(row.exact_identity)
            if replacement_source is None:
                translated = replacement.translation
            else:
                translated = replacement_source.get("translation")
                if not isinstance(translated, str):
                    raise ImportValidationError(
                        "merged translation is not a string: "
                        f"{replacement.relative_path}::{replacement.key}"
                    )
            merged_context = (
                replacement_source.get("context")
                if replacement_source is not None
                else None
            )
            context = (
                sanitize_context(merged_context)
                if isinstance(merged_context, str) and merged_context.strip()
                else replacement.context or row.context
            )
            migrated.append(
                replace(
                    replacement,
                    relative_path=row.relative_path,
                    translation=translated,
                    # The structure row owns review stage during migration.
                    stage=row.stage,
                    context=context,
                )
            )
            continue
        source = merged.get(row.exact_identity)
        if source is None:
            # The structure tree is the authoritative shape.  Retaining its
            # old value for an absent exact identity is safe and visible in
            # the migration report; no key/source fuzzy matching is used.
            if source_documents is None or (
                row.exact_identity not in source_pointers
                and not (
                    row.key.endswith(
                        (
                            ".__body_template__",
                            ".__postpositive_template__",
                            ".__template__",
                        )
                    )
                    or (
                        _source_pointer_from_context(row.context) is not None
                        and _source_window_from_context(row.context) is not None
                    )
                )
            ):
                missing += 1
            migrated.append(row)
            continue
        # In the lightweight migration path, a fully materialized merged row
        # can expose a stage transition even though its exact identity was
        # present in both trees.  Keep that legacy structure-vs-merge delta in
        # the missing counter for the migration report.  Fixture-style merged
        # rows that only carry translation/context intentionally do not count;
        # the source-document path has its own ownership/accounting rules.
        if (
            source_documents is None
            and isinstance(source, Mapping)
            and source.get("stage") == 0
            and row.stage > 0
            and source.get("context")
        ):
            missing += 1
        translated = source.get("translation")
        if not isinstance(translated, str):
            raise ImportValidationError(
                f"merged translation is not a string: {row.relative_path}::{row.key}"
            )
        # The structure tree supplies the current row shape and presentation
        # order, but its context may come from an older Localization export
        # and can contain translated prose.  The merged UTF-8/template row is
        # the context authority for an exact identity.  Keep the structure
        # context only when the merged row has no usable context, cleaning it
        # before it can be used as a seed for template export.
        merged_context = source.get("context")
        context = (
            sanitize_context(merged_context)
            if isinstance(merged_context, str) and merged_context.strip()
            else sanitize_context(row.context)
        )
        migrated.append(
            TranslationRow(
                row.relative_path,
                row.key,
                row.original,
                translated,
                row.stage,
                context,
            )
        )
    migrated_rows = tuple(migrated)
    return (
        TranslationSnapshot(
            migrated_rows,
            structure.relative_paths,
            _snapshot_digest(migrated_rows, structure.relative_paths),
        ),
        missing,
    )


def _snapshot_digest(rows: Sequence[TranslationRow], paths: Sequence[str]) -> str:
    payload = [
        {
            "relative_path": row.relative_path,
            "key": row.key,
            "original": row.original,
            "translation": row.translation,
            "stage": row.stage,
            "context": row.context,
        }
        for row in sorted(rows, key=lambda item: item.exact_identity)
    ]
    encoded = json.dumps(
        {"paths": list(paths), "rows": payload},
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    ).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def _tree_fingerprint(root: Path) -> str:
    """Return one deterministic fingerprint for a declared input tree.

    The fingerprint is an identity marker for this regeneration run.  It is
    deliberately computed from the declared root's relative file names and
    bytes, rather than from a candidate directory name or an older report.
    """

    root = Path(root).resolve(strict=True)
    if not root.is_dir():
        raise ImportValidationError(f"fingerprint input must be a directory: {root}")
    digest = hashlib.sha256()
    files = tuple(
        sorted(
            path for path in root.rglob("*")
            if path.is_file() and not path.is_symlink()
        )
    )
    for path in files:
        relative = path.relative_to(root).as_posix().encode("utf-8")
        data = path.read_bytes()
        digest.update(relative)
        digest.update(b"\0")
        digest.update(len(data).to_bytes(8, "big"))
        digest.update(data)
    return digest.hexdigest()


def _run_provenance(
    *,
    output: Path,
    source: Path,
    translation: Path,
    legacy: Path,
    run_id: str | None,
    source_fingerprint: str | None,
    translation_fingerprint: str | None,
    legacy_fingerprint: str | None,
) -> dict[str, str]:
    """Create the one provenance envelope shared by this run's artifacts."""

    def supplied_or_computed(value: str | None, root: Path) -> str:
        if isinstance(value, str) and value.strip():
            return value.strip()
        return _tree_fingerprint(root)

    values = {
        "run_id": run_id.strip() if isinstance(run_id, str) and run_id.strip() else "",
        "source_fingerprint": supplied_or_computed(source_fingerprint, source),
        "translation_fingerprint": supplied_or_computed(
            translation_fingerprint, translation
        ),
        "legacy_fingerprint": supplied_or_computed(legacy_fingerprint, legacy),
    }
    if not values["run_id"]:
        values["run_id"] = f"utf8-{uuid.uuid4().hex}"
    values["candidate_root"] = str(Path(output).resolve(strict=False))
    return values


def _provenance_payload(
    payload: Mapping[str, object], provenance: Mapping[str, str]
) -> dict[str, object]:
    bound = dict(payload)
    bound.update(provenance)
    return bound


def _write_source_expected_occurrences(
    path: Path,
    snapshot: TranslationSnapshot,
    provenance: Mapping[str, str],
) -> None:
    """Write the current physical identity ledger consumed by artifact audit."""

    payload = {
        "schema": "sorcery-source-expected-occurrences/v1",
        "mode": "fresh",
        **provenance,
        "occurrences": [
            {
                "identity": {
                    "relative_path": row.relative_path,
                    "key": row.key,
                    "original": row.original,
                }
            }
            for row in snapshot.rows
        ],
    }
    _write_report(path, payload)


def _sentinel(value: str) -> dict[str, str]:
    return {
        "type": "string",
        "value": value,
        "utf8_sha256": hashlib.sha256(value.encode("utf-8")).hexdigest(),
    }


def _review_only_entries_for_snapshot(
    snapshot: TranslationSnapshot,
    extra_rows: Sequence[TranslationRow] = (),
) -> tuple[dict[str, object], ...]:
    """Turn persisted body-boundary rows into exporter review-only identities.

    The structure seed is the presentation/translation authority for these
    rows.  Supplying their exact identities to the template exporter keeps
    them in the review stream while preventing the ordinary source resolver
    and runtime publication machinery from treating them as leaves.
    """

    rows = [
        row
        for row in snapshot.rows
        if row.key.endswith((".__body_template__", ".__postpositive_template__"))
    ]
    rows.extend(extra_rows)
    by_identity = {row.exact_identity: row for row in rows}
    return tuple(
        review_only_entry_for_row(by_identity[identity])
        for identity in sorted(by_identity)
    )


def _exclude_stale_body_review_rows(
    snapshot: TranslationSnapshot,
    current_rows: Sequence[TranslationRow],
    *,
    source_review_dispositions: list[dict[str, object]] | None = None,
    input_role: str = "physical-structure",
    readonly_window_authors: list[TranslationRow] | None = None,
) -> TranslationSnapshot:
    """Retire absent body roots to a complete readonly ledger, never ownership.

    The L2 body sequence is built from the current source graph.  Carrying an
    old review root in the seed would make the exporter expose an identity
    that cannot occur in that closed sequence, so it must be removed at this
    boundary instead of being silently appended or reordered later. The exact
    raw input remains a conflict carrier, not a translation donor to a child.
    """

    current_identities = {row.exact_identity for row in current_rows}
    removed = tuple((ordinal, row) for ordinal, row in enumerate(snapshot.rows)
        if row.key.endswith((".__body_template__", ".__postpositive_template__"))
        and row.exact_identity not in current_identities)
    if removed and source_review_dispositions is None:
        raise ImportValidationError("source review requires explicit readonly disposition for absent roots")
    if readonly_window_authors is not None:
        readonly_window_authors.extend(row for _, row in removed if row.key.endswith(".__body_template__"))
    for ordinal, row in removed:
        source_review_dispositions.append({
            "disposition": "readonly-source-unproved",
            "reason": "absent-current-source-review-projection",
            "source_scope": template_export._body_root_source_window(row),
            "input_role": input_role, "input_ordinal": ordinal,
            "raw_rows": [_source_review_raw_row(row)],
            "ownership_migration_proved": False, "runtime_admission": False,
        })
    retained = tuple(
        row
        for row in snapshot.rows
        if not row.key.endswith((".__body_template__", ".__postpositive_template__"))
        or row.exact_identity in current_identities
    )
    if retained == snapshot.rows:
        return snapshot
    return TranslationSnapshot(
        retained,
        snapshot.relative_paths,
        _snapshot_digest(retained, snapshot.relative_paths),
    )


def _source_review_raw_row(row: TranslationRow) -> dict[str, object]:
    return {"relative_path": row.relative_path, "key": row.key,
        "original": row.original, "translation": row.translation,
        "stage": row.stage, "context": row.context}


def _source_tree_marker(documents: Mapping[str, object]) -> str:
    """Supply the coverage model's existing source marker without a gate.

    The regeneration path only needs definition discovery.  This field is
    carried for the pre-existing candidate model and is not compared or used
    to authorize output.
    """

    encoded = json.dumps(
        documents,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    ).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def _load_discovery_story_documents(
    source_root: Path,
    supplied: Mapping[str, object] | None,
) -> Mapping[str, object] | None:
    """Load current story documents for source-only review discovery.

    ``merge-utf8`` historically loaded story documents only when the optional
    branch-flush inventory flags were supplied.  That made the independent
    opaque BuildingBlock review stream silently disappear during an otherwise
    valid regeneration (notably ``your_particular_picture``), even though the
    current source tree was already available.  Discovery needs the source
    documents, while branch-flush publication still needs its explicit frozen
    inventory; keep those two inputs independent.

    A small source-layout probe avoids turning lightweight fixture callers with
    no story sources into branch-flush callers.  It is capability detection,
    not a content/version gate, and malformed present sources still raise from
    ``load_story_documents`` instead of being hidden.
    """

    if supplied is not None:
        return supplied
    root = Path(source_root)
    expected = tuple(
        root / f"s{number}_stub" / filename
        for number in (1, 2)
        for filename in (f"Sorcery{number}.json", f"Sorcery{number}.inkcontent")
    )
    if not all(path.is_file() for path in expected):
        return None
    from packages.packager.branch_flush import load_story_documents

    return load_story_documents(root)


def _definition_review_candidate(
    candidate: BodyTemplateCandidate,
    story_documents: Mapping[str, object],
) -> BodyTemplateCandidate | None:
    """Adapt definition AST evidence to the review expression grammar.

    Runtime candidates keep their JSON evidence.  Only this review copy gets
    visible alternatives, resolved from the exact current source window and
    slot pointers.  Unsupported fragments retain the ordinary leaf fallback.
    """
    document = story_documents.get(candidate.identity.document_id)
    if not isinstance(document, Mapping):
        return None
    blocks = document.get("buildingBlocks", {})
    if not isinstance(blocks, Mapping):
        return None
    try:
        source = template_export.resolve_pointer(document, candidate.identity.source_pointer)
        slot_nodes = {
            slot.absolute_pointer: template_export.resolve_pointer(document, slot.absolute_pointer)
            for slot in candidate.slots
        }
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return None
    start, end = candidate.identity.window
    if not isinstance(source, list) or not 0 <= start < end <= len(source):
        return None
    by_pointer = {slot.absolute_pointer: slot for slot in candidate.slots}
    if len(by_pointer) != len(candidate.slots):
        return None
    slots = []
    original_parts: list[str] = []
    expression_parts: list[str] = []
    for index in range(start, end):
        node = source[index]
        pointer = f"{candidate.identity.source_pointer}/{index}"
        if isinstance(node, str):
            if pointer in by_pointer:
                return None
            original_parts.append(node)
            expression_parts.append(node)
            continue
        slot = by_pointer.get(pointer)
        if slot is None:
            return None
        expression = _postpositive_fragment_text(slot_nodes[pointer], blocks)
        if expression is None:
            return None
        slots.append(replace(slot, source_expression=expression,
                             nullable=_postpositive_nullable(slot_nodes[pointer], blocks)))
        original_parts.append(slot.token)
        expression_parts.append(expression)
    if len(slots) != len(candidate.slots) or "".join(original_parts) != candidate.original:
        return None
    return replace(candidate, source_expression="".join(expression_parts), slots=tuple(slots))


def _discover_regeneration_body(
    documents: Mapping[str, object],
    source_root: Path | None,
    inventory: Mapping[str, object] | None,
    source_review_records: Sequence[Mapping[str, object]] | None = None,
) -> BodyReviewDiscovery:
    if inventory is None and source_root is not None:
        path = source_root.parent / "body-branch-flush-v1-inventory.json"
        if path.is_file():
            loaded = _read_json(path)
            if not isinstance(loaded, Mapping):
                raise ImportValidationError(f"body inventory must be an object: {path}")
            inventory = loaded
    audit = audit_branch_flush(documents, inventory) if inventory is not None else BranchFlushAudit((), ())
    return discover_body_review(documents, inventory, audit, source_review_records)


def _opaque_definition_rows(
    snapshot: TranslationSnapshot,
    story_documents: Mapping[str, object] | None,
    *,
    source_root: Path | None = None,
    frozen_inventory: Mapping[str, object] | None = None,
    claimed_legacy_identities: set[tuple[str, str, str]] | None = None,
    legacy_replacements: dict[
        tuple[str, str, str], TranslationRow
    ] | None = None,
    seed_legacy: bool = True,
    canonical_body_keys: bool = False,
    source_review_records: Sequence[Mapping[str, object]] | None = None,
    source_review_dispositions: list[dict[str, object]] | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
    body_discovery: BodyReviewDiscovery | None = None,
    reconcile_legacy_review_drafts: bool = False,
) -> tuple[TranslationRow, ...]:
    """Materialize reviewed body-boundary candidates as rows.

    The coverage analyzer supplies the route, key, complete skeleton, exact
    source pointer and slot metadata.  No text is inferred from a rendered
    sentence and no called definition is expanded.  Existing rows win so a
    prior reviewer translation/stage survives; new roots start blank.

    The historical name is retained because opaque definition rows were the
    first consumer.  ``nested_review_templates`` is now included here as well:
    postpositive windows (for example ``article + little girl + you met``)
    must be real translator-facing roots, otherwise their leaves remain split
    and the translator cannot reorder the optional modifier.
    """

    if story_documents is None:
        return ()
    if not isinstance(story_documents, Mapping):
        raise ImportValidationError("story_documents must be a mapping")
    if canonical_body_keys:
        authored_postpositive = [
            row for row in snapshot.rows
            if row.key.endswith(".__postpositive_template__")
            and (row.stage > 0 or row.translation not in ("", row.original))
        ]
        if authored_postpositive:
            # These legacy public keys omit window/execution. Their authored
            # values must never disappear as a side effect of source-only
            # discovery canonicalization. Generic discovery callers retain
            # the legacy ABI; normal callers require an explicit AST migration.
            raise ImportValidationError(
                "legacy postpositive author carrier needs current-source migration: "
                + ", ".join(row.key for row in authored_postpositive)
            )
    if document_digest_cache is None:
        document_digest_cache = SourceDocumentDigestCache()
    if body_discovery is None:
        body_discovery = _discover_regeneration_body(
            story_documents, source_root, frozen_inventory, source_review_records,
        )
    source_marker = body_discovery.source_tree_sha256
    coverage = body_discovery.building_blocks

    def route_for_candidate(candidate: object, routes: set[str]) -> str | None:
        """Resolve the physical ParaTranz route for a synthetic body row.

        Body discovery deliberately uses ``SorceryN/body.json`` as a source
        label.  That label is not a translation route, and in particular
        ``Sorcery1/Sorcery1.csv.json`` has never been an exported route.  Route
        stitches and BuildingBlocks from their owner plus source pointer, and
        require the selected route to exist in the current structure.  A
        candidate's historical path is only a fallback for other pointer
        families after it has been constrained to the same owner.
        """

        owner = getattr(candidate, "owner", None)
        identity = getattr(candidate, "identity", None)
        pointer = getattr(identity, "source_pointer", None)
        if owner not in {"s1", "s2"}:
            return None
        owner_prefix = f"Sorcery{owner[-1]}/"
        owner_routes = sorted(
            route
            for route in routes
            if route.startswith(owner_prefix)
            and "/FightScenes/" not in route
            and "/inventory_" not in route
        )

        # S1 has two story routes.  Their source families are authoritative:
        # stitches belong to Localization and BuildingBlocks belong to trans.
        # S2 carries both families in its single main story route.  Require the
        # exact canonical route to be present rather than falling back to a
        # historical candidate path or legacy row in the other file.
        canonical_route = None
        if isinstance(pointer, str) and pointer.startswith("/buildingBlocks/"):
            canonical_route = (
                "Sorcery1/Sorcery1_trans.json.json"
                if owner == "s1"
                else "Sorcery2/Sorcery2.csv.json"
            )
        elif isinstance(pointer, str) and pointer.startswith("/stitches/"):
            canonical_route = (
                "Sorcery1/Sorcery1_Localization.csv.json"
                if owner == "s1"
                else "Sorcery2/Sorcery2.csv.json"
            )
        if canonical_route is not None:
            return canonical_route if canonical_route in routes else None

        # Legacy leaves use ``foo[0].bar`` while body identities use canonical
        # JSON pointers.  Convert only the pointer path; no rendered text or
        # translation value participates in route attribution.
        legacy_prefix = ""
        if isinstance(pointer, str) and pointer.startswith("/"):
            for part in pointer.strip("/").split("/"):
                if part.isdigit():
                    legacy_prefix += f"[{part}]"
                else:
                    if legacy_prefix:
                        legacy_prefix += "."
                    legacy_prefix += part
        evidence_routes = {
            row.relative_path
            for row in snapshot.rows
            if row.relative_path in owner_routes
            and legacy_prefix
            and (
                row.key == legacy_prefix
                or row.key.startswith(legacy_prefix + ".")
                or row.key.startswith(legacy_prefix + "[")
            )
        }
        if len(evidence_routes) == 1:
            return next(iter(evidence_routes))

        relative = getattr(candidate, "relative_path", None)
        if isinstance(relative, str) and relative in owner_routes:
            return relative
        if len(owner_routes) == 1:
            return owner_routes[0]
        return None

    # Every stream assembled here is review-only: static boundaries,
    # conditional windows, BuildingBlock definitions, nested windows, and
    # postpositive windows.  They all share the body-root namespace.  Older
    # discovery callers can still provide the generic ``.__template__``
    # suffix, so canonicalize it before exact-identity lookup and legacy
    # migration.  Runtime template rows never pass through this function and
    # therefore retain their ordinary ``.__template__`` identity.
    raw_candidates = (
        *body_discovery.static.candidates,
        *body_discovery.conditional.candidates,
        *coverage.render_window_templates,
        *coverage.opaque_definition_templates,
        *coverage.nested_review_templates,
        *(replace(review_candidate, key=_deterministic_key("definition", review_candidate.identity))
          for candidate in coverage.definition_templates
          if (review_candidate := _definition_review_candidate(candidate, story_documents)) is not None),
    )
    candidates = tuple(
        replace(candidate, key=_deterministic_key("body", candidate.identity))
        if canonical_body_keys else replace(
            candidate, key=candidate.key[: -len(".__template__")] + ".__body_template__"
        ) if isinstance(getattr(candidate, "key", None), str)
        and candidate.key.endswith(".__template__") else candidate
        for candidate in raw_candidates
    )

    result: list[TranslationRow] = []
    routes = set(snapshot.relative_paths)
    legacy_rows_by_path: dict[str, list[TranslationRow]] = {}
    rows_by_route_key: dict[tuple[str, str], list[TranslationRow]] = {}
    legacy_rows_by_original: dict[tuple[str, str], list[TranslationRow]] = {}
    for legacy_row in snapshot.rows:
        legacy_rows_by_path.setdefault(legacy_row.relative_path, []).append(legacy_row)
        rows_by_route_key.setdefault(legacy_row.identity, []).append(legacy_row)
        if legacy_row.key.endswith(".__template__"):
            legacy_rows_by_original.setdefault((legacy_row.relative_path, legacy_row.original), []).append(legacy_row)
    legacy_seed_index = _legacy_seed_index(legacy_rows_by_path)
    # Candidate discovery can yield thousands of roots.  Resolving an
    # existing row by scanning the complete snapshot for every candidate was
    # quadratic and accounted for a large part of full regeneration time.
    existing_by_identity = {
        row.exact_identity: row for row in snapshot.rows
    }
    seen: set[tuple[str, str, str]] = set()
    for candidate in candidates:
        # Body discovery uses a convenient ``SorceryN/body.json`` label while
        # the ParaTranz tree owns the canonical game route.  Opaque definitions
        # already carry that route; nested candidates are mapped by their exact
        # document owner without inventing a physical body.json file.
        relative = route_for_candidate(candidate, routes)
        if relative is None:
            continue
        identity = (relative, candidate.key, candidate.original)
        if identity in seen:
            continue
        seen.add(identity)
        context = sanitize_context(body_candidate_context(candidate, candidate.slots))
        existing_row = existing_by_identity.get(identity)
        proposal = TranslationRow(relative, candidate.key, candidate.original, "", 0, context)
        reasons: list[str] = []
        try:
            _prove_editorial_body_source_row(proposal, story_documents, source_marker,
                failure=lambda row, reason: reasons.append(reason),
                document_digest_cache=document_digest_cache)
        except ImportValidationError:
            if not reasons:
                raise
            if source_review_dispositions is None:
                raise ImportValidationError("source review requires explicit readonly disposition: "
                    + reasons[0] + "; identity=" + repr(identity))
            source_review_dispositions.append({
                "disposition": "readonly-source-unproved", "reason": reasons[0],
                "source_scope": template_export._body_root_source_window(proposal),
                "current_source_tree_sha256": source_marker,
                "proposal": _source_review_raw_row(proposal),
                "raw_rows": [_source_review_raw_row(raw)
                    for raw in snapshot.rows if raw.exact_identity == identity],
                "ownership_migration_proved": False, "runtime_admission": False,
            })
            continue
        if reconcile_legacy_review_drafts and seed_legacy and (
            existing_row is None
            and candidate.key.endswith((".__body_template__", ".__postpositive_template__"))
            and story_documents
        ):
            # A pre-metadata export can already contain this canonical key
            # with a rendered/raw original.  Refresh its source occurrence
            # before review-root reconciliation; otherwise the stale member
            # enters the collision group without the four required Source
            # fields and fails closed.  Keep its translation and stage, using
            # the normal AST reconciliation seam to migrate token renames.
            stale_rows = [
                row for row in rows_by_route_key.get((relative, candidate.key), ())
                if row.relative_path == relative
                and row.key == candidate.key
                and row.original != candidate.original
                and _source_pointer_from_context(row.context) is None
                and _source_window_from_context(row.context) is None
            ]
            if len(stale_rows) > 1:
                raise ImportValidationError(
                    "ambiguous stale body root for current source occurrence: "
                    f"{relative}::{candidate.key}"
                )
            if stale_rows:
                from .migrations.review_draft_reconciliation import reconcile_review_root_drafts

                stale = stale_rows[0]
                current = TranslationRow(
                    relative,
                    candidate.key,
                    candidate.original,
                    "",
                    0,
                    context,
                )
                reconciled, _ = reconcile_review_root_drafts(
                    (stale, current), source_documents=story_documents
                )
                existing_row = reconciled[0]
        if existing_row is None:
            # Static body coverage canonicalizes the synthetic suffix.  Keep
            # a translation from an older generic body row only when its
            # explicit source metadata proves the same occurrence and window.
            # This is deliberately separate from ordinary exact-key merge so
            # normal templates cannot be fuzzy-migrated into a body root.
            legacy_body_row = _legacy_body_row_for_candidate(
                legacy_rows_by_original.get((relative, candidate.original), ()), relative, candidate
            )
            if legacy_body_row is not None:
                replacement = replace(
                    legacy_body_row,
                    relative_path=relative,
                    key=candidate.key,
                    original=candidate.original,
                )
                if claimed_legacy_identities is not None:
                    legacy_identity = legacy_body_row.exact_identity
                    prior_replacement = (
                        legacy_replacements.get(legacy_identity)
                        if legacy_replacements is not None
                        else None
                    )
                    if legacy_identity in claimed_legacy_identities:
                        if prior_replacement is None or (
                            prior_replacement.exact_identity
                            != replacement.exact_identity
                        ):
                            raise ImportValidationError(
                                "duplicate legacy body claim for exact source identity: "
                                f"{legacy_identity[0]}::{legacy_identity[1]}"
                            )
                    else:
                        claimed_legacy_identities.add(legacy_identity)
                        if legacy_replacements is not None:
                            legacy_replacements[legacy_identity] = replacement
                existing_row = replacement
        # Review-only BuildingBlock roots have no runtime registry entry.  Use
        # the shared exact legacy-leaf seam to seed only their fixed literal
        # text; dynamic BB/cycle slots remain explicit tokens.  Existing
        # non-empty roots and explicit positive-stage deletions remain intact.
        seed = None
        source_pointer = getattr(getattr(candidate, "identity", None), "source_pointer", "")
        existing_translation = (
            existing_row.translation
            if existing_row is not None and isinstance(existing_row.translation, str)
            else ""
        )
        existing_stage = existing_row.stage if existing_row is not None else 0
        if (
            isinstance(source_pointer, str)
            and source_pointer.startswith("/buildingBlocks/")
            and existing_translation == ""
            and not (isinstance(existing_stage, int) and not isinstance(existing_stage, bool) and existing_stage > 0)
        ):
            seed = seed_body_review_root_from_legacy(
                candidate,
                relative,
                legacy_rows_by_path,
                story_documents,
                legacy_index=legacy_seed_index,
            )
            if seed.status == "missing" and seed.reasons:
                context += "\nLegacy seed: " + ", ".join(seed.reasons)
        seeded_translation = seed.translation if seed is not None and seed.status != "missing" else ""
        # Keep the existing translation/stage, but always refresh context
        # from the current candidate.  Body contexts carry source identity and
        # are therefore not reusable legacy payload: stale contexts omit the
        # current pointer/window or contain old ``{|}``/Chinese displays.
        result.append(
            replace(
                existing_row,
                relative_path=relative,
                context=context,
                translation=seeded_translation if seed is not None and existing_translation == "" else existing_row.translation,
            )
            if existing_row is not None
            else TranslationRow(
                relative,
                candidate.key,
                candidate.original,
                seeded_translation,
                0,
                context,
            )
        )
    result.sort(key=lambda row: row.exact_identity)
    return tuple(result)


def _prove_editorial_body_source_row(
    row: TranslationRow,
    story_documents: Mapping[str, object],
    current_source_tree_sha256: str,
    *,
    failure: Callable[[TranslationRow, str], None] | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
):
    """Reprove a bounded editorial row; never grant runtime admission.

    This is the existing registry migration proof shared with the final source
    review gate. Transparent controls use current no-output/no-exit evidence;
    nested alternatives and opaque invocation AST remain in their own slots.
    """
    from .fixed_literal_ownership import prove_template_token_binding
    from .static_body_coverage import _execution_path

    def fail(candidate, reason):
        if failure is not None:
            failure(candidate, reason)
        raise ImportValidationError("editorial current body source proof invalid: " + reason
                                    + "; identity=" + repr(candidate.exact_identity))
    binding = template_export._body_root_source_window(row)
    if binding is None or not isinstance(story_documents, Mapping):
        fail(row, "absent-discovery-without-current-source-binding")
    owner, pointer, window, execution = binding
    document = story_documents.get(owner)
    if not isinstance(document, Mapping) or not row.relative_path.startswith(f"Sorcery{owner[-1]}/"):
        fail(row, "source-owner-route-mismatch")
    source = template_export.resolve_pointer(document, pointer)
    if not isinstance(source, list) or not 0 <= window[0] < window[1] <= len(source) or _execution_path(document, pointer) != execution:
        fail(row, "source-window-execution-mismatch")
    labels = {"Source owner", "Source pointer", "Source window", "Source execution path", "Template slot sources"}
    fields: dict[str, str] = {}
    for line in (row.context or "").splitlines():
        name, separator, value = line.partition(":")
        if name in labels:
            if not separator or name in fields:
                fail(row, "duplicate-source-scope-field")
            fields[name] = value.strip()
    if set(fields) != labels or (fields["Source owner"], fields["Source pointer"], tuple(json.loads(fields["Source window"])), fields["Source execution path"]) != binding:
        fail(row, "incomplete-source-scope-assertion")
    source_window = source[window[0]:window[1]]
    from .body_render_inventory import prove_source_review_window_continuity
    continuity = prove_source_review_window_continuity(document, pointer, window, document_id=owner,
        document_digest_cache=document_digest_cache)
    if (continuity.get("proved") is not True or continuity.get("bounded_continuity_proved") is not True
            or continuity.get("source_pointer") != pointer or continuity.get("source_window") != list(window)
            or continuity.get("source_only") is not True or continuity.get("runtime_admission") is not False):
        fail(row, "editorial-source-continuation-unproved:" + ",".join(continuity.get("reason_codes", ())))
    from .source_review_control import classify_source_review_render_effect
    render_effects = []
    effect_by_wrapper = {}
    for index in range(*window):
        absolute = f"{pointer}/{index}"
        effect = classify_source_review_render_effect(source[index], document.get("buildingBlocks", {}), source_pointer=absolute)
        if effect is not None:
            effect["source_index"] = index
            render_effects.append(effect)
            effect_by_wrapper[absolute] = effect
    from .building_block_body_coverage import _project_effect_review_window
    projection = _project_effect_review_window(
        source_window, document.get("buildingBlocks", {}), source_pointer=pointer,
        start=window[0], effect_frame=bool(render_effects),
    )
    if projection is None:
        fail(row, "invalid-editorial-native-effect-frame")
    projected, direct_control_proofs, effect_frame = projection
    tokens = tuple(template_export._TEMPLATE_TOKEN.findall(row.original))
    declared = json.loads(fields["Template slot sources"])
    if (not isinstance(declared, list)
            or any(not isinstance(slot, Mapping) or set(slot) != {"token", "source_pointer"}
                   or not isinstance(slot["source_pointer"], str) for slot in declared)):
        fail(row, "malformed-direct-slot-occurrence-assertion")
    claimed = {slot["source_pointer"] for slot in declared}
    # Transparency permits an unclaimed control's source-only omission. It
    # never erases an independently captured slot's whole original AST. The
    # shared exact-slot binder below validates the complete retained stream;
    # claimed pointers alone are not proof of arbitrary slot/cardinality.
    transparent = {proof["source_index"] for proof in direct_control_proofs
                   if proof["source_pointer"] not in claimed}
    projected = [source[index] for index in range(*window) if index not in transparent]
    pointers = tuple(
        effect_by_wrapper[absolute]["invocation_pointer"] if absolute in effect_by_wrapper else absolute
        for index in range(*window) if not isinstance(source[index], str) and index not in transparent
        for absolute in (f"{pointer}/{index}",)
    )
    if len(set(tokens)) != len(tokens) or declared != [{"token": token, "source_pointer": slot_pointer} for token, slot_pointer in zip(tokens, pointers)] or len(tokens) != len(pointers):
        fail(row, "discovery-slot-occurrence-mismatch")
    source_proof, reason = prove_template_token_binding(row, source_window=projected, source_document=document,
        expected_tokens=tokens, document_digest_cache=document_digest_cache)
    if not source_proof:
        # A current editorial body owner may include direct transparent
        # controls around captured conditions. Rebuild exactly that
        # bounded source candidate with the producer's existing source-
        # only builder; do not make the runtime/pure token gate permissive.
        from .building_block_body_coverage import _definition_review_candidate
        candidate = _definition_review_candidate(owner, document, pointer, source, *window, document.get("buildingBlocks", {}), current_source_tree_sha256)
        if candidate is None or candidate.original != row.original:
            # The BB inventory's captured-atom contract also preserves
            # nested invocations and their original control-flow effects.
            # Rebuild its bounded invocation/params/closure evidence from
            # the actual AST, not from display text or a list of exceptions.
            from .body_render_inventory import _building_block_item, _building_block_summary, _nested_building_block_items
            from .building_block_body_coverage import _render_window_candidate
            blocks = document.get("buildingBlocks", {})
            direct, nested = [], []
            for index in range(*window):
                value, absolute = source[index], f"{pointer}/{index}"
                if absolute in effect_by_wrapper:
                    effect = effect_by_wrapper[absolute]
                    direct.append({"source_pointer": effect["invocation_pointer"],
                                   "target": effect["invocation"]["buildingBlock"],
                                   "invocation_kind": "doFuncs-body-effect", "wrapper_pointer": absolute})
                elif _building_block_item(value):
                    direct.append({"source_pointer": absolute, "target": value["buildingBlock"]})
                else:
                    for invocation_pointer, invocation in _nested_building_block_items(value, absolute):
                        summary = _building_block_summary(invocation, blocks)
                        nested.append({"source_pointer": invocation_pointer, **{name: summary[name] for name in ("target", "invocation_canonical_sha256", "params_canonical_sha256", "closure_canonical_sha256")}})
            record = {"boundary_kind": "building-block-source-review-window", "identity": {"document_id": owner, "source_pointer": pointer, "window": list(window), "execution_path": execution, "building_blocks": direct, "nested_building_blocks": nested}, "provenance": {"source_review_controls": direct_control_proofs, "source_review_render_effects": render_effects, "source_review_effect_frame": effect_frame}}
            candidate = _render_window_candidate(record, {owner: document}, current_source_tree_sha256)
        if candidate is None or candidate.original != row.original:
            from .body_boundary_templates import BodyWindowIdentity
            from .conditional_body_coverage import _candidate as conditional_candidate, _classify_source
            captured_window = ["" if index in transparent else source[index] for index in range(*window)]
            source_identity = BodyWindowIdentity(owner, pointer, window, execution)
            category = _classify_source(captured_window, document, source_identity, allow_static_review=True)[0]
            candidate = conditional_candidate(source_identity, owner, category, source_window, current_source_tree_sha256, (), captured_window)
        if (candidate is None or candidate.original != row.original
                or _deterministic_key("body", candidate.identity) != row.key
                or [{"token": slot.token, "source_pointer": slot.absolute_pointer} for slot in candidate.slots] != declared):
            fail(row, "discovery-current-ast-" + reason)
    return binding, document, source, source_window, projected, tokens, pointers


def _final_review_registry_rows(
    snapshot: TranslationSnapshot,
    export_result: Any,
    discoveries: Sequence[TranslationRow],
    story_documents: Mapping[str, object] | None,
    *,
    source_author_snapshot: TranslationSnapshot | None = None,
    source_root: Path | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> tuple[tuple[TranslationRow, ...], tuple[dict[str, object], ...]]:
    """Bind discovery metadata to final physical owners, never ghost targets.

    Body refresh can migrate an exact source-only seed into an ordinary
    template owner. The discovery row remains evidence, not a second row the
    final registry may require. An absent discovery is accepted only after
    independently reproving that exact current AST occurrence and its payload.
    """
    from .fixed_literal_ownership import prove_template_token_binding
    from .static_body_coverage import _execution_path
    from packages.packager.structured_templates import canonical_structure_fingerprint

    if document_digest_cache is None:
        document_digest_cache = SourceDocumentDigestCache()
    physical: dict[tuple[str, str, str], list[TranslationRow]] = {}
    for row in snapshot.rows:
        physical.setdefault(row.exact_identity, []).append(row)
    specs = tuple(getattr(export_result, "template_specs", ()))
    fresh_by_route: dict[tuple[str, str], tuple[object, ...]] = {}
    retained: list[TranslationRow] = []
    receipts: list[dict[str, object]] = []
    author_literals: dict[tuple[str, str], list[TranslationRow]] | None = None
    pristine_frames: dict[tuple[str, str, str], list[TranslationRow]] = {}
    if source_author_snapshot is not None:
        for author in source_author_snapshot.rows:
            pristine_frames.setdefault(author.exact_identity, []).append(author)

    def identity(row: TranslationRow) -> dict[str, str]:
        return dict(zip(("relative_path", "key", "original"), row.exact_identity))

    def fail(row: TranslationRow, reason: str) -> None:
        issue = {"kind": "final-registry-review-owner-migration", "reason": reason,
                 "discovery": identity(row), "source_scope": template_export._body_root_source_window(row)}
        error = ImportValidationError("final registry review owner migration invalid: " + json.dumps(issue, ensure_ascii=False, sort_keys=True))
        error.diagnostic = issue
        raise error

    document_digests: dict[int, str] = {}
    def sha(value):
        is_document = isinstance(story_documents, Mapping) and any(value is document for document in story_documents.values())
        if is_document and id(value) in document_digests:
            return document_digests[id(value)]
        digest = hashlib.sha256(json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False).encode("utf-8")).hexdigest()
        if is_document:
            document_digests[id(value)] = digest
        return digest
    current_source_tree_sha256 = _source_tree_marker(story_documents) if isinstance(story_documents, Mapping) else None
    body_owner_proofs: dict[tuple[str, str, tuple[int, int], str], list[tuple[TranslationRow, Mapping[str, object]]]] = {}
    for target in snapshot.rows:
        target_scope = template_export._body_root_source_window(target)
        if target_scope is None:
            continue
        for line in (target.context or "").splitlines():
            if not line.startswith("Review source-window absorption: "):
                continue
            try:
                absorptions = json.loads(line.partition(": ")[2])
                for absorption in absorptions:
                    source_identity = absorption["source_identity"]
                    scope = (source_identity["document_id"], source_identity["source_pointer"], tuple(source_identity["window"]), source_identity["execution_path"])
                    body_owner_proofs.setdefault(scope, []).append((target, absorption))
            except (KeyError, TypeError, ValueError):
                fail(target, "malformed-current-body-absorption-proof")

    def source_claim(row: TranslationRow):
        return _prove_editorial_body_source_row(
            row, story_documents, current_source_tree_sha256, failure=fail,
            document_digest_cache=document_digest_cache)

    def pristine_literal(row: TranslationRow, value: str, absolute: str,
                         document: object) -> tuple[str, dict[str, object] | None]:
        """Use an independent exact native occurrence, never parent Chinese."""
        nonlocal author_literals
        if source_author_snapshot is None:
            return value, None
        if source_root is None:
            fail(row, "pristine-literal-author-without-current-source-root")
        if author_literals is None:
            source_pointers = _ordinary_source_pointers(source_author_snapshot, source_root)
            author_literals = {}
            for leaf in source_author_snapshot.rows:
                source_pointer = source_pointers.get(leaf.exact_identity)
                if source_pointer is not None:
                    author_literals.setdefault((leaf.relative_path, source_pointer), []).append(leaf)
        hits = author_literals.get((row.relative_path, absolute), ())
        if not hits:
            return value, None
        if len(hits) != 1:
            fail(row, "duplicate-pristine-literal-author-occurrence")
        leaf = hits[0]
        if leaf.original != value or resolve_pointer(document, absolute) != value:
            fail(row, "pristine-literal-current-source-original-mismatch")
        if leaf.translation == "" and leaf.stage == 0:
            return value, None
        if template_export._TEMPLATE_TOKEN.search(leaf.translation):
            fail(row, "pristine-literal-author-is-not-a-fixed-node")
        return leaf.translation, {
            "proof": "pristine-exact-current-source-fixed-occurrence",
            "source_pointer": absolute, "source_document_sha256": sha(document),
            "source_value_sha256": sha(value),
            "source_author_snapshot_sha256": source_author_snapshot.canonical_sha256,
            "source_author_snapshot_role": "pristine-template-authority",
            "author_row_archive": {"relative_path": leaf.relative_path, "key": leaf.key,
                                   "original": leaf.original, "translation": leaf.translation,
                                   "stage": leaf.stage, "context": leaf.context},
            "whole_parent_approval_claim": False,
        }
    def body_receipt(row: TranslationRow, claim):
        binding, document, source, source_window, projected, tokens, pointers = claim
        owner, pointer, window, execution = binding
        candidates = []
        for target, proof in body_owner_proofs.get(binding, ()):
            if target.relative_path != row.relative_path:
                continue
            target_claim = source_claim(target)
            target_scope, _, _, target_window, _, target_tokens, target_pointers = target_claim
            target_owner, target_pointer, span, target_execution = target_scope
            target_identity = {"document_id": target_owner, "source_pointer": target_pointer, "window": list(span), "execution_path": target_execution}
            if (proof.get("proof") != "current-ast-exact-containing-source-review-window"
                    or proof.get("runtime_publication_claim") is not False
                    or proof.get("target_identity") != target_identity
                    or proof.get("source_original") != row.original
                    or proof.get("source_fingerprint") != canonical_structure_fingerprint(source_window)
                    or proof.get("window_sha256") != sha(source_window)
                    or (target_owner, target_pointer, target_execution) != (owner, pointer, execution)
                    or not span[0] <= window[0] < window[1] <= span[1] or span == window):
                fail(row, "current-body-absorption-source-mismatch")
            target_by_pointer = dict(zip(target_pointers, target_tokens))
            token_map = [{"source_pointer": absolute, "before": token, "after": target_by_pointer.get(absolute)} for token, absolute in zip(tokens, pointers)]
            if any(item["after"] is None for item in token_map) or proof.get("token_map_by_ast_pointer") != token_map:
                fail(row, "current-body-absorption-slot-mismatch")
            if len(physical.get(target.exact_identity, ())) != 1:
                fail(row, "duplicate-physical-migrated-owner")
            candidates.append((target, target_scope, target_window, token_map, target_by_pointer))
        if len(candidates) != 1:
            fail(row, "current-exact-owner-count-" + str(len(candidates)))
        target, target_scope, target_window, token_map, target_by_pointer = candidates[0]
        authored = row.stage > 0 or row.translation not in ("", row.original)
        author_frames = []
        literal_contributions = []
        if authored and row.translation == row.original:
            # Approval of an unchanged editorial source frame is not a
            # translated contribution and cannot approve its larger parent.
            # Preserve that complete independent review record, bound by the
            # exact AST absorption above, without forcing English into an
            # independently authored current parent or discarding its stage.
            author_frames.append({"proof": "current-ast-source-identical-editorial-frame-approval", "source_identity": identity(row), "source_window": list(window), "translation": row.translation, "stage": row.stage, "context": row.context, "token_map_by_ast_pointer": token_map, "whole_parent_approval_claim": False})
        elif authored:
            # Reconstruct forward from current source plus complete archived
            # author frames. Never extract a narrow translation from the wider
            # parent's Chinese. A draft parent's stage does not erase the
            # independent approval recorded on its narrow author contribution.
            overlays = {}
            frame_rows = []
            found = False
            for frame in export_result.author_frames.get(target.exact_identity, ()):
                if source_author_snapshot is not None:
                    pristine = pristine_frames.get(frame.exact_identity, ())
                    if len(pristine) != 1 or pristine[0] != frame:
                        fail(row, "whole-author-frame-is-not-exact-pristine-archive")
                frame_claim = source_claim(frame)
                frame_scope, _, _, _, _, frame_tokens, frame_pointers = frame_claim
                frame_owner, frame_pointer, frame_window, frame_execution = frame_scope
                mapping = [{"source_pointer": absolute, "before": token, "after": target_by_pointer.get(absolute)} for token, absolute in zip(frame_tokens, frame_pointers)]
                if ((frame_owner, frame_pointer, frame_execution) != (owner, pointer, execution)
                        or not target_scope[2][0] <= frame_window[0] < frame_window[1] <= target_scope[2][1]
                        or any(item["after"] is None for item in mapping)
                        or frame.translation == ""):
                    fail(row, "author-frame-lineage-source-or-empty-mismatch")
                valid, reason = prove_template_token_binding(frame, expected_tokens=frame_tokens, translation=frame.translation)
                if not valid:
                    fail(row, "author-frame-lineage-" + reason)
                if any(max(frame_window[0], start) < min(frame_window[1], end) for start, (end, _) in overlays.items()):
                    fail(row, "overlapping-author-frame-lineage")
                remap = {item["before"]: item["after"] for item in mapping}
                translated = template_export._TEMPLATE_TOKEN.sub(lambda match: remap[match.group(0)], frame.translation)
                overlays[frame_window[0]] = (frame_window[1], translated)
                frame_rows.append(frame)
                author_frames.append({"source_identity": identity(frame), "source_window": list(frame_window), "translation": frame.translation, "stage": frame.stage, "token_map_by_ast_pointer": mapping})
                if frame.exact_identity == row.exact_identity and frame.translation == row.translation and frame.stage == row.stage:
                    found = True
            if not found:
                fail(row, "author-frame-lineage-missing")
            pieces = []
            index = target_scope[2][0]
            while index < target_scope[2][1]:
                if index in overlays:
                    end, translated = overlays[index]
                    pieces.append(translated)
                    index = end
                else:
                    value = source[index]
                    absolute = f"{pointer}/{index}"
                    if isinstance(value, str):
                        translated_literal, literal_proof = pristine_literal(target, value, absolute, document)
                        pieces.append(translated_literal)
                        if literal_proof is not None:
                            literal_contributions.append(literal_proof)
                    else:
                        token = target_by_pointer.get(absolute)
                        if token is None:
                            # source_claim(target) has freshly proved the exact
                            # whole wrapper/native role and its declared original
                            # statement slot; the wrapper is not a second slot.
                            token = target_by_pointer.get(absolute + "/doFuncs/0", "")
                        pieces.append(token)
                    index += 1
            if "".join(pieces) != target.translation:
                fail(row, "author-whole-frame-forward-composition-loss")
            if literal_contributions and target.stage > 0:
                # Exact source/literal contributions prove preservation, not
                # approval of new slots. Reuse the frozen whole-author stage
                # prover; an uncovered call/branch cannot inherit donor stage.
                reproved, _ = template_export._preserve_replaced_review_translations(
                    frame_rows, (replace(target, stage=0),), story_documents,
                    existing_exact_identities=set(), source_author_rows_by_pointer=author_literals,
                )
                if (len(reproved) != 1 or reproved[0].translation != target.translation
                        or reproved[0].stage < target.stage):
                    fail(row, "pristine-literal-composition-does-not-approve-whole-parent")
        return {"schema": "sorcery-final-review-owner-migration/v1", "proof": "current-ast-containing-body-owner-and-whole-author-frame", "discovery": identity(row), "physical_owner": identity(target), "source_owner": owner, "source_pointer": pointer, "source_window": list(window), "execution_path": execution, "physical_source_window": list(target_scope[2]), "source_document_sha256": sha(document), "source_window_sha256": sha(source_window), "physical_source_window_sha256": sha(target_window), "slot_occurrences": token_map, "authored_payload_present": authored, "author_frames": author_frames, "literal_author_contributions": literal_contributions, "discovery_translation": row.translation, "discovery_stage": row.stage, "physical_translation": target.translation, "physical_stage": target.stage, "runtime_admission_claim": False}

    for row in discoveries:
        if row.exact_identity in physical:
            if len(physical[row.exact_identity]) != 1:
                fail(row, "duplicate-physical-review-owner")
            retained.append(physical[row.exact_identity][0])
            continue
        binding = template_export._body_root_source_window(row)
        if binding is None or not isinstance(story_documents, Mapping):
            fail(row, "absent-discovery-without-current-source-binding")
        owner, pointer, window, execution = binding
        document = story_documents.get(owner)
        if not isinstance(document, Mapping) or not row.relative_path.startswith(f"Sorcery{owner[-1]}/"):
            fail(row, "source-owner-route-mismatch")
        try:
            claim = source_claim(row)
            _, _, _, source_window, projected, tokens, pointers = claim
            if binding in body_owner_proofs:
                receipts.append(body_receipt(row, claim))
                continue
        except ImportValidationError as exc:
            if hasattr(exc, "diagnostic"):
                raise
            fail(row, "invalid-current-source-" + type(exc).__name__)
        except (KeyError, TypeError, ValueError) as exc:
            fail(row, "invalid-source-scope-" + type(exc).__name__)
        cache_key = (row.relative_path, owner)
        if cache_key not in fresh_by_route:
            fresh_by_route[cache_key] = tuple(template_export.discover_templates(row.relative_path, f"{owner}-reference", document))
        targets: list[tuple[TranslationRow, object]] = []
        for spec in specs:
            if spec.relative_path != row.relative_path or spec.source_pointer != pointer or window != (0, spec.source_child_count):
                continue
            matching = [current for current in fresh_by_route[cache_key] if current.key == spec.key and current.source_pointer == pointer and current.canonical_original == spec.canonical_original and current.source_child_count == window[1] and current.source_fingerprint == spec.source_fingerprint and current.slots == spec.slots and current.child_layout_ids == spec.child_layout_ids]
            if len(matching) != 1:
                continue
            matches = physical.get((row.relative_path, spec.key, spec.canonical_original), ())
            if len(matches) > 1:
                fail(row, "duplicate-physical-migrated-owner")
            if len(matches) == 1:
                targets.append((matches[0], matching[0]))
        if len(targets) != 1:
            fail(row, "current-exact-owner-count-" + str(len(targets)))
        target, spec = targets[0]
        target_tokens = tuple(f"⟦{slot.name}:{slot.number:02d}⟧" for slot in spec.slots)
        if tuple(slot.source_pointer for slot in spec.slots) != pointers or tuple(template_export._TEMPLATE_TOKEN.findall(target.original)) != target_tokens or len(tokens) != len(target_tokens) or template_export._TEMPLATE_TOKEN.sub("\x00", row.original) != template_export._TEMPLATE_TOKEN.sub("\x00", target.original):
            fail(row, "physical-owner-slot-fixed-frame-mismatch")
        token_map = dict(zip(tokens, target_tokens))
        authored_payload = row.stage > 0 or row.translation not in ("", row.original)
        if authored_payload:
            if row.translation != "":
                translation_proof, reason = prove_template_token_binding(row, source_window=projected, source_document=document,
                    expected_tokens=tokens, translation=row.translation, document_digest_cache=document_digest_cache)
                if not translation_proof:
                    fail(row, "discovery-author-payload-" + reason)
            expected_translation = template_export._TEMPLATE_TOKEN.sub(lambda match: token_map[match.group(0)], row.translation)
            if target.translation != expected_translation or target.stage < row.stage:
                fail(row, "author-payload-or-approved-stage-loss")
        receipts.append({"schema": "sorcery-final-review-owner-migration/v1", "discovery": identity(row), "physical_owner": identity(target), "source_owner": owner, "source_pointer": pointer, "source_window": list(window), "execution_path": execution, "source_document_sha256": sha(document), "source_window_sha256": sha(source_window), "source_fingerprint": spec.source_fingerprint,
            "slot_occurrences": [{"discovery_token": old, "physical_token": new, "source_pointer": slot_pointer, "source_ast_sha256": sha(template_export.resolve_pointer(document, slot_pointer))} for old, new, slot_pointer in zip(tokens, target_tokens, pointers)],
            "child_layout_ids": list(spec.child_layout_ids), "authored_payload_present": authored_payload, "discovery_translation": row.translation, "discovery_stage": row.stage, "physical_translation": target.translation, "physical_stage": target.stage, "runtime_admission_claim": False})
    return tuple(retained), tuple(receipts)


def _minimal_registry(
    snapshot: TranslationSnapshot,
    export_result: Any,
    review_only_rows: Sequence[TranslationRow] = (),
    *,
    source_root: Path | None = None,
    frozen_inventory: Mapping[str, object] | None = None,
    story_documents: Mapping[str, object] | None = None,
    review_story_documents: Mapping[str, object] | None = None,
    source_author_snapshot: TranslationSnapshot | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> dict[str, object]:
    from packages.packager.registry_v3 import EXPORTER_V3

    specs = {
        (spec.relative_path, spec.key, spec.canonical_original): spec
        for spec in export_result.template_specs
    }
    branch_identities = {
        row.exact_identity
        for row in getattr(export_result, "branch_flush_rows", ())
    }
    entries: list[dict[str, object]] = []
    final_review_rows, owner_migrations = _final_review_registry_rows(
        snapshot, export_result, review_only_rows,
        review_story_documents if review_story_documents is not None else story_documents,
        source_author_snapshot=source_author_snapshot, source_root=source_root,
        document_digest_cache=document_digest_cache)
    review_only: list[dict[str, object]] = list(
        _review_only_entries_for_snapshot(snapshot, final_review_rows)
    )
    review_only_by_identity = {
        (
            entry["translation_file"],
            entry["key"],
            entry["original_sentinel"]["value"],
        ): entry
        for entry in review_only
    }
    for row in snapshot.rows:
        identity = row.exact_identity
        if identity in review_only_by_identity:
            continue
        spec = specs.get(identity)
        entry: dict[str, object] = {
            "translation_file": row.relative_path,
            "key": row.key,
            "original_sentinel": _sentinel(row.original),
        }
        if spec is not None:
            if not getattr(spec, "source_only", False) and getattr(spec, "publication", "runtime") != "review-only":
                entry.update(
                    {
                        "target_kind": "concat-layout",
                        "layout_id": spec.layout_id,
                        "publication_group": spec.layout_id,
                    }
                )
                entries.append(entry)
                continue
            review_only.append(
                {
                    **entry,
                    "target_kind": "body-review-only",
                    "source_only": True,
                    "runtime_runnable": False,
                    "publication": {"publication_rows": 0, "runtime_artifacts": 0},
                }
            )
            continue
        if identity in branch_identities:
            entries.append(
                {
                    **entry,
                    "target_kind": "concat-layout",
                    "layout_id": row.key,
                    "publication_group": row.key,
                }
            )
            continue
        entries.append(entry)
    # A no-prior regeneration still needs the same formal branch provenance as
    # registry v3.  The old implementation guessed from the synthetic key and
    # emitted ``concat-layout`` roots, losing window/slot identity.  Bind every
    # accepted root to the producer's audit and the current body inventory;
    # missing evidence is an explicit failure rather than a guessed fallback.
    branch_windows: list[dict[str, object]] = []
    audit = getattr(getattr(export_result, "render_inventory_inputs", None), "branch_audit", None)
    if branch_identities:
        if source_root is None or not isinstance(frozen_inventory, Mapping) or not isinstance(story_documents, Mapping):
            raise ImportValidationError(
                "minimal registry branch rows require frozen inventory and story documents"
            )
        if audit is None:
            raise ImportValidationError("minimal registry branch rows require a branch audit")
        assembled, _ = _assemble_body_render_inventory(
            story_documents, frozen_inventory, audit
        )
        source_inventory_sha256 = assembled.get("canonical_sha256")
        raw_records = assembled.get("records")
        if not isinstance(source_inventory_sha256, str) or len(source_inventory_sha256) != 64 or not isinstance(raw_records, list):
            raise ImportValidationError("minimal registry formal body inventory is malformed")
        formal_by_identity: dict[tuple[str, str, tuple[int, int]], Mapping[str, object]] = {}
        for record in raw_records:
            if (
                not isinstance(record, Mapping)
                or record.get("boundary_kind") != "branch-flush-window"
                or record.get("disposition") != "runtime-probe-required"
            ):
                continue
            raw_window = record.get("window")
            identity = (record.get("document_id"), record.get("source_pointer"), tuple(raw_window) if isinstance(raw_window, list) else ())
            if not isinstance(identity[0], str) or not isinstance(identity[1], str) or len(identity[2]) != 2:
                continue
            if identity in formal_by_identity:
                raise ImportValidationError("minimal registry has duplicate formal branch inventory identity")
            formal_by_identity[identity] = record
        from packages.packager.branch_bindings import (
            _BRANCH_FLUSH_FILES,
            branch_flush_leaf_bindings,
            branch_flush_layout_id,
            branch_flush_template_key,
            branch_flush_template_original,
        )
        rows_by_identity = {row.exact_identity: row for row in snapshot.rows}
        # Resolve direct leaves from source pointers; no key-prefix inference is
        # permitted for branch membership.
        try:
            _, _, resolved = template_export._resolve_rows(
                tuple(row for row in snapshot.rows if not row.key.endswith((".__template__", ".__body_template__", ".__postpositive_template__"))),
                Path(source_root),
            )
        except (OSError, ImportValidationError) as exc:
            raise ImportValidationError("minimal registry cannot resolve branch leaf provenance") from exc
        resolved_by_pointer = {
            (item.document_id, item.pointer): item.row for item in resolved
        }
        root_rows = {
            row.exact_identity: row
            for row in getattr(export_result, "branch_flush_rows", ())
        }
        branch_root_identities = set(root_rows)
        if branch_root_identities != branch_identities or not branch_identities.issubset(rows_by_identity):
            raise ImportValidationError("branch flush producer rows do not match snapshot identities")
        accepted_by_identity = {
            (_BRANCH_FLUSH_FILES.get(window.document), branch_flush_template_key(window), branch_flush_template_original(window)): window
            for window in audit.accepted
        }
        if set(accepted_by_identity) != branch_root_identities:
            raise ImportValidationError("branch flush producer rows do not exactly close audited windows")
        for identity in sorted(branch_root_identities):
            root_row = root_rows[identity]
            window = accepted_by_identity[identity]
            formal = formal_by_identity.get((window.document, window.source_pointer, window.window))
            if formal is None:
                raise ImportValidationError("minimal registry formal branch inventory record is missing")
            execution_path = formal.get("execution_path")
            source_ordinal = formal.get("source_ordinal")
            if (
                not isinstance(execution_path, str)
                or not execution_path
                or not isinstance(source_ordinal, list)
                or not source_ordinal
                or any(type(value) is not int or value < 0 for value in source_ordinal)
            ):
                raise ImportValidationError("minimal registry branch provenance is invalid")
            layout_id = branch_flush_layout_id(window)
            members: list[dict[str, str]] = []
            slots: list[dict[str, object]] = []
            captures: list[dict[str, object]] = []
            for binding in branch_flush_leaf_bindings(window):
                capture: dict[str, object] = {"kind": binding.kind, "path": binding.path, "branch": binding.branch, "occurrences": 1}
                if binding.kind == "literal":
                    capture["value"] = binding.text
                    captures.append(capture)
                    continue
                document_id = window.document + "-reference"
                member = resolved_by_pointer.get((document_id, binding.path))
                if member is None:
                    raise ImportValidationError(f"minimal registry branch leaf is missing: {window.document}{binding.path}")
                member_identity = member.exact_identity
                if member_identity not in rows_by_identity:
                    raise ImportValidationError("minimal registry branch leaf is absent from snapshot")
                member_entry = next((entry for entry in entries if (entry.get("translation_file"), entry.get("key"), entry.get("original_sentinel", {}).get("value") if isinstance(entry.get("original_sentinel"), Mapping) else None) == member_identity), None)
                if member_entry is None:
                    raise ImportValidationError("minimal registry branch leaf entry is missing")
                member_entry.update({"document": document_id, "json_pointer": binding.path, "publication_group": layout_id})
                capture["slot"] = binding.slot
                captures.append(capture)
                member_record = {"relative_path": member.relative_path, "key": member.key, "original": member.original}
                members.append(member_record)
                slots.append({"slot": binding.slot, "token": binding.token, "source_pointer": binding.path, "member": member_record})
            branch_entry = {
                "backend": "branch-flush-v1", "translation_file": root_row.relative_path,
                "key": root_row.key, "document": document_id, "json_pointer": window.source_pointer,
                "original_sentinel": _sentinel(root_row.original), "target_kind": "branch-flush-layout",
                "layout_id": layout_id, "publication_group": layout_id,
                "root": {"relative_path": root_row.relative_path, "key": root_row.key, "original": root_row.original},
                "parent_runtime_path": window.document + window.source_pointer,
                "source_owner": window.document, "source_pointer": window.source_pointer,
                "source_window": list(window.window), "execution_path": execution_path,
                "source_ordinal": list(source_ordinal), "source_inventory_sha256": source_inventory_sha256,
                "window": list(window.window), "source_fingerprint": window.source_fingerprint,
                "members": members, "slots": slots, "captures": captures,
                "branch_captures": _branch_captures(window),
                "branch_paths": list(window.branch_paths),
                "hook_contract_id": HOOK_CONTRACT["contract_id"],
                "backend_evidence": backend_evidence_for_layout(
                    "branch-flush-v1", document_id, window.source_pointer,
                    window.source_fingerprint,
                ),
            }
            entries = [entry for entry in entries if (entry.get("translation_file"), entry.get("key"), entry.get("original_sentinel", {}).get("value") if isinstance(entry.get("original_sentinel"), Mapping) else None) != identity]
            entries.append(branch_entry)
            branch_windows.append(branch_entry)
    template_count = sum(item.get("target_kind") == "concat-layout" for item in entries)
    branch_count = len(branch_windows)
    leaf_count = len(entries) - template_count - branch_count
    registry: dict[str, object] = {
        "schema": SCHEMA_V3,
        "exporter_version": EXPORTER_V3,
        "translation_paths": list(snapshot.relative_paths),
        "containers": [],
        "documents": [],
        "entries": sorted(entries, key=lambda item: (item["translation_file"], item["key"], item["original_sentinel"]["value"])),
        "shadowed": [],
        "shadowed_entries": [],
        "review_only_entries": sorted(review_only, key=lambda item: (item["translation_file"], item["key"])),
        "review_owner_migrations": list(owner_migrations),
        "counts": {
            "legacy_leaf_rows": leaf_count,
            "legacy_active_leaf_targets": leaf_count,
            "template_owned_rows": 0,
            "shadowed_aliases": 0,
            "template_rows": template_count,
            "publication_groups": template_count + branch_count,
            "v3_active_targets": len(entries),
            "branch_flush_template_rows": branch_count,
            "branch_flush_windows": branch_count,
            "branch_flush_excluded": len(getattr(audit, "excluded", ())),
            "physical_files": len(snapshot.relative_paths),
        },
    }
    if branch_windows:
        registry["source_inventory_sha256"] = source_inventory_sha256
        registry["branch_flush_inventory_sha256"] = inventory_digest(frozen_inventory)
        registry["branch_flush_contract"] = dict(HOOK_CONTRACT)
    return registry


def _build_registry(
    snapshot: TranslationSnapshot,
    export_result: Any,
    source_root: Path,
    prior_path: Path | None,
    frozen_inventory: Mapping[str, object] | None,
    story_documents: Mapping[str, object] | None,
    review_only_rows: Sequence[TranslationRow] = (),
    *,
    review_story_documents: Mapping[str, object] | None = None,
    source_author_snapshot: TranslationSnapshot | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> dict[str, object]:
    # Review discovery has current SOURCE even without branch-publication inputs.
    if review_story_documents is None:
        review_story_documents = _load_discovery_story_documents(source_root, story_documents)
    if prior_path is None:
        return _minimal_registry(
            snapshot,
            export_result,
            review_only_rows,
            source_root=source_root,
            frozen_inventory=frozen_inventory,
            story_documents=story_documents,
            review_story_documents=review_story_documents,
            source_author_snapshot=source_author_snapshot,
            document_digest_cache=document_digest_cache,
        )
    prior = _read_json(prior_path)
    if not isinstance(prior, Mapping):
        raise ImportValidationError("registry input must be an object")
    review_only_rows, owner_migrations = _final_review_registry_rows(
        snapshot, export_result, review_only_rows, review_story_documents,
        source_author_snapshot=source_author_snapshot, source_root=source_root,
        document_digest_cache=document_digest_cache)
    registry = rebuild_registry_v3_for_snapshot(
        snapshot, source_root, prior, frozen_inventory=frozen_inventory,
        story_documents=story_documents, review_only_rows=review_only_rows,
    )
    registry["review_owner_migrations"] = list(owner_migrations)
    return registry


def _write_report(path: Path, payload: Mapping[str, object]) -> None:
    write_report_pair(path, dict(payload))


def _preserve_failed_regeneration(staging: Path, output: Path, error: BaseException) -> Path:
    """Retain an explicitly failed phase cache without publishing a candidate."""
    diagnostic = output.parent / f"{output.name}.failed-diagnostics-{uuid.uuid4().hex[:12]}"
    shutil.copytree(staging, diagnostic, symlinks=True)
    coverage_path = diagnostic / "reports/coverage.json"
    coverage = _read_json(coverage_path) if coverage_path.is_file() else {}
    issue_names = ("missing_identities", "duplicate_identities", "unsupported_identities", "source_mismatches", "sentinel_hash_mismatches")
    issues = {name: coverage.get(name, []) for name in issue_names}
    _write_report(diagnostic / "failure.json", {
        "schema": "sorcery-utf8-regeneration-failure-cache/v1",
        "status": "FAIL_CLOSED", "published": False,
        "scope": "failed staged rows/reports only; not a primary, review acceptance or runtime publication",
        "intended_output": str(output), "exception_type": type(error).__name__,
        "exception_message": str(error), "issue": getattr(error, "diagnostic", None),
        "coverage_issue_counts": {name: len(values) for name, values in issues.items()},
        "coverage_issues": issues,
    })
    return diagnostic


def _build_report_payloads(
    export_result: Any,
    output_rows: Sequence[TranslationRow],
    registry: Mapping[str, object],
    *,
    workers: int = DEFAULT_WORKERS,
) -> tuple[object, object, object]:
    """Compute independent reports concurrently in a stable report order."""

    jobs = (
        lambda: build_migration_report(export_result),
        lambda: build_template_export_diff(export_result),
        lambda: build_coverage_report(output_rows, registry),
    )
    return tuple(_parallel_ordered(jobs, lambda job: job(), workers=workers))


def _read_exported_route_for_verify(
    staging: Path,
    relative: str,
) -> str:
    """Validate one staged route."""

    target = staging.joinpath(*PurePosixPath(relative).parts)
    if not target.is_file():
        raise ImportValidationError(f"template export route is missing: {relative}")
    try:
        value = json.loads(target.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ImportValidationError(f"template export route is invalid JSON: {relative}") from exc
    if not isinstance(value, list) or not all(isinstance(row, dict) for row in value):
        raise ImportValidationError(f"template export route is not a row array: {relative}")
    return relative


def _verify_export(
    staging: Path,
    snapshot: TranslationSnapshot,
    *,
    ownership_plan: FixedLiteralOwnershipPlan | None = None,
    workers: int = DEFAULT_WORKERS,
) -> tuple[str, ...]:
    """Verify the staged route set before publishing the candidate."""
    expected = tuple(snapshot.relative_paths)
    if len(expected) != len(set(expected)):
        raise ImportValidationError("template export route set contains duplicates")
    if not expected:
        raise ImportValidationError("template export contains no routes")
    for relative in expected:
        parsed = PurePosixPath(relative)
        if parsed.is_absolute() or any(part in ("", ".", "..") for part in parsed.parts):
            raise ImportValidationError(f"template export route is unsafe: {relative!r}")
    metadata = {"manifest.json", "paratranz-registry.json"}
    actual_routes = {
        path.relative_to(staging).as_posix()
        for path in staging.rglob("*.json")
        if path.is_file()
        and path.relative_to(staging).as_posix() not in metadata
        and path.relative_to(staging).parts[0] != "reports"
    }
    if actual_routes != set(expected):
        missing = sorted(set(expected) - actual_routes)
        extra = sorted(actual_routes - set(expected))
        raise ImportValidationError(
            f"template export route set differs from current structure: "
            f"missing={missing} extra={extra}"
        )
    actual = _parallel_ordered(
        expected,
        lambda relative: _read_exported_route_for_verify(staging, relative),
        workers=workers,
    )
    if ownership_plan is not None:
        # ``snapshot`` is the exact in-memory row set used to write the staged
        # files.  Validate that set here as well as in the exporter: this is
        # the last common seam before the staged directory is renamed, and it
        # prevents a regeneration-specific ordering/merge change from
        # bypassing the root-only fixed-literal contract.
        validate_no_template_fixed_literal_rows(snapshot.rows, ownership_plan)
    return tuple(actual)


_SOURCE_POINTER_LINE_RE = re.compile(
    r"^\s*Source pointer\s*[:：]\s*(?P<pointer>/[^\r\n]*?)\s*$",
    re.IGNORECASE,
)
_SOURCE_WINDOW_LINE_RE = re.compile(
    r"^\s*Source window\s*[:：]\s*\[\s*(?P<start>[0-9]+)\s*,\s*(?P<end>[0-9]+)\s*\]\s*$",
    re.IGNORECASE,
)
_SOURCE_OWNER_LINE_RE = re.compile(
    r"^\s*Source owner\s*[:：]\s*(?P<owner>[^\r\n]+?)\s*$",
    re.IGNORECASE,
)


def _source_pointer_from_context(context: str | None) -> str | None:
    """Read an exact source pointer from review metadata.

    ParaTranz wraps long context lines and different exporters have emitted
    both ASCII and full-width colons.  Pointer metadata is structural, so
    accept surrounding horizontal whitespace but require the JSON-pointer
    leading slash; no translated text is consulted.
    """

    if not isinstance(context, str):
        return None
    pointers: list[str] = []
    for line in context.splitlines():
        match = _SOURCE_POINTER_LINE_RE.fullmatch(line)
        if match is not None:
            pointers.append(match.group("pointer").strip())
    # A repeated machine header is ambiguous even when both values happen to
    # be equal.  Treat it as absent so callers fall back to exact current
    # discovery instead of silently choosing the first assertion.
    if len(pointers) != 1:
        return None
    pointer = pointers[0]
    try:
        tokens = _pointer_tokens(pointer)
    except ImportValidationError:
        return None
    # ``_pointer_tokens`` currently enforces this itself, but keeping the
    # round-trip check at this boundary makes the fail-closed contract explicit
    # if the pointer decoder ever becomes more permissive.
    return pointer if canonical_pointer(tokens) == pointer else None


def _source_window_from_context(context: str | None) -> tuple[int, int] | None:
    """Read an exact body-window range from review metadata.

    This is used only for migrating an older synthetic row whose suffix was
    ``.__template__``.  Requiring the explicit source window keeps that
    compatibility path occurrence-specific; a sentence/key resemblance is
    never enough to carry a translation across a regenerated body root.
    """

    if not isinstance(context, str):
        return None
    for line in context.splitlines():
        match = _SOURCE_WINDOW_LINE_RE.fullmatch(line)
        if match is not None:
            start = int(match.group("start"))
            end = int(match.group("end"))
            if end > start:
                return start, end
            return None
    return None


def _source_owner_from_context(context: str | None) -> str | None:
    """Read the exact source-document id carried by a body-root context."""

    if not isinstance(context, str):
        return None
    for line in context.splitlines():
        match = _SOURCE_OWNER_LINE_RE.fullmatch(line)
        if match is not None:
            owner = match.group("owner").strip()
            return owner or None
    return None


def _augment_exact_frontier_edges(
    groups: dict[tuple[str, str, str], tuple[tuple[str, str, str], ...]],
    *,
    branch_frontiers: Mapping[tuple[str, str, str], tuple[str, str, tuple[int, int]]],
    body_frontiers: Mapping[tuple[str, str, str], tuple[str, str, tuple[int, int]]],
) -> None:
    """Connect branch/body duplicate frontiers using exact source provenance.

    The edge is ownership metadata emitted by the generator.  Matching is
    restricted to route, source pointer and bounded source window; key,
    original text, and physical adjacency are deliberately ignored.
    """
    def valid_provenance(
        value: object,
    ) -> tuple[str, str, tuple[int, int]] | None:
        if not isinstance(value, tuple) or len(value) != 3:
            return None
        route, pointer, window = value
        if (
            not isinstance(route, str)
            or not route
            or not isinstance(pointer, str)
            or not pointer.startswith("/")
            or not isinstance(window, tuple)
            or len(window) != 2
            or any(type(item) is not int or item < 0 for item in window)
            or window[1] <= window[0]
        ):
            return None
        try:
            tokens = _pointer_tokens(pointer)
        except ImportValidationError:
            return None
        if canonical_pointer(tokens) != pointer:
            return None
        return route, pointer, window

    by_provenance: dict[tuple[str, str, tuple[int, int]], list[tuple[str, str, str]]] = {}
    for identity, provenance in body_frontiers.items():
        normalized = valid_provenance(provenance)
        if (
            normalized is not None
            and isinstance(identity, tuple)
            and len(identity) == 3
            and isinstance(identity[0], str)
            and identity[0] == normalized[0]
        ):
            by_provenance.setdefault(normalized, []).append(identity)
    for branch, provenance in branch_frontiers.items():
        normalized = valid_provenance(provenance)
        if (
            normalized is None
            or not isinstance(branch, tuple)
            or len(branch) != 3
            or not isinstance(branch[0], str)
            or branch[0] != normalized[0]
        ):
            continue
        matches = by_provenance.get(normalized, ())
        if len(matches) != 1 or branch not in groups:
            continue
        body = matches[0]
        # A raw conditional skeleton is not a materialized review root.  Do
        # not advertise it as a branch member: doing so makes the downstream
        # template group treat unresolved braces as publishable content.
        if "{" in body[2] or "}" in body[2]:
            continue
        current = list(groups[branch])
        if body != branch and body not in current:
            groups[branch] = tuple((*current, body))


def _prior_occurrence_has_exact_ast_binding(
    row: TranslationRow,
    source: Sequence[object],
    source_document: Mapping[str, object],
    *,
    source_pointer: str,
    window: tuple[int, int],
    prior: Mapping[str, object],
) -> bool:
    """Prove that a prior anchor still describes this current AST window.

    A prior review index is presentation continuity, not source authority.  A
    pointer and an in-range window can survive a source edit while resolving to
    an unrelated list of the same length.  Rebuild the current fixed/dynamic
    skeleton against the exact root identity and, when present, check the
    prior slot metadata against the direct dynamic nodes.  Historical body
    roots may use an older token name derived from the same node; the shared
    proof helper accepts only those AST-derived aliases and rejects arbitrary
    names.

    Branch-flush roots have leaf tokens for nested branch leaves rather than
    one token per direct AST mapping.  Their producer has a separate exact
    source projection, so validate that projection by its deterministic key and
    original before applying the generic body proof.
    """

    start, end = window
    if start < 0 or end <= start or end > len(source):
        return False
    source_window = source[start:end]

    is_branch_flush = template_export._is_branch_flush_template_key(row.key)
    branch_window = None
    if is_branch_flush:
        try:
            from packages.packager.branch_flush import _inspect_window

            branch_window, reason = _inspect_window(
                str(prior.get("source_owner") or ""),
                source_document,
                source_pointer,
                window,
            )
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            return False
        if (
            branch_window is None
            or reason is not None
            or row.key != template_export.branch_flush_template_key(branch_window)
            or row.original != template_export.branch_flush_template_original(branch_window)
        ):
            return False
        branch_bindings = tuple(
            binding for binding in template_export.branch_flush_leaf_bindings(branch_window)
            if binding.kind == "slot"
        )
        branch_tokens = tuple(binding.token for binding in branch_bindings)
        if any(token is None for token in branch_tokens):
            return False
        if "slots" in prior:
            slots = prior.get("slots")
            if not isinstance(slots, list) or len(slots) != len(branch_tokens):
                return False
            slot_tokens: list[str] = []
            for slot in slots:
                if not isinstance(slot, Mapping) or set(slot) != {"token", "expression"}:
                    return False
                token = slot.get("token")
                expression = slot.get("expression")
                if not isinstance(token, str) or not isinstance(expression, str):
                    return False
                slot_tokens.append(token)
            if tuple(slot_tokens) != branch_tokens:
                return False
        if "slot_sources" in prior:
            slot_sources = prior.get("slot_sources")
            if not isinstance(slot_sources, list) or len(slot_sources) != len(branch_tokens):
                return False
            observed_tokens: list[str] = []
            observed_pointers: list[str] = []
            for slot_source in slot_sources:
                if not isinstance(slot_source, Mapping) or set(slot_source) != {
                    "token", "source_pointer"
                }:
                    return False
                token = slot_source.get("token")
                pointer = slot_source.get("source_pointer")
                if not isinstance(token, str) or not isinstance(pointer, str):
                    return False
                observed_tokens.append(token)
                observed_pointers.append(pointer)
            expected_pointers = tuple(binding.path for binding in branch_bindings)
            if (
                tuple(observed_tokens) != branch_tokens
                or tuple(observed_pointers) != expected_pointers
            ):
                return False
        return True

    # ``source_window`` is passed as the bounded slice by the caller.  Keep the
    # direct source indexes here so slot_sources are checked as absolute JSON
    # pointers instead of window-local guesses.
    direct_dynamic_indexes = tuple(
        start + index
        for index, value in enumerate(source_window)
        if not isinstance(value, str)
    )
    tokens = tuple(_TEMPLATE_TOKEN.findall(row.original))
    if len(direct_dynamic_indexes) != len(tokens):
        # Every ordinary template must have exact dynamic-count parity.
        return False
    else:
        skeleton: list[str] = []
        token_index = 0
        for value in source_window:
            if isinstance(value, str):
                skeleton.append(value)
                continue
            if token_index >= len(tokens):
                return False
            skeleton.append(tokens[token_index])
            token_index += 1
        if token_index != len(tokens) or "".join(skeleton) != row.original:
            return False

    # Prior slot metadata is optional in older review indexes, but a supplied
    # field is an explicit claim and must close exactly against this window.
    if "slots" in prior:
        slots = prior.get("slots")
        if not isinstance(slots, list) or len(slots) != len(tokens):
            return False
        slot_tokens: list[str] = []
        for slot in slots:
            if not isinstance(slot, Mapping) or set(slot) != {"token", "expression"}:
                return False
            token = slot.get("token")
            expression = slot.get("expression")
            if not isinstance(token, str) or not isinstance(expression, str):
                return False
            slot_tokens.append(token)
        if tuple(slot_tokens) != tokens:
            return False

    if "slot_sources" in prior:
        slot_sources = prior.get("slot_sources")
        if not isinstance(slot_sources, list) or len(slot_sources) != len(tokens):
            return False
        expected_pointers = tuple(
            f"{source_pointer.rstrip('/')}/{index}"
            for index in direct_dynamic_indexes
        )
        observed_pointers: list[str] = []
        observed_tokens: list[str] = []
        for slot_source in slot_sources:
            if not isinstance(slot_source, Mapping) or set(slot_source) != {
                "token", "source_pointer"
            }:
                return False
            token = slot_source.get("token")
            pointer = slot_source.get("source_pointer")
            if not isinstance(token, str) or not isinstance(pointer, str):
                return False
            observed_tokens.append(token)
            observed_pointers.append(pointer)
        if tuple(observed_tokens) != tokens or tuple(observed_pointers) != expected_pointers:
            return False

    # A no-dynamic body root is still safe to anchor only when its fixed source
    # text exactly equals the root identity.  Tokenized roots additionally need
    # the shared current-AST naming proof, which catches a resolvable but
    # semantically different dynamic node.
    if not direct_dynamic_indexes:
        return "".join(value for value in source_window if isinstance(value, str)) == row.original

    from .fixed_literal_ownership import prove_template_token_binding

    proved, _ = prove_template_token_binding(
        row,
        source_window=source_window,
        source_document=source_document,
        expected_tokens=tokens,
    )
    return proved


def _seed_empty_root_from_fixed_claim(
    root: TranslationRow,
    claim: object,
    merged: Mapping[tuple[str, str, str], Mapping[str, Any]],
    source_documents: Mapping[str, object],
    *,
    carrier_stages: Mapping[tuple[str, str, str], int] | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> TranslationRow | None:
    """Compose one blank/source-copy root from its exact fixed AST carriers.

    This is intentionally an occurrence-level operation.  The ownership claim
    supplies the source pointer and each direct segment pointer; the current
    source list supplies the dynamic boundaries and the root's original
    skeleton supplies the reserved token spelling.  Missing, duplicate, or
    untranslated carriers fail closed so a partial group is never deleted.
    An exact positive-stage empty translation is an intentional deletion and
    contributes an empty piece, never an English fallback.
    """

    if root.translation == " " or (root.translation != root.original and (root.translation.strip() or root.stage > 0)):
        return None
    source_owner = _source_owner_from_context(root.context)
    source_pointer = getattr(claim, "source_pointer", None)
    if not isinstance(source_owner, str) or not isinstance(source_pointer, str):
        return None
    document = source_documents.get(source_owner)
    if document is None:
        return None
    try:
        source = template_export.resolve_pointer(document, source_pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return None
    if not isinstance(source, list):
        return None
    window = _source_window_from_context(root.context)
    if window is None:
        return None
    start, end = window
    if start < 0 or end > len(source) or end <= start:
        return None
    from .fixed_literal_ownership import prove_template_token_binding

    bound, _ = prove_template_token_binding(
        root, source_window=source[start:end], source_document=document,
        translation=root.original,
        document_digest_cache=document_digest_cache,
    )
    if not bound:
        return None

    # Every claim segment must be a unique direct child of the claimed source
    # list.  Do not turn a nested pointer or a repeated claim into a guessed
    # fixed carrier.
    segments = getattr(claim, "segments", ())
    by_pointer: dict[str, object] = {}
    for segment in segments:
        pointer = getattr(segment, "source_pointer", None)
        identity = getattr(segment, "identity", None)
        if (
            not isinstance(pointer, str)
            or not isinstance(identity, tuple)
            or len(identity) != 3
            or identity[0] != root.relative_path
            or pointer in by_pointer
        ):
            return None
        parent, separator, child = pointer.rpartition("/")
        if not separator or parent != source_pointer.rstrip("/") or not child.isdigit():
            return None
        by_pointer[pointer] = segment

    tokens = _TEMPLATE_TOKEN.findall(root.original)
    dynamic_count = sum(not isinstance(value, str) for value in source[start:end])
    if dynamic_count != len(tokens):
        return None

    # Prove that the claim's source window is the exact skeleton represented by
    # this root.  This is the only text comparison here, and it compares source
    # AST shape to the root's own original token skeleton, never translations.
    skeleton: list[str] = []
    skeleton_token_index = 0
    for value in source[start:end]:
        if isinstance(value, str):
            skeleton.append(value)
            continue
        if skeleton_token_index >= len(tokens):
            return None
        skeleton.append(tokens[skeleton_token_index])
        skeleton_token_index += 1
    if skeleton_token_index != len(tokens) or "".join(skeleton) != root.original:
        return None

    pieces: list[str] = []
    token_index = 0
    used_pointers: set[str] = set()
    for index in range(start, end):
        value = source[index]
        pointer = f"{source_pointer.rstrip('/')}/{index}"
        if isinstance(value, str):
            if value == "":
                pieces.append("")
                continue
            segment = by_pointer.get(pointer)
            if segment is None:
                if template_export._is_branch_flush_literal(value):
                    pieces.append(value)
                    continue
                return None
            identity = getattr(segment, "identity")
            carrier = merged.get(identity)
            translation = carrier.get("translation") if carrier is not None else None
            if not isinstance(translation, str):
                return None
            if translation != " " and not translation.strip():
                stage = carrier.get("stage", (carrier_stages or {}).get(identity, 0))
                if translation != "" or type(stage) is not int or stage <= 0:
                    return None
            if translation == value and not template_export._is_branch_flush_literal(value):
                return None
            used_pointers.add(pointer)
            pieces.append(translation)
            continue
        if token_index >= len(tokens):
            return None
        # Dynamic slots are emitted in source-AST order, never in translated
        # text order.  This preserves the runtime token ABI while fixed text
        # is being moved into the root.
        pieces.append(tokens[token_index])
        token_index += 1

    if used_pointers != set(by_pointer) or token_index != len(tokens):
        return None
    return replace(root, translation="".join(pieces))


def _legacy_body_row_for_candidate(
    rows: Sequence[TranslationRow],
    route: str,
    candidate: object,
) -> TranslationRow | None:
    """Find one old body row by route + source identity + original.

    Static body coverage now owns ``.__body_template__``.  A previous export
    could have used the generic ``.__template__`` suffix, so its exact
    translation/stage should survive when the old context still carries the
    candidate's source pointer and window.  Missing metadata is intentionally
    not guessed, while multiple matches are an actionable data ambiguity.
    """

    identity = getattr(candidate, "identity", None)
    pointer = getattr(identity, "source_pointer", None)
    window = getattr(identity, "window", None)
    original = getattr(candidate, "original", None)
    key = getattr(candidate, "key", None)
    if (
        not isinstance(pointer, str)
        or not isinstance(window, tuple)
        or len(window) != 2
        or not isinstance(original, str)
        or not isinstance(key, str)
    ):
        return None
    matches = [
        row
        for row in rows
        if row.relative_path == route
        and row.original == original
        and row.key != key
        and row.key.endswith(".__template__")
        and _source_pointer_from_context(row.context) == pointer
        and _source_window_from_context(row.context) == window
    ]
    if len(matches) > 1:
        raise ImportValidationError(
            "ambiguous legacy body row for exact source identity: "
            f"{route}::{pointer}::{window}"
        )
    return matches[0] if matches else None


def _template_groups(export_result: TemplateExportResult) -> dict[str, object]:
    """Write the exporter-owned groups in physical route order."""
    fields = ("relative_path", "key", "original")
    groups = []
    for row in export_result.physical_rows:
        identity = row.exact_identity
        proof = export_result.row_provenance.get(identity)
        if proof is None or proof.owner_key != row.key:
            continue
        group = {
            "root": dict(zip(fields, identity)),
            "members": [dict(zip(fields, member)) for member in proof.members],
        }
        document = export_result.source_documents_by_route.get(row.relative_path)
        if proof.source_pointer is not None:
            group["source_pointer"] = proof.source_pointer
        if proof.window is not None:
            group["source_window"] = list(proof.window)
            if document is not None and proof.source_pointer is not None:
                group["source_ordinal"] = list(source_window_ordinal(document, proof.source_pointer, proof.window))
        groups.append(group)
    return {"schema": "sorcery-template-groups/v1", "groups": groups}


def _rename_without_overwrite(staging: Path, output: Path) -> None:
    """Rename a verified candidate using Windows' no-replace semantics."""

    # Unlike Path.replace(), os.rename() maps to MoveFileEx without
    # replacement on Windows and therefore fails if another process creates
    # the destination after the initial absence check.  The caller removes
    # only its staging directory after such a failure, never the destination.
    try:
        os.rename(staging, output)
    except FileExistsError as exc:
        raise ImportValidationError(
            f"output was created concurrently; refusing to overwrite: {output}"
        ) from exc


def _stamp_export_provenance(
    staging: Path,
    output: Path,
    *,
    provenance: Mapping[str, str],
) -> None:
    """Bind existing directory artifacts to this candidate generation."""

    for path in sorted(
        (
            *staging.glob("*.json"),
            *staging.glob("reports/*.json"),
        ),
        key=lambda item: item.relative_to(staging).as_posix(),
    ):
        relative = path.relative_to(staging).as_posix()
        if not path.is_file():
            continue
        try:
            payload = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError):
            continue
        if not isinstance(payload, dict):
            continue
        final_provenance = dict(provenance)
        final_provenance["candidate_root"] = str(output.resolve(strict=False))
        for field in ("run_id", "source_fingerprint", "candidate_root"):
            value = final_provenance.get(field)
            if isinstance(value, str) and value.strip():
                payload[field] = value
        if payload.get("schema") != "sorcery-review-index/v1":
            payload["translation_fingerprint"] = final_provenance[
                "translation_fingerprint"
            ]
            payload["legacy_fingerprint"] = final_provenance[
                "legacy_fingerprint"
            ]
            payload["provenance"] = final_provenance
        if relative == "manifest.json":
            payload["fresh"] = True
        if "candidate" in payload:
            payload["candidate"] = final_provenance["candidate_root"]
        path.write_text(
            json.dumps(payload, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
            newline="\n",
        )


def _run_source_review_pre_publish_gate(
    staging: Path,
    output: Path,
    snapshot: TranslationSnapshot,
    *,
    source_root: Path,
    story_documents: Mapping[str, object],
    provenance: Mapping[str, str],
    command: str,
    produced_at: str,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> Mapping[str, object]:
    """Check the staged source-qualified rows before publication."""
    from packages.packager.core import _document_for, _read_source_document
    if document_digest_cache is None:
        document_digest_cache = SourceDocumentDigestCache()

    report: dict[str, object] = {
        "schema": "sorcery-source-review-prepublish/v1", "status": "FAIL",
        "acceptance_role": "editorial-source-review",
        "runtime_admission_claim": False, "command": command, "produced_at": produced_at,
        **provenance, "candidate_root": str(output.resolve(strict=False)),
    }
    try:
        if not command.strip() or not produced_at.strip() or not story_documents:
            raise ImportValidationError("source review requires current source and command provenance")
        read = lambda path: json.loads(path.read_text(encoding="utf-8"))
        routes = tuple(snapshot.relative_paths)
        manifests = {name: read(staging / name) for name in (
            "manifest.json", "paratranz-registry.json", "reports/coverage.json",
            "reports/template-groups.json", "reports/source-expected-occurrences.json",
            "reports/body-physical-sequence.json", "reports/review-index.json",
        )}
        expected_root = str(output.resolve(strict=False))
        for name, payload in manifests.items():
            if not isinstance(payload, Mapping):
                raise ImportValidationError(f"source review artifact must be an object: {name}")
            for field in ("run_id", "source_fingerprint", "candidate_root"):
                expected = expected_root if field == "candidate_root" else provenance.get(field)
                if not isinstance(expected, str) or not expected or payload.get(field) != expected:
                    raise ImportValidationError(f"source review artifact provenance mismatch: {name}:{field}")
        manifest = manifests["manifest.json"]
        if manifest.get("translation_paths") != list(routes) or manifest.get("rows") != len(snapshot.rows):
            raise ImportValidationError("source review manifest physical routes/rows mismatch")
        coverage = manifests["reports/coverage.json"]
        if coverage.get("valid") is not True or any(coverage.get(name) for name in (
            "missing_identities", "duplicate_identities", "source_mismatches",
            "sentinel_hash_mismatches", "unsupported_identities",
        )):
            raise ImportValidationError("source review coverage is invalid")
        index = validate_review_index(manifests["reports/review-index.json"])
        index_rows = {tuple(item[k] for k in ("relative_path", "key", "original")): item for item in index["rows"]}
        raw = {route: read(staging / route) for route in routes}
        fields = lambda row: tuple(row.get(k) for k in ("key", "original", "translation", "stage"))
        expected_fields = {row.exact_identity: (row.key, row.original, row.translation, row.stage) for row in snapshot.rows}
        actual_fields = {(route, row["key"], row["original"]): fields(row) for route in routes for row in raw[route]}
        if actual_fields != expected_fields or sum(map(len, raw.values())) != len(actual_fields):
            raise ImportValidationError("source review primary exact author fields/occurrences changed")
        occurrences = manifests["reports/source-expected-occurrences.json"].get("occurrences")
        if (not isinstance(occurrences, list)
            or [tuple(item["identity"][k] for k in ("relative_path", "key", "original")) for item in occurrences]
               != [row.exact_identity for row in snapshot.rows]):
            raise ImportValidationError("source review current expected occurrence ledger mismatch")
        primary_rows = tuple(TranslationRow(route, row["key"], row["original"], row.get("translation", ""),
            row.get("stage", 0), row.get("context")) for route in routes for row in raw[route])
        primary_sha = _author_snapshot_digest(primary_rows, tuple(sorted(routes)))
        route_sha = {route: hashlib.sha256((staging / route).read_bytes()).hexdigest() for route in routes}
        if manifest.get("output_snapshot_sha256") != primary_sha or manifest.get("physical_route_sha256") != route_sha:
            raise ImportValidationError("source review manifest primary fingerprint mismatch")
        report.update(routes=len(routes), rows=len(primary_rows), primary_canonical_sha256=primary_sha,
                      physical_route_sha256=route_sha, source_tree_sha256=_source_tree_marker(story_documents))

        # Load each native document once without resolving duplicate English or
        # guessing a source owner from text. Ordinary roots are compared with
        # their actual current native specification; body roots use the same
        # bounded AST/slot/branch proof as registry source-role migrations.
        documents = dict(story_documents)
        fresh_specs = {}
        for route in routes:
            route_spec = _document_for(route)
            if route_spec.id not in documents:
                documents[route_spec.id] = _read_source_document(source_root, route_spec)[1]
            document = documents[route_spec.id]
            for spec in template_export.discover_templates(route, route_spec.id, document):
                fresh_specs[(route, spec.key, spec.canonical_original)] = spec
        physical = {row.exact_identity: row for row in primary_rows}
        from .source_facts import _canonical_json as source_facts_json
        document_sha = {owner: hashlib.sha256(source_facts_json(document).encode("utf-8")).hexdigest()
                        for owner, document in documents.items()}
        from .review_artifacts import context_contract
        for identity, item in index_rows.items():
            if identity not in physical:
                raise ImportValidationError("source review index contains an absent physical occurrence")
            raw_contract = context_contract({"key": identity[1], "original": identity[2],
                                            "context": physical[identity].context}, identity[0])
            for field in ("source_owner", "source_pointer", "source_window", "execution_path", "slot_sources"):
                if field in item and raw_contract.get(field) != item[field]:
                    raise ImportValidationError("source review raw/index source binding mismatch: " + str(identity) + ":" + field)
            proofs = ([item["source_literal"]] if "source_literal" in item else []) + item.get("source_slots", [])
            for proof in proofs:
                owner = proof["source_owner"]
                document = documents.get(owner)
                if (document is None or proof.get("source_fingerprint") != document_sha[owner]
                    or resolve_pointer(document, proof["source_pointer"]) != proof["source_node"]):
                    raise ImportValidationError("source review literal/slot actual AST fingerprint mismatch: " + str(identity))
        roots = [tuple(group["root"][k] for k in ("relative_path", "key", "original"))
                 for group in manifests["reports/template-groups.json"]["groups"]]
        for group in manifests["reports/template-groups.json"]["groups"]:
            parent = tuple(group["root"][k] for k in ("relative_path", "key", "original"))
            parent_contract = index_rows[parent]
            pp, window = parent_contract.get("source_pointer"), parent_contract.get("source_window")
            for member in group["members"]:
                child = tuple(member[k] for k in ("relative_path", "key", "original"))
                cp = index_rows.get(child, {}).get("source_pointer")
                prefix = pp.rstrip("/") + "/" if isinstance(pp, str) else None
                bound = child[0] == parent[0] and isinstance(cp, str) and prefix is not None
                if bound and cp == pp:
                    child_window = index_rows[child].get("source_window")
                    bound = (window is not None and child_window is not None
                             and window[0] <= child_window[0] < child_window[1] <= window[1]
                             and child_window != window)
                elif bound:
                    bound = cp.startswith(prefix)
                    if bound and window is not None:
                        head = cp[len(prefix):].split("/", 1)[0]
                        bound = head.isdecimal() and window[0] <= int(head) < window[1]
                if not bound:
                    raise ImportValidationError("source review member outside current owner AST window/branch: "
                                                + repr((parent, child)))
        source_root_issues = []
        for identity in roots:
            try:
                if identity not in physical or identity not in index_rows:
                    raise ImportValidationError("source review formal root physical/index closure missing")
                row, item = physical[identity], index_rows[identity]
                if row.key.endswith((".__body_template__", ".__postpositive_template__")):
                    from .body_export_support import reprove_body_guard_context
                    if reprove_body_guard_context(row, story_documents, report["source_tree_sha256"]) is None:
                        _prove_editorial_body_source_row(row, story_documents, report["source_tree_sha256"],
                            document_digest_cache=document_digest_cache)
                elif template_export._is_branch_flush_template_key(row.key):
                    owner, pointer, window = item.get("source_owner"), item.get("source_pointer"), item.get("source_window")
                    document = documents.get(owner)
                    if not isinstance(document, Mapping) or not _prior_occurrence_has_exact_ast_binding(
                        row, resolve_pointer(document, pointer), document, source_pointer=pointer,
                        window=tuple(window), prior=item):
                        raise ImportValidationError("source review branch-flush current AST proof mismatch")
                else:
                    spec = fresh_specs.get(identity)
                    if (spec is None or item.get("source_pointer") != spec.source_pointer
                        or item.get("source_window") != [0, spec.source_child_count]):
                        raise ImportValidationError("source review ordinary current specification mismatch: " + row.key)
                    expected_slots = [{"token": f"⟦{slot.name}:{slot.number:02d}⟧", "source_pointer": slot.source_pointer}
                                      for slot in spec.slots]
                    if item.get("slot_sources", []) != expected_slots:
                        raise ImportValidationError("source review ordinary exact slot occurrence mismatch: " + row.key)
            except (ImportValidationError, KeyError, TypeError, ValueError) as exc:
                source_root_issues.append({"identity": list(identity), "error": str(exc)})
        if source_root_issues:
            report["source_root_issues"] = source_root_issues
            report["source_root_issue_count"] = len(source_root_issues)
            report["current_source_roots_proved"] = len(roots) - len(source_root_issues)
            raise ImportValidationError("source review current root proof refusals: "
                + json.dumps(source_root_issues, ensure_ascii=False, sort_keys=True))
        report["current_source_roots_proved"] = len(roots)
        content = audit_template_content(staging, source_documents=documents)
        content["candidate"] = expected_root
        _write_report(staging / "reports/source-review-content-audit.json", content)
        if content.get("status") != "pass":
            report["content_audit"] = content
            raise ImportValidationError("source review content/ownership/order audit failed")
        report.update(status="SOURCE_VALIDATED", content_audit=content)
    except Exception as exc:
        report["diagnostic"] = f"{type(exc).__name__}: {exc}"
        _write_report(staging / "reports/source-review-prepublish.json", report)
        raise ImportValidationError("source review pre-publish gate failed: " + str(exc)) from exc
    _write_report(staging / "reports/source-review-prepublish.json", report)
    return report


def regenerate_utf8_paratranz(
    complete_root: Path,
    template_root: Path,
    source_root: Path,
    structure_root: Path,
    output_dir: Path,
    *,
    registry_path: Path | None = None,
    expected_identities: object | Path | None = None,
    template_snapshot: object | Path | None = None,
    frozen_inventory: Mapping[str, object] | None = None,
    story_documents: Mapping[str, object] | None = None,
    prior_ownership: object | Path | None = None,
    prior_retired_archive: object | Path | None = None,
    prior_review_root: object | Path | None = None,
    prior_template_groups: object | Path | None = None,
    prior_review_index: object | Path | None = None,
    run_id: str | None = None,
    source_fingerprint: str | None = None,
    translation_fingerprint: str | None = None,
    legacy_fingerprint: str | None = None,
    command: str | None = None,
    produced_at: str | None = None,
    template_authority: bool = True,
    allow_unresolved_templates: bool = False,
    reconcile_legacy_review_drafts: bool = False,
    workers: int = DEFAULT_WORKERS,
) -> Utf8RegenerationResult:
    """Consolidate review exports and atomically publish a fresh candidate.

    ``structure_root`` supplies the currently known row shape/order.  Only a
    matching ``(route, key, original)`` can migrate a Chinese value into that
    shape.  The subsequent exporter is the sole source of template structure
    and slot order; the normal build's authoritative translation directory is
    never modified or read as an input.

    The normal entry treats this template snapshot as the current author's
    update and the complete tree as an exact-identity fallback by default.
    ``template_authority=False`` is the explicit legacy complete-first mode.
    Use that physical author snapshot as ``structure_root`` too; a derived
    root-only publication tree has already retired the independent author
    carriers and is not an interchangeable seed input.
    """

    authority_count = sum(
        value is not None
        for value in (registry_path, expected_identities, template_snapshot)
    )
    if authority_count > 1:
        raise ImportValidationError(
            "supply only one of registry_path, expected_identities, template_snapshot"
        )
    workers = _validated_workers(workers)
    if (prior_ownership is None) != (prior_retired_archive is None):
        raise ImportValidationError(
            "prior ownership and prior retired archive must be supplied together"
        )

    prior_review_root, prior_template_groups, prior_review_index_payload = (
        _validate_prior_review_inputs(
            prior_review_root,
            prior_template_groups,
            prior_review_index,
            output_dir=output_dir,
        )
    )

    def prior_path(value: object | Path | None) -> Path | None:
        return Path(value) if isinstance(value, (str, Path)) else None

    authority_paths = tuple(
        path
        for path in (
            registry_path,
            expected_identities,
            template_snapshot,
            prior_path(prior_ownership),
            prior_path(prior_retired_archive),
        )
        if isinstance(path, Path)
    )
    complete, template, source, structure, output = _ensure_inputs(
        complete_root,
        template_root,
        source_root,
        structure_root,
        output_dir,
        authority_paths,
    )
    provenance = _run_provenance(
        output=output,
        source=source,
        translation=complete,
        legacy=structure,
        run_id=run_id,
        source_fingerprint=source_fingerprint,
        translation_fingerprint=translation_fingerprint,
        legacy_fingerprint=legacy_fingerprint,
    )
    effective_command = (
        command.strip() if isinstance(command, str) and command.strip()
        else "python -m packages.template_lab merge-utf8"
    )
    effective_produced_at = (
        produced_at.strip() if isinstance(produced_at, str) and produced_at.strip()
        else datetime.now(timezone.utc).isoformat()
    )
    structure_snapshot, _ = _load_physical_structure(
        structure,
        route_order=_registry_route_order(registry_path),
        workers=workers,
    )
    # Capture the explicit author transport before reconciliation/discovery
    # replaces legacy source labels with generated current stage0 carriers.
    # A derived structure/merge seed is never an author donor. Keep the full
    # immutable row, including its source/slot context and approved stage.
    pristine_author_snapshot: TranslationSnapshot | None = None
    if template_authority:
        if structure == template:
            pristine_author_snapshot = structure_snapshot
        elif any(template.rglob("*.json")):
            pristine_author_snapshot, _ = _load_physical_structure(
                template, route_order=structure_snapshot.relative_paths, workers=workers,
            )
        else:
            # Complete-only fixtures/entries may have an empty template tree.
            # It is an empty author set, not authority for the derived seed.
            pristine_author_snapshot = TranslationSnapshot((), (), _snapshot_digest((), ()))
        # The structure loader has a legacy presentation digest. Author
        # provenance uses the standard canonical full-row snapshot digest;
        # keep the physical rows intact and canonicalize only the checksum.
        pristine_author_snapshot = replace(
            pristine_author_snapshot,
            canonical_sha256=_author_snapshot_digest(
                tuple(sorted(pristine_author_snapshot.rows, key=lambda row: row.exact_identity)),
                tuple(sorted(pristine_author_snapshot.relative_paths)),
            ),
        )
    discovery_story_documents = _load_discovery_story_documents(source, story_documents)
    admitted_author_snapshot = pristine_author_snapshot
    readonly_window_authors: list[TranslationRow] = []
    document_digest_cache = SourceDocumentDigestCache()
    prior_ownership, prior_retired_archive = _validate_prior_inputs(
        prior_ownership,
        prior_retired_archive,
        output_dir=output,
    )
    physical_structure_rows = structure_snapshot.rows
    draft_reconciliations: dict[tuple[str, str, str], dict[str, Any]] = {}

    def reconcile_rows(rows: Sequence[TranslationRow]) -> tuple[TranslationRow, ...]:
        from .migrations.review_draft_reconciliation import reconcile_review_root_drafts

        retained, records = reconcile_review_root_drafts(rows, source_documents=discovery_story_documents)
        for record in records:
            removed = record["removed"]
            identity = (removed["translation_file"], removed["key"], removed["original"])
            previous = draft_reconciliations.get(identity)
            if previous is not None and previous.get("removed_row") != record.get("removed_row"):
                record["removed_row_variants"] = [previous["removed_row"], record["removed_row"]]
                record["removed_row"] = previous["removed_row"]
            draft_reconciliations[identity] = record
        return retained

    if reconcile_legacy_review_drafts:
        retained_rows = reconcile_rows(structure_snapshot.rows)
        structure_snapshot = TranslationSnapshot(
            retained_rows, structure_snapshot.relative_paths,
            _snapshot_digest(retained_rows, structure_snapshot.relative_paths),
        )

    def reconcile_discoveries(snapshot: TranslationSnapshot,
                              discoveries: Sequence[TranslationRow]) -> tuple[TranslationSnapshot, tuple[TranslationRow, ...]]:
        combined = {row.exact_identity: row for row in snapshot.rows}
        combined.update((row.exact_identity, row) for row in discoveries)
        retained = reconcile_rows(tuple(combined.values()))
        canonical_identities = {
            (record["retained"]["translation_file"], record["retained"]["key"],
             record["retained"]["original"])
            for record in draft_reconciliations.values()
            if record["reason"] == "canonical-source-token-replacement"
        }
        for row in retained:
            if row.exact_identity in canonical_identities and row.translation:
                merged_rows[row.exact_identity] = {"key": row.key, "original": row.original,
                    "translation": row.translation, "stage": row.stage, "context": row.context}
        snapshot_keys = {row.identity for row in snapshot.rows}
        snapshot_rows = tuple(row for row in retained if row.identity in snapshot_keys)
        discovery_keys = {row.identity for row in discoveries}
        return TranslationSnapshot(snapshot_rows, snapshot.relative_paths,
            _snapshot_digest(snapshot_rows, snapshot.relative_paths)), tuple(
                row for row in retained if row.identity in discovery_keys)
    # Source-only BuildingBlock discovery is independent of the optional
    # branch-flush inventory.  In particular, a plain ``merge-utf8`` run must
    # still expose reviewed opaque roots such as ``your_particular_picture``.
    # Keep the explicitly supplied mapping authoritative; otherwise load the
    # current source documents when this checkout has the normal story layout.
    work_parent = output.parent
    staging = Path(tempfile.mkdtemp(prefix=f".{output.name}.staging-", dir=work_parent))
    source_pointer_roles: dict[str, Any] = {}
    source_review_dispositions: list[dict[str, object]] = []
    source_review_admission = {
        "schema": "sorcery-source-review-dispositions/v1",
        "disposition": "readonly-conflicts-not-template-owners",
        "ownership_migration_proved": False, "runtime_admission": False,
        "records": source_review_dispositions,
    }
    try:
        with tempfile.TemporaryDirectory(prefix="utf8-merge-work-", dir=work_parent) as work_name:
            work = Path(work_name)
            merged_dir = work / "merged"
            # Context sanitization is pure and order preserving; use the
            # bounded process pool during full regeneration to avoid spending
            # several minutes cleaning tens of thousands of independent rows.
            # All filesystem writes and ownership ordering remain serial.
            merge_options: dict[str, object] = {
                "output_dir": merged_dir,
                "parallel_context": True,
                "workers": workers,
            }
            if template_authority:
                merge_options["template_authority"] = True
            if registry_path is not None:
                merge_options["registry_path"] = registry_path
            elif expected_identities is not None:
                merge_options["expected_identities"] = (
                    _load_exact_authority(expected_identities)
                    if isinstance(expected_identities, Path)
                    else expected_identities
                )
            elif template_snapshot is not None:
                merge_options["template_snapshot"] = (
                    _load_exact_authority(template_snapshot)
                    if isinstance(template_snapshot, Path)
                    else template_snapshot
                )
            else:
                # The structure tree is the independent, physical 58464-row
                # snapshot used by this regeneration.  Pass its exact
                # identities to the merge so a complete ParaTranz snapshot
                # carrying a stale ``__ptpart-001-of-002`` basename can be
                # recognized in memory and emitted at its logical route.
                # Explicit registry/identity authorities above remain
                # authoritative when supplied by the caller.
                merge_options["template_snapshot"] = structure_snapshot
            merge = merge_utf8_translations(complete, template, **merge_options)
            fatal = [item for item in merge.conflicts if item.kind in _FATAL_MERGE_CONFLICTS]
            if fatal:
                raise ImportValidationError(
                    f"UTF-8 merge has {len(fatal)} fatal conflict(s); see merge report"
                )
            merged_rows = _rows_by_identity(merge, structure_snapshot.relative_paths)
            # Reconcile merged values against the exact physical occurrences
            # before the fixed-literal plan sees roots.  A transferred root
            # must also exist as a translated carrier in the merge view.
            if any(record["reason"] == "canonical-source-token-replacement"
                   for record in draft_reconciliations.values()):
                canonical_keys = {(record["retained"]["translation_file"], record["retained"]["key"])
                                  for record in draft_reconciliations.values()
                                  if record["reason"] == "canonical-source-token-replacement"}

                def with_merged_root_translation(row: TranslationRow) -> TranslationRow:
                    merged_row = merged_rows.get(row.exact_identity)
                    if row.identity not in canonical_keys or merged_row is None:
                        return row
                    translation = merged_row.get("translation")
                    if not isinstance(translation, str):
                        raise ImportValidationError(f"merged root translation is not a string: {row.key}")
                    if row.translation and not translation and merged_row.get("stage", 0) != 0:
                        raise ImportValidationError(f"canonical replacement conflicts with intentional empty translation: {row.key}")
                    if row.translation and translation and row.translation != translation:
                        raise ImportValidationError(f"canonical replacement has differing translated variants: {row.key}")
                    return replace(row, translation=translation or row.translation)

                reconciled_roots = reconcile_rows(tuple(
                    with_merged_root_translation(row)
                    for row in physical_structure_rows
                ))
                root_updates = {row.exact_identity: row for row in reconciled_roots
                                if row.identity in canonical_keys}
                structure_rows = tuple(root_updates.get(row.exact_identity, row)
                                       for row in structure_snapshot.rows)
                structure_snapshot = TranslationSnapshot(structure_rows,
                    structure_snapshot.relative_paths,
                    _snapshot_digest(structure_rows, structure_snapshot.relative_paths))
                for identity, row in root_updates.items():
                    merged_rows[identity] = {"key": row.key, "original": row.original,
                        "translation": row.translation, "stage": row.stage, "context": row.context}
            # Discover body roots once against the physical structure before
            # migration.  This records exact legacy ``.__template__`` claims
            # early enough for migration to omit the old row rather than
            # emitting it beside the newly named ``.__body_template__`` root.
            claimed_legacy_identities: set[tuple[str, str, str]] = set()
            legacy_replacements: dict[tuple[str, str, str], TranslationRow] = {}
            source_review_records = tuple(
                record for owner, document in (discovery_story_documents or {}).items()
                if owner in {"s1", "s2"} and isinstance(document, Mapping)
                and isinstance(document.get("stitches"), Mapping)
                for record in build_building_block_source_review_records(owner, document)
            )
            body_discovery = (
                _discover_regeneration_body(discovery_story_documents, source, frozen_inventory, source_review_records)
                if discovery_story_documents is not None else None
            )
            discovered_opaque_rows = _opaque_definition_rows(
                structure_snapshot,
                discovery_story_documents,
                claimed_legacy_identities=claimed_legacy_identities,
                legacy_replacements=legacy_replacements,
                canonical_body_keys=True,
                source_review_dispositions=source_review_dispositions,
                document_digest_cache=document_digest_cache,
                body_discovery=body_discovery,
                reconcile_legacy_review_drafts=reconcile_legacy_review_drafts,
            )
            # The exporter rebuilds owners from these SOURCE records too.
            # Keep rejected proposals in the raw ledger, outside that graph.
            unproved_review_scopes = {
                (scope[0], scope[1], tuple(scope[2]), scope[3])
                for disposition in source_review_dispositions
                if disposition.get("disposition") == "readonly-source-unproved"
                for scope in (disposition["source_scope"],)
            }
            body_candidate_graph = (
                body_discovery.candidate_graph(structure_snapshot.relative_paths, tuple(sorted(unproved_review_scopes)))
                if body_discovery is not None and set(body_discovery.documents) == {"s1", "s2"}
                else None
            )
            if discovery_story_documents is not None:
                # Remove rejected/stale aggregates before reconciliation and
                # fixed-literal ownership can consume their direct carriers.
                structure_snapshot = _exclude_stale_body_review_rows(
                    structure_snapshot, discovered_opaque_rows,
                    source_review_dispositions=source_review_dispositions)
                merged_review_rows = tuple(TranslationRow(route, key, original,
                    payload.get("translation", ""), payload.get("stage", 0), payload.get("context"))
                    for (route, key, original), payload in merged_rows.items()
                    if key.endswith((".__body_template__", ".__postpositive_template__")))
                _exclude_stale_body_review_rows(TranslationSnapshot(merged_review_rows,
                    structure_snapshot.relative_paths, "readonly-merged-input"), discovered_opaque_rows,
                    source_review_dispositions=source_review_dispositions, input_role="merged-input")
                if pristine_author_snapshot is not None:
                    admitted_author_snapshot = _exclude_stale_body_review_rows(pristine_author_snapshot, discovered_opaque_rows,
                        source_review_dispositions=source_review_dispositions, input_role="pristine-author",
                        readonly_window_authors=readonly_window_authors)
                    admitted_author_snapshot = replace(admitted_author_snapshot,
                        canonical_sha256=_author_snapshot_digest(
                            tuple(sorted(admitted_author_snapshot.rows, key=lambda row: row.exact_identity)),
                            tuple(sorted(admitted_author_snapshot.relative_paths))))
            if reconcile_legacy_review_drafts:
                structure_snapshot, discovered_opaque_rows = reconcile_discoveries(structure_snapshot, discovered_opaque_rows)
            ownership_plan_holder: dict[str, Any] = {}
            ordinary_source_pointers = _ordinary_source_pointers(
                structure_snapshot, source, audit_out=source_pointer_roles,
            )
            seeded_snapshot, missing = _migrate_into_structure(
                structure_snapshot,
                merged_rows,
                ordinary_source_pointers=ordinary_source_pointers,
                claimed_legacy_identities=claimed_legacy_identities,
                legacy_replacements=legacy_replacements,
                source_documents=discovery_story_documents,
                root_rows=(*structure_snapshot.rows, *discovered_opaque_rows),
                ownership_plan_out=ownership_plan_holder,
                prior_ownership=prior_ownership,
                prior_retired_archive=prior_retired_archive,
                document_digest_cache=document_digest_cache,
            )
            # The structure seed may contain the older 2,700+ body roots whose
            # context was only ``Slots:``.  Refresh those rows from their
            # deterministic synthetic identity before handing the seed to the
            # normal exporter; translation and stage remain untouched.
            refreshed_rows = tuple(
                refresh_body_row_context(row) for row in seeded_snapshot.rows
            )
            if refreshed_rows != seeded_snapshot.rows:
                seeded_snapshot = TranslationSnapshot(
                    refreshed_rows,
                    seeded_snapshot.relative_paths,
                    _snapshot_digest(refreshed_rows, seeded_snapshot.relative_paths),
                )
            # Discovery is source-only and deterministic for this run.  The
            # first pass already seeded translations and refreshed contexts;
            # rerunning the full candidate graph here doubled the expensive
            # body scan without changing identities.  Reuse that immutable
            # discovery result after migration.
            opaque_rows = discovered_opaque_rows
            if reconcile_legacy_review_drafts:
                seeded_snapshot, opaque_rows = reconcile_discoveries(seeded_snapshot, opaque_rows)
            if discovery_story_documents is not None:
                seeded_snapshot = _exclude_stale_body_review_rows(
                    seeded_snapshot,
                    opaque_rows,
                    source_review_dispositions=source_review_dispositions,
                    input_role="migrated-seed",
                )
            # Body roots already present in the physical structure are still
            # refreshed discoveries.  Overlay them before writing the seed so
            # the exporter cannot reintroduce their old ``Slots:``-only
            # context.  ``_opaque_definition_rows`` deliberately keeps the
            # existing translation/stage while replacing context with the
            # current source owner/pointer/window/execution path and slots.
            opaque_by_identity = {
                row.exact_identity: row for row in opaque_rows
            }
            seeded_rows = tuple(
                opaque_by_identity.get(row.exact_identity, row)
                for row in seeded_snapshot.rows
            )
            seeded_identities = {
                row.exact_identity for row in seeded_rows
            }
            new_opaque_rows = tuple(
                row
                for row in opaque_rows
                if row.exact_identity not in seeded_identities
            )
            if new_opaque_rows or seeded_rows != seeded_snapshot.rows:
                merged_seed_rows = (*seeded_rows, *new_opaque_rows)
                seeded_snapshot = TranslationSnapshot(
                    merged_seed_rows,
                    seeded_snapshot.relative_paths,
                    _snapshot_digest(
                        merged_seed_rows,
                        seeded_snapshot.relative_paths,
                    ),
                )
            review_only_entries = _review_only_entries_for_snapshot(
                seeded_snapshot, opaque_rows
            )
            seed_root = work / "seed"
            _write_snapshot(seed_root, seeded_snapshot)
            export_result = export_template_snapshot(
                seed_root,
                source,
                staging,
                frozen_inventory=frozen_inventory,
                story_documents=story_documents,
                review_only_entries=review_only_entries,
                translation_paths=structure_snapshot.relative_paths,
                write_output=True,
                allow_unresolved_templates=allow_unresolved_templates,
                source_author_snapshot=admitted_author_snapshot if template_authority else None,
                readonly_window_authors=readonly_window_authors if template_authority else (),
                prove_editorial_body_source_row=_prove_editorial_body_source_row,
                excluded_body_review_scopes=tuple(sorted(unproved_review_scopes)),
                document_digest_cache=document_digest_cache,
                body_discovery=body_discovery if body_candidate_graph is not None else None,
                body_candidate_graph=body_candidate_graph,
                reconcile_legacy_review_drafts=reconcile_legacy_review_drafts,
                workers=workers,
            )
            # The exporter closes a translation-only physical snapshot. Its
            # strict route allowlist must see no sidecar JSON, even a valid
            # audit. Materialize this report only after that snapshot closes;
            # the failure handler also retains it when any prior step fails.
            _write_report(staging / "reports/source-pointer-input-roles.json", source_pointer_roles)
            _write_report(staging / "reports/source-review-dispositions.json", source_review_admission)
            # Preserve the actual producer sequence before any final closure
            # failure. A diagnostic replay needs this same-result proof, not
            # an older candidate's sequence or one inferred from saved keys.
            _write_report(staging / "reports/body-physical-sequence.json", {
                "schema": "sorcery-exported-body-physical-sequence/v1",
                "phase": "post-export-before-final-physical-order-guard",
                "output_snapshot_sha256": export_result.output_snapshot.canonical_sha256,
                "source_author_snapshot_sha256": (
                    pristine_author_snapshot.canonical_sha256
                    if pristine_author_snapshot is not None else None
                ),
                "routes": {
                    route: {"physical_rows": list(sequence), "components": list(components)}
                    for route, (sequence, components) in (
                        getattr(export_result, "body_sequence_by_relative", None) or {}
                    ).items()
                },
            })
            output_snapshot = export_result.output_snapshot
            registry = _build_registry(
                output_snapshot,
                export_result,
                source,
                registry_path,
                frozen_inventory,
                story_documents,
                opaque_rows,
                review_story_documents=discovery_story_documents,
                source_author_snapshot=pristine_author_snapshot if template_authority else None,
                document_digest_cache=document_digest_cache,
            )
            registry = _provenance_payload(registry, provenance)
            registry_target = staging / "paratranz-registry.json"
            registry_target.write_text(
                json.dumps(registry, ensure_ascii=False, separators=(",", ":")) + "\n",
                encoding="utf-8",
                newline="\n",
            )
            reports = staging / "reports"
            reports.mkdir(parents=True, exist_ok=True)
            _write_report(reports / "review-draft-reconciliation.json", {
                "schema": "sorcery-review-draft-reconciliation/v1",
                "records": list(draft_reconciliations.values()),
            })
            # Upload splitting consumes these exact occurrence groups.
            _write_report(reports / "template-groups.json", _template_groups(export_result))
            merge_report = merge.report()
            merge_report["translation_authority"] = "template" if template_authority else "complete"
            input_roles = {
                "template": {
                    "root": str(template),
                    "fingerprint": _tree_fingerprint(template),
                    "role": "current-author" if template_authority else "template-shape",
                    "author_snapshot_canonical_sha256": (
                        pristine_author_snapshot.canonical_sha256
                        if pristine_author_snapshot is not None else None
                    ),
                },
                "complete": {
                    "root": str(complete),
                    "fingerprint": provenance["translation_fingerprint"],
                    "role": "exact-fallback" if template_authority else "translation-authority",
                },
                "structure": {
                    "root": str(structure),
                    "fingerprint": provenance["legacy_fingerprint"],
                    "role": "physical-author-carriers" if template_authority and structure == template else "physical-structure",
                },
            }
            merge_report["input_roles"] = input_roles
            merge_report["structure_rows_without_exact_merge"] = missing
            _write_report(reports / "merge.json", merge_report)
            migration_report, diff_report, coverage = _build_report_payloads(
                export_result,
                output_snapshot.rows,
                registry,
                workers=workers,
            )
            _write_report(reports / "migration.json", migration_report)
            _write_report(reports / "diff.json", diff_report)
            ownership_plan = ownership_plan_holder.get("plan")
            if ownership_plan is not None:
                write_fixed_literal_ownership_plan(
                    reports / "fixed-literal-ownership.json", ownership_plan
                )
            _write_report(reports / "retired-fixed-translations.json", {
                "schema": RETIRED_ARCHIVE_SCHEMA,
                "records": _merge_export_source_retirement_archive(
                    ownership_plan_holder.get("retired_fixed_translations", []),
                    export_result, output_snapshot,
                ),
            })
            _write_report(reports / "coverage.json", coverage)
            if not coverage.get("valid", False):
                raise ImportValidationError("regenerated ParaTranz coverage is invalid")
            manifest = {
                "schema": SCHEMA,
                "translation_paths": list(output_snapshot.relative_paths),
                "routes": len(output_snapshot.relative_paths),
                "rows": len(output_snapshot.rows),
                "merge_conflicts": len(merge.conflicts),
                "translation_authority": "template" if template_authority else "complete",
                "acceptance_role": "source-review",
                "input_roles": input_roles,
                "structure_rows_without_exact_merge": missing,
                "reports": [
                    "reports/merge.json",
                    "reports/migration.json",
                    "reports/diff.json",
                    "reports/coverage.json",
                    "reports/template-groups.json",
                    "reports/body-physical-sequence.json",
                    "reports/review-draft-reconciliation.json",
                    "reports/source-pointer-input-roles.json",
                    "reports/source-review-dispositions.json",
                    "reports/retired-fixed-translations.json",
                    "reports/review-index.json",
                    "reports/source-expected-occurrences.json",
                ],
                "registry": "paratranz-registry.json",
                **provenance,
                "fresh": True,
            }
            manifest["reports"].extend(["reports/source-review-prepublish.json", "reports/source-review-content-audit.json"])
            if ownership_plan is not None:
                manifest["reports"].append("reports/fixed-literal-ownership.json")
                # The incremental updater consumes the same occurrence-level
                # removal records emitted by the source-AST plan.  Never
                # flatten them to route/key/original triples: that loses the
                # pointer and would turn a report into a hand-written delete
                # allowlist.
                manifest["allowed_removed_active"] = list(
                    ownership_plan.manifest()["removal_plan"][
                        "allowed_removed_active"
                    ]
                )
            manifest_target = staging / "manifest.json"
            manifest_target.write_text(
                json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
                newline="\n",
            )
            _write_source_expected_occurrences(
                staging / "reports/source-expected-occurrences.json",
                output_snapshot,
                provenance,
            )
            _verify_export(
                staging,
                output_snapshot,
                ownership_plan=ownership_plan,
                workers=workers,
            )
            from .review_artifacts import project_review_artifacts

            review_projection = project_review_artifacts(
                staging, output_snapshot.relative_paths,
                prior_review_root=prior_review_root,
                prior_template_groups=prior_template_groups,
                index_payload=prior_review_index_payload,
                source_pointers={
                    identity: proof.source_pointer
                    for identity, proof in export_result.row_provenance.items()
                    if proof.source_pointer is not None
                },
                provenance_by_identity=export_result.row_provenance,
                source_documents=discovery_story_documents,
                source_qualified_primary=True,
                template_specs=getattr(export_result, "template_specs", ()),
            )
            if isinstance(review_projection, Mapping):
                manifest.update(raw_contract="source-qualified-raw/v1",
                                output_snapshot_sha256=review_projection.get("primary_canonical_sha256"),
                                physical_route_sha256=review_projection.get("primary_route_sha256"))
                manifest_target.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
            _stamp_export_provenance(
                staging,
                output,
                provenance=provenance,
            )
            _run_source_review_pre_publish_gate(staging, output, output_snapshot,
                source_root=source, story_documents=discovery_story_documents,
                provenance=provenance, command=effective_command, produced_at=effective_produced_at,
                document_digest_cache=document_digest_cache)
        # The output was checked while staged.  The destination was checked
        # absent before work started, so this is one directory rename and does
        # not overwrite an existing candidate.
        _rename_without_overwrite(staging, output)
    except BaseException as exc:
        try:
            if source_pointer_roles:
                _write_report(staging / "reports/source-pointer-input-roles.json", source_pointer_roles)
            _write_report(staging / "reports/source-review-dispositions.json", source_review_admission)
            diagnostic = _preserve_failed_regeneration(staging, output, exc)
            if isinstance(exc, ImportValidationError):
                exc.args = (str(exc) + f"; failed diagnostics: {diagnostic}",)
        except (OSError, ImportValidationError, ValueError):
            # Retention must not conceal the original fail-closed condition.
            pass
        shutil.rmtree(staging, ignore_errors=True)
        raise
    return Utf8RegenerationResult(
        output,
        len(output_snapshot.relative_paths),
        len(output_snapshot.rows),
        merge,
        output / "paratranz-registry.json",
        output / "manifest.json",
    )


__all__ = (
    "SCHEMA",
    "DEFAULT_WORKERS",
    "Utf8RegenerationResult",
    "regenerate_utf8_paratranz",
)
