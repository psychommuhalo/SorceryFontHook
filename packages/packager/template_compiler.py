"""Validate translated sentence templates and compile runtime operations."""

from __future__ import annotations

from .primitives import child_pointer
from .core import canonical_render_document_id

import hashlib
import json
import os
import re
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterable, Literal, Mapping, Sequence

from .core import (
    ImportValidationError,
    TranslationRow,
    TranslationSnapshot,
    effective_text_stage,
    _DELETE_WHITESPACE,
    _document_for,
    _is_synthetic_template_key,
    _read_source_document,
    resolve_pointer,
)
from .template_contracts import SCHEMA_V3, root_only_closure_report
from .structured_templates import indexed_template_relations
from .branch_flush import classify_branch_flush_window
from .render_inventory import (
    BRANCH_FLUSH_V1_CONTRACT_ID,
    CONCAT_V2_CONTRACT_ID,
)
from .preview_text import (
    PunctuationRules,
    apply_punctuation_rules,
    compose_runtime_fragments,
    diagnose_preview_text,
    load_punctuation_rules,
)
from .registry_v3 import registry_branch_flush_windows
from .review_only import validate_exact_identity, validate_review_only_count, validate_review_only_entry
from .structured_templates import (
    SlotSpec,
    TemplateSpec,
    discover_templates,
    template_spec_allows_publication,
)


MAX_SLOTS_PER_LAYOUT = 64
MAX_TEMPLATE_BYTES = 1024 * 1024
MAX_OPERATIONS_PER_LAYOUT = 256
MAX_LAYOUTS = 8192
MAX_DEPENDENCY_DEPTH = 16
MAX_OUTPUT_BYTES = 1024 * 1024
MAX_PREVIEW_SAMPLES = 64
MAX_PREVIEW_NODES = 4096
MAX_BRANCH_CAPTURES_PER_LAYOUT = 256
MAX_BRANCHES_PER_LAYOUT = 64
MAX_TAIL_DIVERTS_PER_BRANCH = 64
_TOKEN = re.compile(r"⟦[^⟦⟧]*⟧")
_HEX64 = re.compile(r"[0-9a-f]{64}\Z")
_DRAFT_TRIM_CHARS = "".join(_DELETE_WHITESPACE)


@dataclass(frozen=True)
class LayoutOperation:
    kind: str
    text: str | None = None
    slot: int | None = None

    def __post_init__(self) -> None:
        if self.kind == "literal":
            if not isinstance(self.text, str) or self.text == "" or self.slot is not None:
                raise ValueError("literal operation requires non-empty text only")
        elif self.kind == "slot":
            if self.text is not None or not isinstance(self.slot, int) or self.slot <= 0:
                raise ValueError("slot operation requires a positive slot only")
        else:
            raise ValueError(f"unknown layout operation kind: {self.kind!r}")


@dataclass(frozen=True)
class LayoutCapture:
    slot: int
    runtime_path: str


@dataclass(frozen=True)
class CompiledLayout:
    layout_id: str
    runtime_path: str
    # Optional source provenance; identity is the pointer/slot layout.
    source_fingerprint: str
    captures: tuple[LayoutCapture, ...]
    operations: tuple[LayoutOperation, ...]
    dependencies: tuple[str, ...]


@dataclass(frozen=True)
class TemplatePreview:
    layout_id: str
    representative: str
    empty: str
    samples: tuple[str, ...]


@dataclass(frozen=True)
class EmittedLayout:
    layout_id: str
    backend: Literal["concat-v2", "branch-flush-v1"]
    document_id: str
    source_pointer: str
    runtime_path: str
    window: tuple[int, int] | None
    source_fingerprint: str


@dataclass(frozen=True)
class EmittedLayoutManifest:
    layouts: tuple[EmittedLayout, ...]


@dataclass(frozen=True)
class EmissionReceipt:
    """In-memory evidence returned only after the atomic runtime write succeeds."""

    emitted_layouts: EmittedLayoutManifest


@dataclass(frozen=True)
class TemplateTranslationIssue:
    publication_group: str
    layout_id: str
    exact_identity: tuple[str, str, str]
    reason: str


@dataclass(frozen=True)
class TemplateCompilation:
    layouts: tuple[CompiledLayout, ...]
    previews: tuple[TemplatePreview, ...]
    publication_groups: tuple[str, ...]
    skipped_groups: tuple[str, ...]
    branch_layouts: tuple["CompiledBranchFlushLayout", ...] = ()
    runtime_schema_version: int = 3
    emitted_layouts: EmittedLayoutManifest = EmittedLayoutManifest(())
    preview_issues: tuple[TemplateTranslationIssue, ...] = ()


@dataclass(frozen=True)
class BranchLayoutCapture:
    capture_id: str
    kind: str
    expected_text: str
    expected_utf8_sha256: str
    slot: int | None = None


@dataclass(frozen=True)
class BranchLayoutOperation:
    kind: str
    text: str | None = None
    capture: str | None = None


@dataclass(frozen=True)
class LockedTailDivert:
    path: str
    destination: str


@dataclass(frozen=True)
class CompiledBranch:
    branch_id: str
    required_captures: tuple[str, ...]
    operations: tuple[BranchLayoutOperation, ...]
    tail_diverts: tuple[LockedTailDivert, ...]


@dataclass(frozen=True)
class CompiledBranchFlushLayout:
    layout_id: str
    parent_runtime_path: str
    window: tuple[int, int]
    # Optional source provenance; identity is the pointer/window/captures.
    source_fingerprint: str
    hook_contract_id: str
    captures: tuple[BranchLayoutCapture, ...]
    branches: tuple[CompiledBranch, ...]


@dataclass(frozen=True)
class InputStats:
    """Counts that keep input rows separate from resolved unique targets."""

    input_rows: int
    unique_targets: int
    shadowed_aliases: int
    files: int
    stage_counts: dict[int, int]


def build_input_stats(rows: Iterable[TranslationRow], manifest: Mapping[str, Any]) -> InputStats:
    """Summarize rows without using their English source text as an identity."""

    materialized = tuple(rows)
    stages: dict[int, int] = {}
    for row in materialized:
        stages[row.stage] = stages.get(row.stage, 0) + 1
    entries = manifest.get("entries", []) + manifest.get("fixed_templates", [])
    shadowed = manifest.get("shadowed", ())
    if not isinstance(entries, list) or not isinstance(shadowed, list):
        raise ValueError("manifest entries and shadowed must be arrays")
    shadowed_identities = _shadowed_identities(shadowed)
    return InputStats(
        input_rows=len(materialized),
        unique_targets=len(entries),
        shadowed_aliases=len(shadowed_identities),
        files=len({row.relative_path for row in materialized}),
        stage_counts={stage: stages[stage] for stage in sorted(stages)},
    )


_V2_COUNT_KEYS = (
    "legacy_leaf_rows",
    "legacy_active_leaf_targets",
    "template_owned_rows",
    "shadowed_aliases",
    "template_rows",
    "publication_groups",
    "v2_active_leaf_targets",
    "v2_active_targets",
    "physical_files",
)


def _classified_v2_counts(registry: Mapping[str, object]) -> dict[str, int]:
    arrays: dict[str, list[Any]] = {}
    for key in (
        "translation_paths",
        "entries",
        "template_owned",
        "shadowed",
        "shadowed_entries",
    ):
        value = registry.get(key)
        if key == "template_owned" and registry.get("schema") == SCHEMA_V3 and key not in registry:
            value = []
        if not isinstance(value, list):
            raise ValueError(f"registry v2 {key} must be an array")
        arrays[key] = value
    if len(arrays["shadowed"]) != len(arrays["shadowed_entries"]):
        raise ValueError("registry v2 shadowed classifications differ")
    template_entries: list[Mapping[str, Any]] = []
    for entry in arrays["entries"]:
        if not isinstance(entry, Mapping):
            raise ValueError("registry v2 entry must be an object")
        if entry.get("target_kind") == "concat-layout":
            group = entry.get("publication_group")
            if not isinstance(group, str) or not group:
                raise ValueError("registry v2 template has no publication group")
            template_entries.append(entry)
    active_leaf_rows = len(arrays["entries"]) - len(template_entries)
    publication_groups = {
        entry["publication_group"] for entry in template_entries
    }
    return {
        "legacy_leaf_rows": active_leaf_rows
        + len(arrays["template_owned"])
        + len(arrays["shadowed_entries"]),
        "legacy_active_leaf_targets": active_leaf_rows
        + len(arrays["template_owned"]),
        "template_owned_rows": len(arrays["template_owned"]),
        "shadowed_aliases": len(arrays["shadowed_entries"]),
        "template_rows": len(template_entries),
        "publication_groups": len(publication_groups),
        "v2_active_leaf_targets": active_leaf_rows,
        "v2_active_targets": len(arrays["entries"]),
        "physical_files": len(arrays["translation_paths"]),
    }


def _validated_review_only_rows(registry: Mapping[str, object]) -> int:
    review_entries = registry.get("review_only_entries", [])
    if not isinstance(review_entries, list):
        raise ValueError("registry review_only_entries must be an array")
    for entry in review_entries:
        if not isinstance(entry, Mapping):
            raise ValueError("review-only manifest entry must be an object")
        validate_review_only_entry(entry)
    return validate_review_only_count(registry, review_entries)


def _validated_v2_counts(registry: Mapping[str, object]) -> dict[str, int]:
    raw_counts = registry.get("counts")
    if not isinstance(raw_counts, Mapping):
        raise ValueError("registry v2 counts must be an object")
    if set(raw_counts) != set(_V2_COUNT_KEYS):
        raise ValueError("registry v2 counts have unexpected fields")
    counts: dict[str, int] = {}
    for key in _V2_COUNT_KEYS:
        value = raw_counts.get(key)
        if isinstance(value, bool) or not isinstance(value, int) or value < 0:
            raise ValueError(f"registry v2 count is invalid: {key}")
        counts[key] = value
    if counts["legacy_leaf_rows"] != (
        counts["v2_active_leaf_targets"]
        + counts["template_owned_rows"]
        + counts["shadowed_aliases"]
    ):
        raise ValueError("registry v2 leaf counts are not mutually exclusive")
    if counts["legacy_active_leaf_targets"] != (
        counts["legacy_leaf_rows"] - counts["shadowed_aliases"]
    ):
        raise ValueError("legacy active target baseline is inconsistent")
    if counts["v2_active_targets"] != (
        counts["v2_active_leaf_targets"] + counts["template_rows"]
    ):
        raise ValueError("registry v2 active target total is inconsistent")
    _validated_review_only_rows(registry)
    if counts != _classified_v2_counts(registry):
        raise ValueError("registry v2 counts differ from classified identities")
    return counts


def _validated_template_counts(registry: Mapping[str, object]) -> dict[str, int]:
    if registry.get("schema") != SCHEMA_V3:
        return _validated_v2_counts(registry)
    raw_counts = registry.get("counts")
    entries = registry.get("entries")
    if not isinstance(raw_counts, Mapping) or not isinstance(entries, list):
        raise ValueError("registry v3 branch metadata is invalid")
    branch_count = len(registry_branch_flush_windows(registry))
    expected_extra = {
        "branch_flush_template_rows",
        "branch_flush_windows",
        "branch_flush_excluded",
        "v3_active_targets",
    }
    legacy_keys = {"v2_active_leaf_targets", "v2_active_targets"}
    required_keys = (set(_V2_COUNT_KEYS) - legacy_keys) | expected_extra
    optional_keys = legacy_keys | {"review_only_rows"}
    if not required_keys <= raw_counts.keys() <= required_keys | optional_keys:
        raise ValueError("registry v3 counts have unexpected fields")
    counts: dict[str, int] = {}
    for key, value in raw_counts.items():
        if isinstance(value, bool) or not isinstance(value, int) or value < 0:
            raise ValueError(f"registry v3 count is invalid: {key}")
        counts[key] = value
    if (
        counts["branch_flush_template_rows"] != branch_count
        or counts["branch_flush_windows"] != branch_count
        or counts["v3_active_targets"] != len(entries)
        or counts["publication_groups"] < branch_count
    ):
        raise ValueError("registry v3 branch counts are inconsistent")
    counts["review_only_rows"] = _validated_review_only_rows(registry)
    base = dict(registry)
    base["entries"] = [
        entry
        for entry in entries
        if not isinstance(entry, Mapping) or entry.get("target_kind") != "branch-flush-layout"
    ]
    if len(entries) - len(base["entries"]) != branch_count:
        raise ValueError("registry v3 branch counts are inconsistent")
    actual_counts = _classified_v2_counts(base)
    actual_counts["publication_groups"] += branch_count
    for key, actual in actual_counts.items():
        if key in counts and counts[key] != actual:
            raise ValueError("registry v3 counts differ from classified identities")
        counts[key] = actual
    return counts


def build_template_report(
    registry: Mapping[str, object], compilation: TemplateCompilation
) -> dict[str, Any]:
    """Report legacy baselines and versioned template classifications."""

    counts = _validated_template_counts(registry)
    punctuation_rules = load_punctuation_rules()

    previews = [
        {
            "layout_id": preview.layout_id,
            "representative": preview.representative,
            "empty": preview.empty,
            "samples": list(preview.samples),
            "diagnostics": {
                "representative": diagnose_preview_text(
                    preview.representative, punctuation_rules
                ),
                "empty": diagnose_preview_text(preview.empty, punctuation_rules),
                "samples": [
                    diagnose_preview_text(sample, punctuation_rules)
                    for sample in preview.samples
                ],
            },
        }
        for preview in sorted(compilation.previews, key=lambda item: item.layout_id)
    ]
    return {
        "schema": (
            "sorcery-localization-template-report/v3"
            if compilation.runtime_schema_version == 3
            else "sorcery-localization-template-report/v2"
        ),
        **counts,
        "compiled_template_rows": len(compilation.layouts) + len(compilation.branch_layouts),
        "published_publication_groups": len(compilation.publication_groups),
        "skipped_publication_groups": len(compilation.skipped_groups),
        "published_group_ids": list(compilation.publication_groups),
        "skipped_group_ids": list(compilation.skipped_groups),
        "preview_issues": [
            {
                "publication_group": issue.publication_group,
                "layout_id": issue.layout_id,
                "relative_path": issue.exact_identity[0],
                "key": issue.exact_identity[1],
                "original": issue.exact_identity[2],
                "reason": issue.reason,
            }
            for issue in sorted(compilation.preview_issues, key=lambda item: item.exact_identity)
        ],
        "previews": previews,
    }


def build_migration_report(export_result: Any) -> dict[str, Any]:
    """Serialize a template export's migration audit with stable ordering."""

    removed_literals = tuple(getattr(export_result, "removed_legacy_literals", ()))
    migrations = sorted(
        export_result.migrations,
        key=lambda item: (
            item.kind,
            item.relative_path,
            item.key,
            item.original,
            item.detail,
        ),
    )
    report: dict[str, Any] = {
        "schema": "sorcery-localization-migration-report/v1",
        "input_canonical_sha256": export_result.input_snapshot.canonical_sha256,
        "output_canonical_sha256": export_result.output_snapshot.canonical_sha256,
        "legacy_leaf_rows": export_result.legacy_leaf_rows,
        "output_legacy_leaf_rows": sum(not _is_synthetic_template_key(row.key) for row in export_result.output_snapshot.rows),
        "removed_legacy_literal_rows": len(removed_literals),
        "template_rows": len(export_result.template_specs),
        "branch_flush_rows": len(export_result.branch_flush_rows),
        "physical_files": export_result.physical_files,
        "migration_counts": {
            kind: export_result.migration_counts[kind]
            for kind in sorted(export_result.migration_counts)
        },
        "migrations": [
            {
                "kind": item.kind,
                "relative_path": item.relative_path,
                "key": item.key,
                "original": item.original,
                "detail": item.detail,
            }
            for item in migrations
        ],
        "removed_legacy_literals": [
            {
                "relative_path": item.relative_path,
                "key": item.key,
                "original": item.original,
                "translation": item.translation,
                "stage": item.stage,
                "absorbed_template_identity": {
                    "relative_path": item.template_relative_path,
                    "key": item.template_key,
                    "original": item.template_original,
                },
                "absorbed_template_translation": item.template_translation,
                "absorbed_template_stage": item.template_stage,
                "evidence": item.evidence,
            }
            for item in sorted(
                removed_literals,
                key=lambda item: (item.relative_path, item.key, item.original),
            )
        ],
    }
    ownership = getattr(export_result, "fixed_literal_ownership", None)
    if ownership is not None:
        # ``preserved`` and ``ambiguous`` claims are lossless but unresolved;
        # expose that state explicitly so a report cannot imply that every
        # template reached root-only closure merely because no row was lost.
        report["fixed_literal_ownership"] = {
            "schema": "sorcery-fixed-literal-ownership/v1",
            "root_only_closure": root_only_closure_report(ownership),
            "counts": dict(getattr(ownership, "counts", {})),
        }
    return report


Identity = tuple[str, str, str]
KeyIdentity = tuple[str, str]


def _identity_label(identity: Identity) -> str:
    return f"{identity[0]}::{identity[1]}::{identity[2]}"


def _identity_record(identity: Identity) -> dict[str, str]:
    return {
        "relative_path": identity[0],
        "key": identity[1],
        "original": identity[2],
    }


def _coverage_entry_identity(entry: Any) -> Identity:
    if not isinstance(entry, Mapping):
        raise ValueError("manifest entry must be an object")
    try:
        return validate_exact_identity(entry)
    except ValueError as exc:
        raise ValueError(f"manifest entry has no exact translation identity: {exc}") from exc


def _shadowed_identity(value: Any) -> KeyIdentity:
    if isinstance(value, Mapping):
        relative_path = value.get("translation_file", value.get("relative_path"))
        key = value.get("key")
        if isinstance(relative_path, str) and isinstance(key, str):
            return relative_path, key
    if isinstance(value, str):
        relative_path, separator, key = value.rpartition("::")
        if separator and relative_path:
            return relative_path, key
    raise ValueError("manifest shadowed identity is not exact")


def _shadowed_identities(values: Iterable[Any]) -> tuple[KeyIdentity, ...]:
    identities: list[KeyIdentity] = []
    seen: set[KeyIdentity] = set()
    for value in values:
        identity = _shadowed_identity(value)
        if identity in seen:
            raise ValueError(f"duplicate shadowed identity: {identity[0]}::{identity[1]}")
        seen.add(identity)
        identities.append(identity)
    return tuple(identities)


def _manifest_identities(
    manifest: Mapping[str, Any],
) -> tuple[
    dict[Identity, Mapping[str, Any]],
    dict[Identity, Mapping[str, Any]],
    dict[Identity, Mapping[str, Any]],
]:
    entries = manifest.get("entries", []) + manifest.get("fixed_templates", [])
    template_owned = manifest.get("template_owned", [])
    shadowed = manifest.get("shadowed", ())
    shadowed_entries = manifest.get("shadowed_entries", [])
    review_only_entries = manifest.get("review_only_entries", [])
    if (
        not isinstance(entries, list)
        or not isinstance(template_owned, list)
        or not isinstance(shadowed, list)
        or not isinstance(shadowed_entries, list)
        or not isinstance(review_only_entries, list)
    ):
        raise ValueError(
            "manifest identity classifications must be arrays"
        )
    registry: dict[Identity, Mapping[str, Any]] = {}
    for entry in entries:
        identity = _coverage_entry_identity(entry)
        if identity in registry:
            raise ValueError(f"duplicate manifest identity: {_identity_label(identity)}")
        registry[identity] = entry
    owned_registry: dict[Identity, Mapping[str, Any]] = {}
    for entry in template_owned:
        identity = _coverage_entry_identity(entry)
        if identity in owned_registry:
            raise ValueError(
                f"duplicate template-owned manifest identity: {_identity_label(identity)}"
            )
        if identity in registry:
            raise ValueError(
                f"template-owned identity is also a target: {_identity_label(identity)}"
            )
        owned_registry[identity] = entry
    for entry in review_only_entries:
        if not isinstance(entry, Mapping):
            raise ValueError("review-only manifest entry must be an object")
        validate_review_only_entry(entry)
        identity = _coverage_entry_identity(entry)
        if identity in owned_registry or identity in registry:
            raise ValueError(
                f"duplicate review-only manifest identity: {_identity_label(identity)}"
            )
        owned_registry[identity] = entry
    aliases = set(_shadowed_identities(shadowed))
    alias_registry: dict[Identity, Mapping[str, Any]] = {}
    for entry in shadowed_entries:
        identity = _coverage_entry_identity(entry)
        if identity in alias_registry:
            raise ValueError(f"duplicate shadowed manifest identity: {_identity_label(identity)}")
        alias_registry[identity] = entry
    if aliases and not shadowed_entries:
        raise ValueError("shadowed entries are required to validate alias sentinels")
    alias_keys = {(identity[0], identity[1]) for identity in alias_registry}
    if aliases != alias_keys:
        raise ValueError("shadowed entries do not match shadowed identities")
    overlap = set(registry) & set(alias_registry)
    if overlap:
        identity = min(overlap)
        raise ValueError(f"shadowed identity is also a target: {_identity_label(identity)}")
    owned_overlap = set(owned_registry) & set(alias_registry)
    if owned_overlap:
        identity = min(owned_overlap)
        raise ValueError(
            f"shadowed identity is also template-owned: {_identity_label(identity)}"
        )
    return registry, owned_registry, alias_registry


def _sentinel_mismatch(row: TranslationRow, entry: Mapping[str, Any]) -> tuple[bool, bool, str]:
    sentinel = entry.get("original_sentinel")
    if not isinstance(sentinel, Mapping) or sentinel.get("type") != "string":
        raise ValueError(f"manifest entry has no string original sentinel: {row.relative_path}::{row.key}")
    value = sentinel.get("value")
    digest = sentinel.get("utf8_sha256")
    if not isinstance(value, str) or not isinstance(digest, str):
        raise ValueError(f"manifest entry has invalid original sentinel: {row.relative_path}::{row.key}")
    expected_digest = hashlib.sha256(value.encode("utf-8")).hexdigest()
    return row.original != value, digest != expected_digest, value


def build_coverage_report(rows: Iterable[TranslationRow], manifest: Mapping[str, Any]) -> dict[str, Any]:
    """Report coverage keyed by the exact route/key/source triple.

    Source drift is retained as a separate diagnostic when a unique legacy
    route/key candidate makes the mismatch unambiguous; it never participates
    in identity resolution or duplicate detection.
    """

    materialized = tuple(rows)
    stats = build_input_stats(materialized, manifest)
    registry, owned_registry, alias_registry = _manifest_identities(manifest)
    row_index: dict[Identity, list[TranslationRow]] = {}
    for row in materialized:
        row_index.setdefault(row.exact_identity, []).append(row)
    row_identities = set(row_index)
    sentinels = {**registry, **owned_registry, **alias_registry}
    known = set(registry) | set(owned_registry) | set(alias_registry)
    duplicate = sorted(identity for identity, matches in row_index.items() if len(matches) > 1)
    missing = sorted(known - row_identities)
    unsupported = sorted(row_identities - known)
    covered = sorted(row_identities & known)
    source_mismatches: list[dict[str, str]] = []
    sentinel_hash_mismatches: list[dict[str, str]] = []
    for identity in sorted(row_identities & set(sentinels)):
        entry = sentinels[identity]
        for row in row_index[identity]:
            mismatch, hash_mismatch, sentinel = _sentinel_mismatch(row, entry)
            if mismatch:
                source_mismatches.append(
                    {"relative_path": row.relative_path, "key": row.key, "original": row.original, "sentinel": sentinel}
                )
            if hash_mismatch:
                sentinel_hash_mismatches.append(
                    {"relative_path": row.relative_path, "key": row.key, "sentinel": sentinel}
                )
    # Keep the useful source-drift diagnostic when a row's key still exists in
    # the manifest, without allowing the legacy path+key pair to collapse
    # exact identities in coverage or duplicate detection.
    expected_by_key: dict[KeyIdentity, list[tuple[Identity, Mapping[str, Any]]]] = {}
    for identity, entry in sentinels.items():
        expected_by_key.setdefault((identity[0], identity[1]), []).append((identity, entry))
    for row in materialized:
        if row.exact_identity in sentinels:
            continue
        candidates = expected_by_key.get((row.relative_path, row.key), ())
        if len(candidates) != 1:
            continue
        expected_identity, _ = candidates[0]
        expected = expected_identity[2]
        if row.original != expected:
            source_mismatches.append(
                {
                    "relative_path": row.relative_path,
                    "key": row.key,
                    "original": row.original,
                    "sentinel": expected,
                }
            )
    report = {
        "schema": "sorcery-localization-coverage-report/v1",
        "input_rows": stats.input_rows,
        "unique_targets": stats.unique_targets,
        "shadowed_aliases": stats.shadowed_aliases,
        "files": stats.files,
        "stage_distribution": [
            {"stage": stage, "rows": count} for stage, count in stats.stage_counts.items()
        ],
        "covered_identities": [_identity_record(identity) for identity in covered],
        "missing_identities": [_identity_record(identity) for identity in missing],
        "duplicate_identities": [_identity_record(identity) for identity in duplicate],
        "unsupported_identities": [_identity_record(identity) for identity in unsupported],
        "source_mismatches": source_mismatches,
        "sentinel_hash_mismatches": sentinel_hash_mismatches,
    }
    if manifest.get("schema") in (
        "sorcery-localization-import-manifest/v2",
        "sorcery-localization-import-manifest/v3",
    ):
        counts = _validated_template_counts(manifest)
        report.update(
            {
                **counts,
                "total_input_rows": counts["legacy_leaf_rows"]
                + counts["template_rows"]
                + counts.get("branch_flush_template_rows", 0)
                + counts.get("review_only_rows", 0)
                + len(manifest.get('fixed_templates', [])),
                "fixed_template_rows": len(manifest.get('fixed_templates', [])),
            }
        )
    report["valid"] = not any(
        report[name]
        for name in (
            "missing_identities",
            "duplicate_identities",
            "unsupported_identities",
            "source_mismatches",
            "sentinel_hash_mismatches",
        )
    )
    return report


def _rows_by_identity(rows: Iterable[TranslationRow], label: str) -> dict[Identity, TranslationRow]:
    indexed: dict[Identity, TranslationRow] = {}
    for row in rows:
        identity = row.exact_identity
        if identity in indexed:
            raise ValueError(f"duplicate {label} identity: {_identity_label(identity)}")
        indexed[identity] = row
    return indexed


def build_translation_diff(
    before_rows: Iterable[TranslationRow],
    after_rows: Iterable[TranslationRow],
    manifest: Mapping[str, Any] | None = None,
) -> dict[str, Any]:
    """Describe exact identity changes between two ParaTranz snapshots.

    The exact triple (route, key, original) is the row identity.  Therefore a
    changed source produces one removed and one added identity, while two rows
    sharing a key remain independent when their source sentinels differ.
    """

    before = _rows_by_identity(before_rows, "before")
    after = _rows_by_identity(after_rows, "after")
    before_ids = set(before)
    after_ids = set(after)
    shared = sorted(before_ids & after_ids)
    approved: list[dict[str, str]] = []
    withdrawn: list[dict[str, str]] = []
    cleared: list[dict[str, str]] = []
    modified: list[dict[str, str]] = []
    unchanged: list[dict[str, str]] = []
    for identity in shared:
        old, new = before[identity], after[identity]
        old_published = old.stage > 0
        new_published = new.stage > 0
        if new_published and new.translation == "" and (not old_published or old.translation != ""):
            cleared.append(_identity_record(identity))
        elif not old_published and new_published:
            approved.append(_identity_record(identity))
        elif old_published and not new_published:
            withdrawn.append(_identity_record(identity))
        elif old_published and new_published and old.translation != new.translation:
            modified.append({**_identity_record(identity), "before": old.translation, "after": new.translation})
        else:
            unchanged.append(_identity_record(identity))
    report: dict[str, Any] = {
        "schema": "sorcery-localization-translation-diff/v1",
        "before_rows": len(before),
        "after_rows": len(after),
        "approved": approved,
        "withdrawn": withdrawn,
        "cleared": cleared,
        "modified": modified,
        "unchanged": unchanged,
        "added_identities": [_identity_record(identity) for identity in sorted(after_ids - before_ids)],
        "removed_identities": [_identity_record(identity) for identity in sorted(before_ids - after_ids)],
    }
    if manifest is not None:
        report["before_coverage"] = build_coverage_report(before.values(), manifest)
        report["after_coverage"] = build_coverage_report(after.values(), manifest)
    return report


class _InvalidTemplateText(ValueError):
    """An error in editable text that preview can isolate to its group."""


def parse_template_operations(
    text: str, slots: Sequence[SlotSpec]
) -> tuple[LayoutOperation, ...]:
    """Parse one translated template, requiring every declared token exactly once."""

    if not isinstance(text, str):
        raise ValueError("template text must be a string")
    if len(text.encode("utf-8")) > MAX_TEMPLATE_BYTES:
        raise _InvalidTemplateText("template text exceeds the output limit")
    if len(slots) > MAX_SLOTS_PER_LAYOUT:
        raise ValueError("template slot count exceeds the output limit")

    expected: dict[str, int] = {}
    numbers: set[int] = set()
    for slot in slots:
        if slot.number <= 0 or slot.number in numbers:
            raise ValueError("template slot numbers must be unique and positive")
        token = f"⟦{slot.name}:{slot.number:02d}⟧"
        if token in expected or "⟦" in slot.name or "⟧" in slot.name:
            raise ValueError("template token declarations are not unique")
        numbers.add(slot.number)
        expected[token] = slot.number

    operations: list[LayoutOperation] = []
    seen: set[str] = set()
    offset = 0
    for match in _TOKEN.finditer(text):
        literal = text[offset : match.start()]
        if "⟦" in literal or "⟧" in literal:
            raise _InvalidTemplateText("reserved template delimiter outside a token")
        if literal:
            operations.append(LayoutOperation(kind="literal", text=literal))
        token = match.group(0)
        if token not in expected:
            raise _InvalidTemplateText(f"unknown template token: {token}")
        if token in seen:
            raise _InvalidTemplateText(f"duplicate template token: {token}")
        seen.add(token)
        operations.append(LayoutOperation(kind="slot", slot=expected[token]))
        offset = match.end()

    literal = text[offset:]
    if "⟦" in literal or "⟧" in literal:
        raise _InvalidTemplateText("reserved template delimiter outside a token")
    if literal:
        operations.append(LayoutOperation(kind="literal", text=literal))
    missing = sorted(set(expected) - seen)
    if missing:
        raise _InvalidTemplateText(f"missing template token: {missing[0]}")
    if len(operations) > MAX_OPERATIONS_PER_LAYOUT:
        raise _InvalidTemplateText("template operation count exceeds the output limit")
    return tuple(operations)


def _require_list(value: object, label: str) -> list[Any]:
    if not isinstance(value, list):
        raise ImportValidationError(f"registry {label} must be an array")
    return value


def _sentinel(entry: Mapping[str, Any]) -> str:
    raw = entry.get("original_sentinel")
    if not isinstance(raw, Mapping) or raw.get("type") != "string":
        raise ImportValidationError("registry entry has no string original sentinel")
    value = raw.get("value")
    digest = raw.get("utf8_sha256")
    if not isinstance(value, str) or not isinstance(digest, str):
        raise ImportValidationError("registry entry has an invalid original sentinel")
    if hashlib.sha256(value.encode("utf-8")).hexdigest() != digest:
        raise ImportValidationError("registry original sentinel digest mismatch")
    return value


def _entry_identity(entry: Mapping[str, Any]) -> tuple[str, str, str]:
    relative = entry.get("translation_file")
    key = entry.get("key")
    if not isinstance(relative, str) or not isinstance(key, str):
        raise ImportValidationError("registry entry has an invalid translation identity")
    return relative, key, _sentinel(entry)


def _backend_evidence(entry: Mapping[str, Any], backend: str) -> Mapping[str, str]:
    """Validate the explicit runtime-contract witness attached to a registry row."""
    raw = entry.get("backend_evidence")
    if (
        not isinstance(raw, Mapping)
        or set(raw) != {"backend", "contract_id", "status", "reason"}
        or raw.get("backend") != backend
        or raw.get("contract_id") != (
            BRANCH_FLUSH_V1_CONTRACT_ID
            if backend == "branch-flush-v1"
            else CONCAT_V2_CONTRACT_ID
        )
        or raw.get("status") not in {"supported", "probe-required"}
        or not all(isinstance(raw.get(key), str) and raw[key] for key in raw)
    ):
        raise ImportValidationError("registry layout has invalid backend evidence")
    return raw  # type: ignore[return-value]


def _compose(
    operations: Sequence[LayoutOperation],
    captures: Mapping[int, str],
    rules: PunctuationRules,
) -> str:
    return " ".join(_compose_parts(operations, captures, rules))


def _compose_parts(
    operations: Sequence[LayoutOperation], captures: Mapping[int, str | tuple[str, ...]], rules: PunctuationRules,
) -> tuple[str, ...]:
    """Keep authored single spaces between runs, outside punctuation and glue cleanup."""
    runs: list[str] = []
    parts: list[str] = []
    size = 0
    for operation in operations:
        part = operation.text if operation.kind == "literal" else captures[operation.slot]
        assert part is not None
        chunks = (part,) if isinstance(part, str) else part
        size += sum(len(chunk.encode("utf-8")) for chunk in chunks) + len(chunks) - 1
        if size > MAX_OUTPUT_BYTES:
            raise ImportValidationError("compiled preview exceeds the output limit")
        parts.append(chunks[0])
        if len(chunks) > 1:
            runs.append(compose_runtime_fragments(parts, rules))
            runs.extend(chunks[1:-1])
            parts = [chunks[-1]]
    runs.append(compose_runtime_fragments(parts, rules))
    return tuple(runs)


def _validate_dependency_depth(layouts: Mapping[str, CompiledLayout]) -> None:
    visiting: set[str] = set()
    depths: dict[str, int] = {}
    for root in layouts:
        if root in depths:
            continue
        stack: list[tuple[str, int]] = [(root, 0)]
        visiting.add(root)
        while stack:
            layout_id, dependency_index = stack[-1]
            dependencies = layouts[layout_id].dependencies
            if dependency_index < len(dependencies):
                dependency = dependencies[dependency_index]
                stack[-1] = layout_id, dependency_index + 1
                if dependency not in layouts:
                    raise ImportValidationError(
                        f"missing template dependency: {dependency}"
                    )
                if dependency in visiting:
                    raise ImportValidationError("template dependency cycle")
                if dependency in depths:
                    continue
                if len(stack) >= MAX_DEPENDENCY_DEPTH:
                    raise ImportValidationError(
                        "template dependency depth exceeds the output limit"
                    )
                visiting.add(dependency)
                stack.append((dependency, 0))
                continue
            depth = 1 + max((depths[item] for item in dependencies), default=0)
            if depth > MAX_DEPENDENCY_DEPTH:
                raise ImportValidationError(
                    "template dependency depth exceeds the output limit"
                )
            depths[layout_id] = depth
            visiting.remove(layout_id)
            stack.pop()


def _branch_template_slots(entry: Mapping[str, Any]) -> tuple[SlotSpec, ...]:
    original = _sentinel(entry)
    captures = _require_list(entry.get("captures"), "branch capture map")
    slot_numbers = {
        capture.get("slot")
        for capture in captures
        if isinstance(capture, Mapping) and capture.get("kind") == "slot"
    }
    slots: list[SlotSpec] = []
    for match in _TOKEN.finditer(original):
        token = match.group(0)
        parsed = re.fullmatch(r"⟦(.+):([0-9]{2})⟧", token)
        if parsed is None:
            raise ImportValidationError(f"invalid branch template token: {token}")
        number = int(parsed.group(2))
        if number not in slot_numbers:
            raise ImportValidationError(f"branch template token has no capture: {token}")
        slots.append(SlotSpec(number, parsed.group(1), "", "", "literal", False, ""))
    if {slot.number for slot in slots} != slot_numbers or len(slots) != len(slot_numbers):
        raise ImportValidationError("branch template capture tokens differ from sentinel")
    return tuple(slots)


def _validate_branch_capture_slot_order(entry: Mapping[str, Any]) -> None:
    """Require branch slot captures to use canonical order."""

    expected_slot = 1
    for capture in _require_list(entry.get("captures"), "branch capture map"):
        if not isinstance(capture, Mapping) or capture.get("kind") != "slot":
            continue
        slot = capture.get("slot")
        if (
            isinstance(slot, bool)
            or not isinstance(slot, int)
            or slot != expected_slot
        ):
            raise ImportValidationError("branch-flush slot capture order is not canonical")
        expected_slot += 1


def _compile_branch_flush_layout(
    entry: Mapping[str, Any],
    rows: Mapping[tuple[str, str, str], TranslationRow],
    leaf_entries: Mapping[tuple[str, str], Mapping[str, Any]],
    parsed_operations: tuple[LayoutOperation, ...],
    *,
    preview_templates: bool,
    diagnostic_fingerprint: str | None = None,
) -> CompiledBranchFlushLayout:
    if entry.get("backend") != "branch-flush-v1":
        raise ImportValidationError("invalid branch-flush backend")
    layout_id = entry.get("layout_id")
    parent = entry.get("parent_runtime_path")
    span = entry.get("window")
    # The source fingerprint is provenance/telemetry, not the source identity.
    # Keep accepting old records which carry it, but do not make a missing or
    # stale diagnostic field prevent a translation update.  When the current
    # source is available the caller supplies its freshly discovered value so
    # the native runtime schema retains the legacy ABI field.
    raw_fingerprint = entry.get("source_fingerprint")
    fingerprint = diagnostic_fingerprint
    if not isinstance(fingerprint, str):
        fingerprint = raw_fingerprint if isinstance(raw_fingerprint, str) else ""
    contract = entry.get("hook_contract_id")
    if (
        not isinstance(layout_id, str)
        or not layout_id
        or not isinstance(parent, str)
        or not parent
        or not isinstance(span, list)
        or len(span) != 2
        or not all(isinstance(value, int) and not isinstance(value, bool) for value in span)
        or span[0] < 0
        or span[1] <= span[0]
        or not isinstance(contract, str)
        or not contract
    ):
        raise ImportValidationError(f"invalid branch-flush runtime identity: {layout_id}")

    captures_raw = _require_list(entry.get("captures"), "branch capture map")
    if not captures_raw or len(captures_raw) > MAX_BRANCH_CAPTURES_PER_LAYOUT:
        raise ImportValidationError("branch capture count exceeds the output limit")
    captures: list[BranchLayoutCapture] = []
    capture_by_path: dict[str, BranchLayoutCapture] = {}
    path_by_slot: dict[int, str] = {}
    document = entry.get("document")
    if not isinstance(document, str):
        raise ImportValidationError("branch-flush document is invalid")
    for raw_capture in captures_raw:
        if (
            not isinstance(raw_capture, Mapping)
            or raw_capture.get("occurrences") != 1
            or not isinstance(raw_capture.get("path"), str)
        ):
            raise ImportValidationError("invalid branch-flush capture")
        path = raw_capture["path"]
        kind = raw_capture.get("kind")
        slot: int | None = None
        if kind == "slot":
            slot = raw_capture.get("slot")
            if isinstance(slot, bool) or not isinstance(slot, int) or slot <= 0:
                raise ImportValidationError("invalid branch-flush slot capture")
            leaf = leaf_entries.get((document, path))
            if leaf is None:
                raise ImportValidationError(f"branch-flush leaf registry entry is missing: {path}")
            translated = rows.get(_entry_identity(leaf))
            if translated is None:
                raise ImportValidationError(f"branch-flush leaf translation is missing: {path}")
            expected = (
                translated.translation if _uses_translation(translated, preview_templates)
                else translated.original
            )
            if slot in path_by_slot:
                raise ImportValidationError("duplicate branch-flush slot")
            path_by_slot[slot] = path
        elif kind == "literal":
            expected = raw_capture.get("value")
            if not isinstance(expected, str):
                raise ImportValidationError("invalid branch-flush literal capture")
        else:
            raise ImportValidationError("invalid branch-flush capture kind")
        if not path or len(expected.encode("utf-8")) > MAX_OUTPUT_BYTES:
            raise ImportValidationError("branch-flush capture exceeds the output limit")
        capture = BranchLayoutCapture(
            path,
            kind,
            expected,
            hashlib.sha256(expected.encode("utf-8")).hexdigest(),
            slot,
        )
        if path in capture_by_path:
            raise ImportValidationError("duplicate branch-flush capture path")
        capture_by_path[path] = capture
        captures.append(capture)

    branches_raw = _require_list(entry.get("branch_captures"), "branch captures")
    if not branches_raw or len(branches_raw) > MAX_BRANCHES_PER_LAYOUT:
        raise ImportValidationError("branch count exceeds the output limit")
    branches: list[CompiledBranch] = []
    for raw_branch in branches_raw:
        if not isinstance(raw_branch, Mapping) or not isinstance(raw_branch.get("branch"), str):
            raise ImportValidationError("invalid branch-flush branch")
        required_raw = _require_list(raw_branch.get("captures"), "branch required captures")
        if not required_raw or len(required_raw) > MAX_BRANCH_CAPTURES_PER_LAYOUT:
            raise ImportValidationError("branch required captures exceed the output limit")
        required: list[str] = []
        for raw_capture in required_raw:
            if (
                not isinstance(raw_capture, Mapping)
                or raw_capture.get("occurrences") != 1
                or not isinstance(raw_capture.get("path"), str)
            ):
                raise ImportValidationError("invalid branch-flush required capture")
            path = raw_capture["path"]
            known_capture = capture_by_path.get(path)
            if known_capture is None or raw_capture.get("kind") != known_capture.kind:
                raise ImportValidationError("branch-flush branch references an unknown capture")
            if known_capture.kind == "slot" and raw_capture.get("slot") != known_capture.slot:
                raise ImportValidationError("branch-flush branch slot differs from capture map")
            if known_capture.kind == "literal" and raw_capture.get("value") != known_capture.expected_text:
                raise ImportValidationError("branch-flush branch literal differs from capture map")
            if path in required:
                raise ImportValidationError("duplicate branch-flush required capture")
            required.append(path)
        exits_raw = _require_list(
            raw_branch.get("tail_diverts"), "branch tail diverts"
        )
        if len(exits_raw) > MAX_TAIL_DIVERTS_PER_BRANCH:
            raise ImportValidationError("branch tail diverts exceed the output limit")
        exits: list[LockedTailDivert] = []
        exit_paths: set[str] = set()
        exit_destinations: set[str] = set()
        for raw_exit in exits_raw:
            if (
                not isinstance(raw_exit, Mapping)
                or not isinstance(raw_exit.get("path"), str)
                or not raw_exit["path"]
                or not isinstance(raw_exit.get("destination"), str)
                or not raw_exit["destination"]
            ):
                raise ImportValidationError("invalid branch-flush locked tail divert")
            exit = LockedTailDivert(raw_exit["path"], raw_exit["destination"])
            if exit.path in exit_paths or exit.destination in exit_destinations:
                raise ImportValidationError("duplicate branch-flush locked tail divert")
            exit_paths.add(exit.path)
            exit_destinations.add(exit.destination)
            exits.append(exit)
        active = set(required)
        operations: list[BranchLayoutOperation] = []
        for operation in parsed_operations:
            if operation.kind == "literal":
                operations.append(BranchLayoutOperation("literal", text=operation.text))
                continue
            capture_path = path_by_slot.get(operation.slot or 0)
            if capture_path is None:
                raise ImportValidationError("branch template operation has no capture")
            if capture_path in active:
                operations.append(BranchLayoutOperation("slot", capture=capture_path))
        branches.append(
            CompiledBranch(
                raw_branch["branch"], tuple(required), tuple(operations), tuple(exits)
            )
        )
    branches.sort(key=lambda item: item.branch_id)
    signatures = {frozenset(item.required_captures) for item in branches}
    if (
        not branches
        or any(not item.branch_id for item in branches)
        or any(not item.required_captures for item in branches)
        or len({item.branch_id for item in branches}) != len(branches)
        or len(signatures) != len(branches)
    ):
        raise ImportValidationError("duplicate or empty branch-flush branches")
    return CompiledBranchFlushLayout(
        layout_id,
        parent,
        (span[0], span[1]),
        fingerprint,
        contract,
        tuple(captures),
        tuple(branches),
    )


def _uses_translation(row: TranslationRow, preview_templates: bool) -> bool:
    stage = effective_text_stage(row.translation, row.stage)
    if stage != 0 or not preview_templates:
        return stage > 0
    text = row.translation.strip(_DRAFT_TRIM_CHARS)
    return bool(text) and text != row.original.strip(_DRAFT_TRIM_CHARS)


def compile_publication_groups(
    snapshot: TranslationSnapshot,
    registry: Mapping[str, object],
    source_root: Path,
    *,
    preview_templates: bool = False,
    source_discovery: Mapping[str, tuple[object, tuple[TemplateSpec, ...]]] | None = None,
) -> TemplateCompilation:
    """Compile complete groups, optionally admitting nonblank drafts and reporting invalid text."""

    punctuation_rules = load_punctuation_rules()
    if registry.get("schema") != SCHEMA_V3:
        raise ImportValidationError("unsupported localization registry schema")
    if not isinstance(registry.get("preview_templates", False), bool):
        raise ImportValidationError("registry preview_templates must be a boolean")
    translation_paths = _require_list(registry.get("translation_paths"), "translation_paths")
    if tuple(translation_paths) != snapshot.relative_paths:
        raise ImportValidationError("translation snapshot path allowlist differs from registry")
    entries = _require_list(registry.get("entries"), "entries")
    template_owned = _require_list(registry.get("template_owned", []), "template_owned")
    shadowed_entries = _require_list(registry.get("shadowed_entries"), "shadowed_entries")
    documents_raw = _require_list(registry.get("documents"), "documents")
    rows = {row.exact_identity: row for row in snapshot.rows}
    if len(rows) != len(snapshot.rows):
        raise ImportValidationError("duplicate exact translation identity")

    known: set[tuple[str, str, str]] = set()
    review_only_entries = _require_list(
        registry.get("review_only_entries", []), "review_only_entries"
    )
    fixed_templates = _require_list(registry.get("fixed_templates", []), "fixed_templates")
    validate_review_only_count(
        registry, review_only_entries, ImportValidationError
    )
    for raw in review_only_entries:
        if not isinstance(raw, Mapping):
            raise ImportValidationError("registry entry must be an object")
        validate_review_only_entry(raw, ImportValidationError)
    for raw in (*entries, *template_owned, *shadowed_entries, *review_only_entries, *fixed_templates):
        if not isinstance(raw, Mapping):
            raise ImportValidationError("registry entry must be an object")
        identity = _entry_identity(raw)
        if identity in known:
            raise ImportValidationError("duplicate exact registry identity")
        known.add(identity)
    if known != set(rows):
        raise ImportValidationError("translation snapshot exact identities differ from registry")

    documents: dict[str, Mapping[str, Any]] = {}
    for raw in documents_raw:
        if not isinstance(raw, Mapping) or not isinstance(raw.get("id"), str):
            raise ImportValidationError("registry document is invalid")
        if raw["id"] in documents:
            raise ImportValidationError("duplicate registry document id")
        documents[raw["id"]] = raw

    template_entries = [entry for entry in entries if entry.get("target_kind") == "concat-layout"]
    branch_entries = registry_branch_flush_windows(registry)
    if "branch_flush_windows" in registry:
        registered_branches = registry_branch_flush_windows({"entries": entries})
        if any(entry.get("target_kind") != "branch-flush-layout" for entry in branch_entries):
            raise ImportValidationError("registry branch-flush window is invalid")
        if sorted(branch_entries, key=_entry_identity) != sorted(registered_branches, key=_entry_identity):
            raise ImportValidationError("registry branch-flush window differs from its entry")
    for entry in branch_entries:
        _validate_branch_capture_slot_order(entry)

    source_root = Path(source_root).resolve(strict=True)
    source_documents: dict[str, object] = {}
    selected_template_identities = {_entry_identity(entry) for entry in template_entries}
    current_specs: dict[tuple[str, str, str], TemplateSpec] = {}
    relevant_relatives = sorted(
        {str(entry["translation_file"]) for entry in (*template_entries, *branch_entries)}
    )
    for relative in relevant_relatives:
        document_spec = _document_for(relative)
        raw_document = documents.get(document_spec.id)
        if raw_document is None:
            if any(str(entry["translation_file"]) == relative for entry in template_entries):
                raise ImportValidationError(f"registry document is missing: {document_spec.id}")
            # Legacy unit callers may compile an isolated branch record without
            # its immutable document record.  Formal v3 registries always carry
            # it, and only those records can be published with source evidence.
            continue
        discovered = source_discovery.get(relative) if source_discovery is not None else None
        if discovered is None:
            _, source_document = _read_source_document(source_root, document_spec)
            specs = discover_templates(relative, document_spec.id, source_document)
        else:
            source_document, specs = discovered
        source_documents[document_spec.id] = source_document
        for spec in specs:
            identity = (spec.relative_path, spec.key, spec.canonical_original)
            if identity not in selected_template_identities:
                continue
            if identity in current_specs:
                raise ImportValidationError("duplicate selected source template identity")
            current_specs[identity] = spec
    current_specs_by_layout: dict[str, TemplateSpec] = {}
    for entry in template_entries:
        identity = _entry_identity(entry)
        spec = current_specs.get(identity)
        if spec is None:
            raise ImportValidationError(
                f"stale or missing selected source template: {identity[0]}::{identity[1]}"
            )
        # Registry metadata is not allowed to promote a review-only source
        # shape into a runtime publication. Re-evaluate the current source
        # discovery here, after resolving the exact source identity, so a
        # forged concat entry (including fabricated backend evidence) cannot
        # bypass the shared publication policy.
        if not template_spec_allows_publication(spec):
            raise ImportValidationError(
                f"non-publishable source template in publication entries: "
                f"{identity[0]}::{identity[1]}"
            )
        previous = current_specs_by_layout.get(spec.layout_id)
        if previous is not None:
            raise ImportValidationError(
                f"conflicting selected source layout: {spec.layout_id}"
            )
        current_specs_by_layout[spec.layout_id] = spec
    _, current_children, _ = indexed_template_relations(
        tuple(current_specs_by_layout.values())
    )

    groups: dict[str, list[Mapping[str, Any]]] = {}
    group_rows: dict[str, list[TranslationRow]] = {}
    for entry in (*template_entries, *branch_entries):
        group = entry.get("publication_group")
        if not isinstance(group, str) or not group:
            raise ImportValidationError("template entry has no publication group")
        groups.setdefault(group, []).append(entry)
        group_rows.setdefault(group, []).append(rows[_entry_identity(entry)])
    for raw in entries:
        if not isinstance(raw, Mapping) or raw.get("target_kind") in (
            "concat-layout",
            "branch-flush-layout",
        ):
            continue
        group = raw.get("publication_group")
        if group is not None:
            if not isinstance(group, str) or group not in groups:
                raise ImportValidationError("leaf references an unknown publication group")
            group_rows[group].append(rows[_entry_identity(raw)])

    published: list[str] = []
    skipped: list[str] = []
    preview_issues: list[TemplateTranslationIssue] = []
    compiled: list[CompiledLayout] = []
    compiled_branches: list[CompiledBranchFlushLayout] = []
    emitted_layouts: list[EmittedLayout] = []
    branch_leaf_entries: dict[tuple[str, str], Mapping[str, Any]] = {}
    for raw in entries:
        if not isinstance(raw, Mapping) or raw.get("target_kind", "string") != "string":
            continue
        document = raw.get("document")
        pointer = raw.get("json_pointer")
        if not isinstance(document, str) or not isinstance(pointer, str):
            raise ImportValidationError("registry leaf has an invalid source identity")
        identity = document, pointer
        if identity in branch_leaf_entries:
                raise ImportValidationError("duplicate registry leaf source identity")
        branch_leaf_entries[identity] = raw
    # Backend evidence is registry schema/identity validation, not publication
    # eligibility.  Validate every selected layout before any stage or mixed
    # group skip so malformed records cannot be hidden in draft groups.
    unsupported_groups: set[str] = set()
    for entry in (*template_entries, *branch_entries):
        evidence = _backend_evidence(
            entry,
            "branch-flush-v1"
            if entry.get("target_kind") == "branch-flush-layout"
            else "concat-v2",
        )
        if evidence["status"] != "supported" or (
            not preview_templates and evidence["reason"] == "preview-structurally-validated-fight-scene"
        ):
            unsupported_groups.add(entry["publication_group"])
    spec_by_published_layout: dict[str, TemplateSpec] = {}
    document_by_published_layout: dict[str, str] = {}
    for group in sorted(groups):
        if group in unsupported_groups or any(
            not _uses_translation(row, preview_templates) for row in group_rows[group]
        ):
            skipped.append(group)
            continue
        parsed_template_operations: dict[tuple[str, str, str], tuple[LayoutOperation, ...]] = {}
        for entry in groups[group]:
            identity = _entry_identity(entry)
            slots = (
                _branch_template_slots(entry) if entry.get("target_kind") == "branch-flush-layout"
                else current_specs[identity].slots
            )
            try:
                parsed_template_operations[identity] = parse_template_operations(rows[identity].translation, slots)
            except ValueError as exc:
                if preview_templates and isinstance(exc, _InvalidTemplateText):
                    preview_issues.append(
                        TemplateTranslationIssue(group, entry["layout_id"], identity, str(exc))
                    )
                    continue
                raise ImportValidationError(
                    f"invalid template translation: {entry.get('layout_id')}: {exc}"
                ) from exc
        if len(parsed_template_operations) != len(groups[group]):
            skipped.append(group)
            continue
        published.append(group)
        for entry in sorted(groups[group], key=lambda item: str(item.get("layout_id"))):
            if entry.get("target_kind") == "branch-flush-layout":
                entry_document = entry.get("document")
                entry_pointer = entry.get("json_pointer")
                entry_source_pointer = entry.get("source_pointer")
                if (
                    not isinstance(entry_document, str) or not entry_document
                    or not isinstance(entry_pointer, str) or not entry_pointer
                    or entry_source_pointer != entry_pointer
                ):
                    raise ImportValidationError("branch-flush layout has an invalid source identity")
                source_document = source_documents.get(entry_document)
                if source_document is not None:
                    if _document_for(str(entry["translation_file"])).id != entry_document:
                        raise ImportValidationError("branch-flush layout document differs from translation route")
                    raw_window = entry.get("window")
                    if not isinstance(raw_window, list) or len(raw_window) != 2:
                        raise ImportValidationError("branch-flush layout has an invalid source window")
                    current_branch = classify_branch_flush_window(
                        source_document, entry_pointer, raw_window
                    )
                    # The pointer/window/branch topology above is the source
                    # identity.  A changed or omitted fingerprint is merely
                    # stale diagnostics; refresh it from the current source.
                    current_fingerprint = current_branch.source_fingerprint
                    expected_runtime_path = (
                        canonical_render_document_id(entry_document) + entry_pointer
                    )
                    if entry.get("parent_runtime_path") != expected_runtime_path:
                        raise ImportValidationError("branch-flush runtime path differs from source identity")
                compiled_branch = _compile_branch_flush_layout(
                    entry,
                    rows,
                    branch_leaf_entries,
                    parsed_template_operations[_entry_identity(entry)],
                    preview_templates=preview_templates,
                    diagnostic_fingerprint=current_fingerprint if source_document is not None else None,
                )
                compiled_branches.append(compiled_branch)
                emitted_layouts.append(EmittedLayout(
                    compiled_branch.layout_id,
                    "branch-flush-v1",
                    canonical_render_document_id(entry_document),
                    entry_pointer,
                    compiled_branch.parent_runtime_path,
                    compiled_branch.window,
                    compiled_branch.source_fingerprint,
                ))
                continue
            layout_id = entry.get("layout_id")
            if not isinstance(layout_id, str):
                raise ImportValidationError(f"stale or missing source layout: {layout_id}")
            spec = current_specs.get(_entry_identity(entry))
            if spec is None or spec.layout_id != layout_id:
                raise ImportValidationError(f"stale or missing source layout: {layout_id}")
            entry_document = entry.get("document")
            expected_document = _document_for(spec.relative_path).id
            if (
                entry_document != expected_document
                or entry.get("json_pointer") != spec.source_pointer
                or _sentinel(entry) != spec.canonical_original
            ):
                raise ImportValidationError(f"stale source identity or sentinel: {layout_id}")
            expected_dependencies = current_children[layout_id]
            raw_dependencies = entry.get("dependencies")
            if not isinstance(raw_dependencies, list) or tuple(raw_dependencies) != expected_dependencies:
                raise ImportValidationError(f"stale template dependencies: {layout_id}")
            raw_captures = entry.get("captures")
            if not isinstance(raw_captures, list) or len(raw_captures) != len(spec.slots):
                raise ImportValidationError(f"invalid template capture map: {layout_id}")
            captures: list[LayoutCapture] = []
            for raw_capture, slot in zip(raw_captures, spec.slots):
                expected_runtime_path = expected_document + slot.runtime_path
                if (
                    not isinstance(raw_capture, Mapping)
                    or raw_capture.get("slot") != slot.number
                    or raw_capture.get("runtime_path") != expected_runtime_path
                ):
                    raise ImportValidationError(f"invalid template capture map: {layout_id}")
                captures.append(LayoutCapture(slot.number, raw_capture["runtime_path"]))
            operations = parsed_template_operations[_entry_identity(entry)]
            runtime_path = entry.get("runtime_path")
            # Emit the current structural fingerprint as optional diagnostics;
            # the incoming registry value is never a compatibility gate.
            fingerprint = spec.source_fingerprint
            expected_runtime_path = expected_document + spec.source_pointer
            if not isinstance(runtime_path, str):
                raise ImportValidationError(f"invalid template runtime identity: {layout_id}")
            if runtime_path != expected_runtime_path:
                raise ImportValidationError(
                    "concat runtime path differs from source identity: "
                    f"{layout_id} (expected {expected_runtime_path!r}, got {runtime_path!r})"
                )
            compiled.append(
                CompiledLayout(
                    layout_id=layout_id,
                    runtime_path=runtime_path,
                    source_fingerprint=fingerprint,
                    captures=tuple(captures),
                    operations=operations,
                    dependencies=expected_dependencies,
                )
            )
            spec_by_published_layout[layout_id] = spec
            document_by_published_layout[layout_id] = expected_document
            emitted_layouts.append(EmittedLayout(
                layout_id,
                "concat-v2",
                canonical_render_document_id(expected_document),
                spec.source_pointer,
                runtime_path,
                None,
                fingerprint,
            ))

    if len(compiled) + len(compiled_branches) > MAX_LAYOUTS:
        raise ImportValidationError("layout count exceeds the output limit")
    compiled.sort(key=lambda item: item.layout_id)
    compiled_branches.sort(key=lambda item: item.layout_id)
    branch_windows = sorted(
        compiled_branches,
        key=lambda item: (item.parent_runtime_path, item.window[0], item.window[1]),
    )
    for previous, current in zip(branch_windows, branch_windows[1:]):
        if (
            current.parent_runtime_path == previous.parent_runtime_path
            and current.window[0] < previous.window[1]
        ):
            raise ImportValidationError("overlapping branch-flush windows")
    compiled_by_id = {layout.layout_id: layout for layout in compiled}
    if len(compiled_by_id) != len(compiled):
        raise ImportValidationError("duplicate compiled layout_id")
    if len({layout.runtime_path for layout in compiled}) != len(compiled):
        raise ImportValidationError("duplicate compiled runtime_path")
    emitted_layouts.sort(key=lambda item: (item.backend, item.layout_id))
    if len({item.layout_id for item in emitted_layouts}) != len(emitted_layouts):
        raise ImportValidationError("duplicate emitted layout_id")
    _validate_dependency_depth(compiled_by_id)

    leaf_values: dict[tuple[str, str], tuple[str, ...]] = {}
    for raw in entries:
        if not isinstance(raw, Mapping) or raw.get("target_kind", "string") != "string":
            continue
        document_id = raw.get("document")
        pointer = raw.get("json_pointer")
        if not isinstance(document_id, str) or not isinstance(pointer, str):
            raise ImportValidationError("registry leaf has an invalid source identity")
        row = rows[_entry_identity(raw)]
        if _uses_translation(row, preview_templates):
            leaf_values[document_id, pointer] = ("", "") if row.translation == " " else (row.translation,)

    layout_by_pointer = {
        (
            document_by_published_layout[layout_id],
            spec.source_pointer,
        ): layout_id
        for layout_id, spec in spec_by_published_layout.items()
    }
    Dimension = tuple[str, str]

    def dimension_for(behavior: str, pointer: str, condition: object = None) -> Dimension:
        if behavior == "condition":
            return behavior, str(condition)
        if behavior == "sequence":
            return behavior, "phase"
        return behavior, pointer

    def collect_dimensions(
        value: object,
        pointer: str,
        dimensions: dict[Dimension, int],
        visited: list[int],
    ) -> None:
        visited[0] += 1
        if visited[0] > MAX_PREVIEW_NODES:
            raise ImportValidationError("preview source exceeds the output limit")
        if isinstance(value, list):
            for index, child in enumerate(value):
                collect_dimensions(
                    child, child_pointer(pointer, index), dimensions, visited
                )
            return
        if not isinstance(value, dict):
            return
        if "condition" in value:
            key = dimension_for("condition", pointer, value.get("condition"))
            dimensions[key] = 2
            for branch in ("then", "otherwise"):
                if branch in value:
                    collect_dimensions(
                        value[branch],
                        child_pointer(pointer, branch),
                        dimensions,
                        visited,
                    )
            return
        behavior = next(
            (name for name in ("tag", "cycle", "random", "sequence") if name in value),
            None,
        )
        choices = value.get(behavior) if behavior is not None else None
        if behavior is None or not isinstance(choices, list) or not choices:
            return
        key = dimension_for(behavior, pointer)
        dimensions[key] = max(dimensions.get(key, 0), len(choices))
        for index, child in enumerate(choices):
            collect_dimensions(
                child,
                child_pointer(child_pointer(pointer, behavior), index),
                dimensions,
                visited,
            )

    preview_cache: dict[
        tuple[str, bool, tuple[tuple[Dimension, int], ...]], tuple[str, ...]
    ] = {}

    def render_layout(
        layout_id: str, state: Mapping[Dimension, int], empty_nullable: bool
    ) -> tuple[str, ...]:
        state_key = tuple(sorted(state.items()))
        cache_key = layout_id, empty_nullable, state_key
        if cache_key in preview_cache:
            return preview_cache[cache_key]
        spec = spec_by_published_layout[layout_id]
        layout = compiled_by_id[layout_id]
        document_id = document_by_published_layout[layout_id]

        def render_node(value: object, pointer: str) -> tuple[str, ...]:
            child_layout = layout_by_pointer.get((document_id, pointer))
            if child_layout is not None and child_layout != layout_id:
                return render_layout(child_layout, state, empty_nullable)
            if isinstance(value, str):
                return leaf_values.get((document_id, pointer), (value,))
            if isinstance(value, list):
                runs = [""]
                for index, child in enumerate(value):
                    chunks = render_node(child, child_pointer(pointer, index))
                    runs[-1] += chunks[0]
                    runs.extend(chunks[1:])
                return tuple(runs)
            if not isinstance(value, dict):
                return ("",)
            if "condition" in value:
                key = dimension_for("condition", pointer, value.get("condition"))
                branch = "then" if state.get(key, 0) == 0 else "otherwise"
                if branch not in value:
                    return ("",)
                return render_node(value[branch], child_pointer(pointer, branch))
            behavior = next(
                (
                    name
                    for name in ("tag", "cycle", "random", "sequence")
                    if name in value
                ),
                None,
            )
            choices = value.get(behavior) if behavior is not None else None
            if behavior is None or not isinstance(choices, list) or not choices:
                return ("",)
            key = dimension_for(behavior, pointer)
            index = state.get(key, 0) % len(choices)
            return render_node(
                choices[index],
                child_pointer(child_pointer(pointer, behavior), index),
            )

        values: dict[int, tuple[str, ...]] = {}
        document = source_documents[document_id]
        for slot in spec.slots:
            values[slot.number] = (
                ("",)
                if empty_nullable and slot.nullable
                else render_node(
                    resolve_pointer(document, slot.source_pointer), slot.source_pointer
                )
            )
        result = _compose_parts(layout.operations, values, punctuation_rules)
        preview_cache[cache_key] = result
        return result

    def render_preview(
        layout_id: str, state: Mapping[Dimension, int], empty_nullable: bool
    ) -> str:
        return " ".join(apply_punctuation_rules(run, punctuation_rules)
                        for run in render_layout(layout_id, state, empty_nullable))

    previews = []
    for layout in compiled:
        spec = spec_by_published_layout[layout.layout_id]
        document_id = document_by_published_layout[layout.layout_id]
        document = source_documents[document_id]
        dimensions: dict[Dimension, int] = {}
        visited = [0]
        for slot in spec.slots:
            collect_dimensions(
                resolve_pointer(document, slot.source_pointer),
                slot.source_pointer,
                dimensions,
                visited,
            )
        baseline: dict[Dimension, int] = {}
        representative = render_preview(layout.layout_id, baseline, False)
        empty = render_preview(layout.layout_id, baseline, True)
        samples = list(dict.fromkeys((representative, empty)))
        attempts = 0
        for dimension in sorted(dimensions):
            for choice in range(1, dimensions[dimension]):
                if attempts >= MAX_PREVIEW_SAMPLES or len(samples) >= MAX_PREVIEW_SAMPLES:
                    break
                attempts += 1
                rendered = render_preview(
                    layout.layout_id, {dimension: choice}, False
                )
                if rendered not in samples:
                    samples.append(rendered)
            if attempts >= MAX_PREVIEW_SAMPLES or len(samples) >= MAX_PREVIEW_SAMPLES:
                break
        previews.append(
            TemplatePreview(layout.layout_id, representative, empty, tuple(samples))
        )
    return TemplateCompilation(
        layouts=tuple(compiled),
        previews=tuple(previews),
        publication_groups=tuple(published),
        skipped_groups=tuple(skipped),
        branch_layouts=tuple(compiled_branches),
        emitted_layouts=EmittedLayoutManifest(tuple(emitted_layouts)),
        preview_issues=tuple(preview_issues),
    )


def _runtime_document(
    compilation: TemplateCompilation, registry_sha256: str
) -> dict[str, object]:
    if not isinstance(registry_sha256, str) or not _HEX64.fullmatch(registry_sha256):
        raise ValueError("registry_sha256 must be 64 lowercase hexadecimal characters")
    if compilation.runtime_schema_version not in (2, 3):
        raise ValueError("unsupported runtime layouts schema version")
    if compilation.branch_layouts and compilation.runtime_schema_version != 3:
        raise ValueError("branch-flush layouts require runtime schema version 3")
    layouts = []
    for layout in compilation.layouts:
        operations = []
        for operation in layout.operations:
            operations.append(
                {"kind": "literal", "text": operation.text}
                if operation.kind == "literal"
                else {"kind": "slot", "slot": operation.slot}
            )
        record = {
            "layout_id": layout.layout_id,
            "runtime_path": layout.runtime_path,
            "source_fingerprint": layout.source_fingerprint,
            "captures": [
                {"slot": capture.slot, "runtime_path": capture.runtime_path}
                for capture in layout.captures
            ],
            "operations": operations,
            "dependencies": list(layout.dependencies),
        }
        if compilation.runtime_schema_version == 3:
            record = {"backend": "concat-v2", **record}
        layouts.append(record)
    for layout in compilation.branch_layouts:
        captures = []
        for capture in layout.captures:
            record = {
                "id": capture.capture_id,
                "kind": capture.kind,
                "path": capture.capture_id,
            }
            if capture.kind == "slot":
                record["slot"] = capture.slot
            record["expected_text"] = capture.expected_text
            record["expected_utf8_sha256"] = capture.expected_utf8_sha256
            captures.append(record)
        branches = []
        for branch in layout.branches:
            operations = [
                {"kind": "literal", "text": operation.text}
                if operation.kind == "literal"
                else {"kind": "slot", "capture": operation.capture}
                for operation in branch.operations
            ]
            branches.append(
                {
                    "id": branch.branch_id,
                    "required_captures": list(branch.required_captures),
                    "operations": operations,
                    "tail_diverts": [
                        {"path": divert.path, "destination": divert.destination}
                        for divert in branch.tail_diverts
                    ],
                }
            )
        layouts.append(
            {
                "backend": "branch-flush-v1",
                "layout_id": layout.layout_id,
                "parent_runtime_path": layout.parent_runtime_path,
                "window": list(layout.window),
                "source_fingerprint": layout.source_fingerprint,
                "hook_contract_id": layout.hook_contract_id,
                "captures": captures,
                "branches": branches,
            }
        )
    layouts.sort(key=lambda item: (str(item.get("backend", "concat-v2")), str(item["layout_id"])))
    return {
        "schema_version": compilation.runtime_schema_version,
        "registry_sha256": registry_sha256,
        "layouts": layouts,
    }


def _receipt_manifest_from_serialized_runtime(
    compilation: TemplateCompilation, serialized: Mapping[str, object]
) -> EmittedLayoutManifest:
    """Cross-check final-inventory evidence against the exact runtime records.

    ``EmittedLayout`` also carries source identity for the render inventory;
    the native layout schema intentionally does not duplicate that metadata.
    Its runtime identity must nevertheless be recovered from the serialized
    records, so a compiler-side placeholder manifest cannot claim a layout
    which was not atomically published.
    """

    raw_layouts = serialized.get("layouts")
    if not isinstance(raw_layouts, list):
        raise ValueError("serialized runtime layouts are invalid")
    serialized_identity: dict[str, tuple[str, str, tuple[int, int] | None, str]] = {}
    for raw in raw_layouts:
        if not isinstance(raw, Mapping):
            raise ValueError("serialized runtime layout is invalid")
        layout_id = raw.get("layout_id")
        backend = raw.get("backend", "concat-v2")
        fingerprint = raw.get("source_fingerprint")
        if not isinstance(layout_id, str) or not isinstance(backend, str) or not isinstance(fingerprint, str):
            raise ValueError("serialized runtime layout identity is invalid")
        if backend == "concat-v2":
            runtime_path = raw.get("runtime_path")
            window: tuple[int, int] | None = None
        elif backend == "branch-flush-v1":
            runtime_path = raw.get("parent_runtime_path")
            raw_window = raw.get("window")
            if (
                not isinstance(raw_window, list)
                or len(raw_window) != 2
                or any(isinstance(value, bool) or not isinstance(value, int) for value in raw_window)
            ):
                raise ValueError("serialized branch runtime window is invalid")
            window = raw_window[0], raw_window[1]
        else:
            raise ValueError("serialized runtime backend is invalid")
        if not isinstance(runtime_path, str) or not runtime_path or layout_id in serialized_identity:
            raise ValueError("serialized runtime layout identity is invalid")
        serialized_identity[layout_id] = backend, runtime_path, window, fingerprint

    received: list[EmittedLayout] = []
    seen: set[str] = set()
    for emitted in compilation.emitted_layouts.layouts:
        if emitted.layout_id in seen:
            raise ValueError("emitted manifest contains duplicate layout_id")
        seen.add(emitted.layout_id)
        actual = serialized_identity.pop(emitted.layout_id, None)
        expected = (emitted.backend, emitted.runtime_path, emitted.window, emitted.source_fingerprint)
        if actual != expected:
            raise ValueError("emitted manifest differs from serialized runtime layouts")
        received.append(
            EmittedLayout(
                emitted.layout_id,
                actual[0],
                emitted.document_id,
                emitted.source_pointer,
                actual[1],
                actual[2],
                actual[3],
            )
        )
    if serialized_identity:
        raise ValueError("serialized runtime layout is absent from emitted manifest")
    return EmittedLayoutManifest(tuple(received))


def write_runtime_layouts(
    path: Path, compilation: TemplateCompilation, registry_sha256: str
) -> EmissionReceipt:
    """Atomically write the canonical byte-identical native runtime schema."""

    runtime_document = _runtime_document(compilation, registry_sha256)
    encoded = json.dumps(
        runtime_document,
        ensure_ascii=False,
        separators=(",", ":"),
    ).encode("utf-8")
    if len(encoded) > 16 * 1024 * 1024:
        raise ValueError("runtime layouts file exceeds the output limit")
    serialized_document = json.loads(encoded.decode("utf-8"))
    receipt_manifest = _receipt_manifest_from_serialized_runtime(
        compilation, serialized_document
    )
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary_name = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    temporary = Path(temporary_name)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(encoded)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if temporary.exists():
            temporary.unlink()
    return EmissionReceipt(receipt_manifest)


def _text_value(value: Any) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, (str, int, float)) or value is None:
        return str(value) if value is not None else "null"
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def _text_report(report: Mapping[str, Any]) -> str:
    lines: list[str] = []
    if "schema" in report:
        lines.append(f"schema={_text_value(report['schema'])}")
    scalar_keys = sorted(
        key for key, value in report.items() if key != "schema" and not isinstance(value, (list, dict))
    )
    for key in scalar_keys:
        lines.append(f"{key}={_text_value(report[key])}")
    for key in sorted(key for key, value in report.items() if isinstance(value, (list, dict))):
        value = report[key]
        lines.append(f"{key}:")
        if isinstance(value, list):
            for item in value:
                if isinstance(item, Mapping) and set(item) == {"relative_path", "key", "original"}:
                    lines.append(
                        f"  {item['relative_path']}::{item['key']}::{item['original']}"
                    )
                else:
                    lines.append(f"  {_text_value(item)}")
        else:
            for child_key in sorted(value):
                lines.append(f"  {child_key}={_text_value(value[child_key])}")
    return "\n".join(lines) + "\n"


def _report_paths(output: Path) -> tuple[Path, Path]:
    if output.suffix == ".json":
        return output, output.with_suffix(".txt")
    if output.suffix == ".txt":
        return output.with_suffix(".json"), output
    return output.with_suffix(".json"), output.with_suffix(".txt")


def _atomic_write(path: Path, data: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary_name = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent, text=True)
    temporary = Path(temporary_name)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8", newline="\n") as stream:
            stream.write(data)
        os.replace(temporary, path)
    finally:
        if temporary.exists():
            temporary.unlink()


def write_report_pair(
    output: Path | str | Mapping[str, Any], report: Mapping[str, Any] | Path | str
) -> tuple[Path, Path]:
    """Atomically write a deterministic JSON report and its readable twin.

    The accepted argument order is ``(output, report)``.  The reversed form is
    also accepted to keep the small reporting API convenient for callers that
    already hold the report first.
    """

    if isinstance(output, Mapping):
        output, report = report, output
    if not isinstance(report, Mapping):
        raise TypeError("report must be a mapping")
    json_path, text_path = _report_paths(Path(output))
    encoded_json = json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n"
    _atomic_write(json_path, encoded_json)
    _atomic_write(text_path, _text_report(report))
    return json_path, text_path


__all__ = (
    "BranchLayoutCapture",
    "BranchLayoutOperation",
    "CompiledBranch",
    "CompiledBranchFlushLayout",
    "CompiledLayout",
    "EmissionReceipt",
    "EmittedLayout",
    "EmittedLayoutManifest",
    "InputStats",
    "LayoutCapture",
    "LayoutOperation",
    "LockedTailDivert",
    "TemplateCompilation",
    "TemplatePreview",
    "TemplateTranslationIssue",
    "build_coverage_report",
    "build_input_stats",
    "build_migration_report",
    "build_template_report",
    "build_translation_diff",
    "compile_publication_groups",
    "canonical_render_document_id",
    "parse_template_operations",
    "write_report_pair",
    "write_runtime_layouts",
)
