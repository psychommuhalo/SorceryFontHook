from __future__ import annotations

import re
from typing import Any, Mapping


_SHARD_RE = re.compile(
    r"^(?P<base>.+)\.__ptpart-(?P<part>[0-9]+)-of-(?P<total>[0-9]+)\.json$"
)
_ROW_FIELDS = frozenset(("key", "original", "translation", "stage", "context"))


class Utf8MergeError(ValueError):
    """Invalid input or an incomplete canonical shard route."""


def _validate_row(row: Mapping[str, Any], label: str) -> None:
    unknown = set(row) - _ROW_FIELDS
    if unknown:
        raise Utf8MergeError(f"unknown fields in {label}: {sorted(unknown)}")
    for field in ("key", "original", "translation"):
        if not isinstance(row.get(field), str):
            raise Utf8MergeError(f"{field} must be a string: {label}")
    if type(row.get("stage", 0)) is not int:
        raise Utf8MergeError(f"stage must be an integer: {label}")
    if not isinstance(row.get("context"), (str, type(None))):
        raise Utf8MergeError(f"context must be a string: {label}")


def _shard_info(relative: str) -> tuple[str, int, int] | None:
    match = _SHARD_RE.match(relative)
    if not match:
        return None
    return match.group("base"), int(match.group("part")), int(match.group("total"))
