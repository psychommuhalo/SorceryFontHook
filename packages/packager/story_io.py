from __future__ import annotations

import copy
import csv
import json
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Mapping


_SHARD_RE = re.compile(
    r"^(?P<base>.+)\.__ptpart-(?P<part>[0-9]+)-of-(?P<total>[0-9]+)\.json$"
)
_ROW_FIELDS = frozenset(("key", "original", "translation", "stage", "context"))


class Utf8MergeError(ValueError):
    """Invalid input or an incomplete canonical shard route."""


def _read_utf8(path: Path) -> str:
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise Utf8MergeError(f"cannot read {path}: {exc}") from exc
    # CSV exports often include a BOM. Strip it before parsing either format.
    if data.startswith(b"\xef\xbb\xbf"):
        data = data[3:]
    try:
        return data.decode("utf-8", errors="strict")
    except UnicodeDecodeError as exc:
        raise Utf8MergeError(f"invalid UTF-8: {path}: {exc}") from exc


def _validate_row(row: Mapping[str, Any], label: str) -> None:
    unknown = set(row) - _ROW_FIELDS
    if unknown:
        raise Utf8MergeError(f"unknown fields in {label}: {sorted(unknown)}")
    for field in ("key", "original", "translation"):
        if not isinstance(row.get(field), str):
            raise Utf8MergeError(f"{field} must be a string: {label}")
    if "stage" in row and (
        isinstance(row["stage"], bool) or not isinstance(row["stage"], int)
    ):
        raise Utf8MergeError(f"stage must be an integer: {label}")
    if "context" in row and row["context"] is not None and not isinstance(row["context"], str):
        raise Utf8MergeError(f"context must be a string: {label}")


def _read_json_rows(path: Path) -> tuple[dict[str, Any], ...]:
    try:
        value = json.loads(_read_utf8(path))
    except json.JSONDecodeError as exc:
        raise Utf8MergeError(f"invalid JSON: {path}: {exc}") from exc
    if not isinstance(value, list) or not all(isinstance(item, dict) for item in value):
        raise Utf8MergeError(f"JSON translation file must be an array of objects: {path}")
    rows = tuple(dict(item) for item in value)
    for index, row in enumerate(rows):
        _validate_row(row, f"{path}[{index}]")
    return rows


def _read_csv_rows(path: Path) -> tuple[dict[str, Any], ...]:
    text = _read_utf8(path)
    rows: list[dict[str, Any]] = []
    try:
        reader = csv.reader(text.splitlines(keepends=True))
        for index, fields in enumerate(reader):
            if not fields or all(not value for value in fields):
                continue
            if len(fields) < 2:
                raise Utf8MergeError(f"CSV row needs key and original: {path}[{index}]")
            rows.append(
                {
                    "key": fields[0],
                    "original": fields[1],
                    "translation": fields[2] if len(fields) >= 3 else "",
                }
            )
    except csv.Error as exc:
        raise Utf8MergeError(f"invalid CSV: {path}: {exc}") from exc
    for index, row in enumerate(rows):
        _validate_row(row, f"{path}[{index}]")
    return tuple(rows)


def _shard_info(relative: str) -> tuple[str, int, int] | None:
    match = _SHARD_RE.match(relative)
    if not match:
        return None
    return match.group("base"), int(match.group("part")), int(match.group("total"))


@dataclass(frozen=True)
class Change:
    pointer: str
    original: str
    translation: str
    stage: int
    target_kind: str = "string"


def join_story(main: dict[str, Any], inkcontent: bytes) -> dict[str, Any]:
    indexed = main.get("indexed-content")
    ranges = indexed.get("ranges") if isinstance(indexed, dict) else None
    if not isinstance(ranges, dict):
        raise ValueError("story has no indexed-content ranges")
    reference = copy.deepcopy(main)
    del reference["indexed-content"]
    stitches = {}
    for name, encoded_range in ranges.items():
        parts = encoded_range.split(" ") if isinstance(encoded_range, str) else []
        if len(parts) != 2 or not all(part.isdigit() for part in parts):
            raise ValueError(f"invalid indexed-content range: {name}")
        start, length = map(int, parts)
        if start + length > len(inkcontent):
            raise ValueError(f"indexed-content range exceeds file: {name}")
        stitches[name] = json.loads(inkcontent[start : start + length].decode("utf-8"))
    reference["stitches"] = stitches
    return reference


def split_story(
    reference: dict[str, Any], indexed_template: dict[str, Any]
) -> tuple[dict[str, Any], bytes]:
    stitches = reference.get("stitches")
    original_ranges = indexed_template.get("ranges")
    if not isinstance(stitches, dict) or not isinstance(original_ranges, dict):
        raise ValueError("story Reference or indexed-content is invalid")
    if set(stitches) != set(original_ranges):
        raise ValueError("story stitch set changed")
    output = bytearray()
    ranges = {}
    for name in original_ranges:
        encoded = json.dumps(
            stitches[name], ensure_ascii=False, separators=(",", ":")
        ).encode("utf-8")
        ranges[name] = f"{len(output)} {len(encoded)}"
        output.extend(encoded)
    main = {key: copy.deepcopy(value) for key, value in reference.items() if key != "stitches"}
    indexed = copy.deepcopy(indexed_template)
    indexed["ranges"] = ranges
    main["indexed-content"] = indexed
    return main, bytes(output)
