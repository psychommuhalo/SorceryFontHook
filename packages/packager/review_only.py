"""Shared validation for source-only review registry entries."""

from __future__ import annotations

import re
from typing import Callable, Mapping, Sequence

from .core import TranslationRow, TranslationSnapshot, _snapshot_digest
from .primitives import ImportValidationError, _sha_text


REVIEW_ONLY_FIELDS = frozenset(
    {
        "translation_file",
        "key",
        "original_sentinel",
        "target_kind",
        "source_only",
        "runtime_runnable",
        "publication",
    }
)
ORIGINAL_SENTINEL_FIELDS = frozenset({"type", "value", "utf8_sha256"})
_PUBLICATION_FIELDS = frozenset({"publication_rows", "runtime_artifacts"})
_SHA256_RE = re.compile(r"[0-9a-f]{64}\Z")


def review_only_entry_for_row(row: TranslationRow) -> dict[str, object]:
    """Build the identity-only record used for a source-only row."""

    return {
        "translation_file": row.relative_path,
        "key": row.key,
        "original_sentinel": {
            "type": "string",
            "value": row.original,
            "utf8_sha256": _sha_text(row.original),
        },
        "target_kind": "body-review-only",
        "source_only": True,
        "runtime_runnable": False,
        "publication": {"publication_rows": 0, "runtime_artifacts": 0},
    }


def _fail(error_type: Callable[[str], Exception], message: str) -> None:
    raise error_type(message)


def validate_exact_identity(
    entry: Mapping[str, object],
    error_type: Callable[[str], Exception] = ValueError,
) -> tuple[str, str, str]:
    """Validate and return the frozen ``(translation_file, key, original)`` identity.

    The digest is part of the existing registry sentinel schema consumed by
    the native updater.  It is checked for its canonical lowercase-hex shape,
    but is deliberately not used as an identity component or an additional
    hash gate here.
    """

    if not isinstance(entry, Mapping):
        _fail(error_type, "registry entry must be an object")
    relative = entry.get("translation_file")
    key = entry.get("key")
    sentinel = entry.get("original_sentinel")
    if not isinstance(relative, str) or not isinstance(key, str):
        _fail(error_type, "registry entry exact identity requires string translation_file and key")
    if not isinstance(sentinel, Mapping) or set(sentinel) != ORIGINAL_SENTINEL_FIELDS:
        _fail(error_type, "registry entry original sentinel has unexpected fields")
    if sentinel.get("type") != "string":
        _fail(error_type, "registry entry original sentinel type must be string")
    original = sentinel.get("value")
    digest = sentinel.get("utf8_sha256")
    if not isinstance(original, str):
        _fail(error_type, "registry entry original sentinel value must be a string")
    if not isinstance(digest, str) or _SHA256_RE.fullmatch(digest) is None:
        _fail(error_type, "registry entry original sentinel utf8_sha256 is invalid")
    return relative, key, original


def validate_review_only_entry(
    entry: Mapping[str, object],
    error_type: Callable[[str], Exception] = ValueError,
) -> None:
    """Validate the complete top-level review-only schema.

    Review-only records are identity-only and must not carry runtime routing
    metadata.  ``type(value) is int`` deliberately rejects ``bool`` and
    floating-point zero in publication counters.
    """

    if not isinstance(entry, Mapping):
        _fail(error_type, "review-only entry must be an object")
    if set(entry) != REVIEW_ONLY_FIELDS:
        _fail(error_type, "review-only entry has unexpected fields")
    validate_exact_identity(entry, error_type)
    publication = entry.get("publication")
    if (
        not isinstance(publication, Mapping)
        or set(publication) != _PUBLICATION_FIELDS
        or any(
            type(publication.get(field)) is not int or publication[field] != 0
            for field in _PUBLICATION_FIELDS
        )
    ):
        _fail(error_type, "review-only entry can claim no runtime publication")
    if (
        entry.get("target_kind") != "body-review-only"
        or entry.get("source_only") is not True
        or entry.get("runtime_runnable") is not False
    ):
        _fail(error_type, "review-only entry can claim no runtime publication")


def validate_review_only_count(
    registry: Mapping[str, object],
    review_only_entries: Sequence[object],
    error_type: Callable[[str], Exception] = ValueError,
) -> int:
    """Return the effective review-only count and validate explicit counts."""

    if "counts" not in registry:
        return len(review_only_entries)
    raw_counts = registry["counts"]
    if not isinstance(raw_counts, Mapping):
        _fail(error_type, "registry counts must be an object")
    if "review_only_rows" not in raw_counts:
        return len(review_only_entries)
    declared = raw_counts["review_only_rows"]
    if isinstance(declared, bool) or not isinstance(declared, int) or declared < 0:
        _fail(error_type, "review-only row count is invalid")
    actual = len(review_only_entries)
    if declared != actual:
        _fail(
            error_type,
            f"review-only row count is inconsistent: declared={declared} actual={actual}",
        )
    return actual


__all__ = (
    "ORIGINAL_SENTINEL_FIELDS",
    "REVIEW_ONLY_FIELDS",
    "validate_review_only_count",
    "validate_exact_identity",
    "validate_review_only_entry",
    "review_only_entry_for_row",
    "partition_review_only_snapshot",
)


def _review_only_identity(entry: Mapping[str, object]) -> tuple[str, str, str]:
    validate_review_only_entry(entry, ImportValidationError)
    relative = entry.get("translation_file")
    key = entry.get("key")
    sentinel = entry.get("original_sentinel")
    original = sentinel.get("value") if isinstance(sentinel, Mapping) else None
    if not all(isinstance(value, str) for value in (relative, key, original)):
        raise ImportValidationError("review-only registry identity is invalid")
    return relative, key, original


def partition_review_only_snapshot(
    snapshot: TranslationSnapshot,
    registry: Mapping[str, object],
) -> tuple[TranslationSnapshot, tuple[TranslationRow, ...]]:
    raw_entries = registry.get("review_only_entries", [])
    if not isinstance(raw_entries, list):
        raise ImportValidationError("review-only registry entries must be an array")
    identities: set[tuple[str, str, str]] = set()
    for raw in raw_entries:
        if not isinstance(raw, Mapping):
            raise ImportValidationError("review-only registry entry must be an object")
        identity = _review_only_identity(raw)
        if identity in identities:
            raise ImportValidationError("duplicate review-only registry identity")
        identities.add(identity)
    rows_by_identity = {row.exact_identity: row for row in snapshot.rows}
    missing = identities - set(rows_by_identity)
    if missing:
        relative, key, _ = min(missing)
        raise ImportValidationError(
            f"review-only registry identity is missing from snapshot: {relative}::{key}"
        )
    review_rows = tuple(row for row in snapshot.rows if row.exact_identity in identities)
    runtime_rows = tuple(row for row in snapshot.rows if row.exact_identity not in identities)
    runtime = TranslationSnapshot(
        runtime_rows,
        snapshot.relative_paths,
        _snapshot_digest(runtime_rows, snapshot.relative_paths),
    )
    return runtime, review_rows
