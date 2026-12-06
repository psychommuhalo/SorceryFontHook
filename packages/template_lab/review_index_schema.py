"""Validate review sidecar structure while preserving exact consumer data."""

from __future__ import annotations

import json
from pathlib import Path, PureWindowsPath
from typing import Any

REVIEW_INDEX_SCHEMA = "sorcery-review-index/v1"
_SOURCE_STRINGS = ("source_pointer", "source_owner", "execution_path", "source_expression")
_PROOF_STRINGS = ("source_pointer", "source_owner", "source_fingerprint")
_REFERENCE_FIELDS = {
    "slots": ("token", "expression"),
    "slot_sources": ("token", "source_pointer"),
    "members": ("key", "original"),
    "owners": ("key", "original"),
    "source_slots": ("token", *_PROOF_STRINGS),
    "source_statement_effects": ("token", "source_pointer", "invocation_kind", "wrapper_pointer", "source_node_sha256"),
}
_ROW_FIELDS = {
    "relative_path", "key", "original", *_SOURCE_STRINGS, *_REFERENCE_FIELDS,
    "source_window", "source_ordinal", "source_literal", "source_frame",
}


class ReviewIndexError(ValueError):
    """The review sidecar has an unsupported or ambiguous structure."""


def _object(value: Any, location: str, fields: set[str] | None = None) -> dict[str, Any]:
    if not isinstance(value, dict):
        raise ReviewIndexError(f"{location} must be an object")
    if fields is not None and value.keys() - fields:
        raise ReviewIndexError(f"{location} contains unsupported fields")
    return value


def _string(record: dict, field: str, location: str) -> str:
    value = record.get(field)
    if not isinstance(value, str) or (field in {"relative_path", "key", "token"} and not value):
        raise ReviewIndexError(f"{location}.{field} has an invalid string value")
    return value


def _array(record: dict, field: str, location: str) -> list[Any]:
    value = record.get(field)
    if not isinstance(value, list):
        raise ReviewIndexError(f"{location}.{field} must be an array")
    return value


def _validate_references(row: dict, field: str, location: str) -> None:
    seen = set()
    required = _REFERENCE_FIELDS[field]
    for offset, value in enumerate(_array(row, field, location)):
        at = f"{location}.{field}[{offset}]"
        record = _object(value, at)
        values = tuple(_string(record, name, at) for name in required)
        if field in {"members", "owners"} and "source_pointer" in record:
            _string(record, "source_pointer", at)
        if field == "source_slots" and "source_node" not in record:
            raise ReviewIndexError(f"{at}.source_node is required")
        reference = values[:1] if required[0] == "token" else values
        if reference in seen:
            raise ReviewIndexError(f"{at} duplicates a structural reference")
        seen.add(reference)


def validate_review_index(payload: Any) -> dict[str, Any]:
    """Validate the fields used for lookup and return the original payload."""
    result = _object(payload, "review index", {"schema", "rows", "run_id", "source_fingerprint", "candidate_root"})
    if result.get("schema") != REVIEW_INDEX_SCHEMA:
        raise ReviewIndexError(f"review index schema must be {REVIEW_INDEX_SCHEMA!r}")
    identities = set()
    for index, value in enumerate(_array(result, "rows", "review index")):
        location = f"review index.rows[{index}]"
        row = _object(value, location, _ROW_FIELDS)
        route = _string(row, "relative_path", location)
        path = PureWindowsPath(route)
        if path.anchor or ".." in path.parts or "\x00" in route:
            raise ReviewIndexError(f"{location}.relative_path must be a safe relative route")
        key = _string(row, "key", location)
        original = _string(row, "original", location)
        identity = route, key, original
        if identity in identities:
            raise ReviewIndexError(f"{location} duplicates an exact row identity")
        identities.add(identity)
        for field in _SOURCE_STRINGS:
            if field in row:
                _string(row, field, location)
        if "source_window" in row:
            window = _array(row, "source_window", location)
            if len(window) != 2 or any(type(item) is not int or item < 0 for item in window):
                raise ReviewIndexError(f"{location}.source_window must contain two nonnegative integers")
        for field in _REFERENCE_FIELDS:
            if field in row:
                _validate_references(row, field, location)
        if "source_frame" in row:
            _object(row["source_frame"], location + ".source_frame")
        if "source_literal" in row:
            at = location + ".source_literal"
            proof = _object(row["source_literal"], at)
            for field in _PROOF_STRINGS:
                _string(proof, field, at)
            if _string(proof, "source_node", at) != original:
                raise ReviewIndexError(f"{at} does not match its exact original")
    return result


def load_review_index(path: Path | str) -> dict[str, Any]:
    """Read and validate one explicitly selected UTF-8 structural sidecar."""
    try:
        payload = json.loads(Path(path).read_text(encoding="utf-8-sig"))
    except json.JSONDecodeError as error:
        raise ReviewIndexError(f"invalid review index JSON: {error}") from error
    return validate_review_index(payload)


__all__ = ["REVIEW_INDEX_SCHEMA", "ReviewIndexError", "load_review_index", "validate_review_index"]
