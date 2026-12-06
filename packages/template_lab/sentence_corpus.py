"""Export one compact, complete source-expression corpus beside every ParaTranz file."""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import Mapping, Sequence

from packages.packager.core import (
    ImportValidationError,
    TranslationRow,
    _parse_json_bytes,
    load_translation_snapshot,
)
from packages.packager.registry_v3 import registry_branch_flush_windows
from .review_context import _parse


_BRANCH_PREFIX = "__branch_flush_v1__."
_TEMPLATE_SUFFIX = ".__template__"
_SLOT_MARKERS = ("⟦", "⟧")


@dataclass(frozen=True)
class SentenceCorpusResult:
    files: int
    sentences: int
    direct_fallbacks: int
    branch_windows: int


def _one_line(value: str) -> str:
    return value.replace("\r\n", "\\n").replace("\r", "\\n").replace("\n", "\\n")


def _complete_source(row: TranslationRow) -> tuple[str, bool]:
    fields, _, _, _ = _parse(row.context or "")
    if "full" in fields:
        value = fields["full"]
        if row.key.endswith(_TEMPLATE_SUFFIX) and (
            not value.strip() or any(marker in value for marker in _SLOT_MARKERS)
        ):
            raise ImportValidationError("sentence corpus synthetic concat complete source is invalid")
        return value, False
    if row.key.endswith(_TEMPLATE_SUFFIX):
        raise ImportValidationError("sentence corpus synthetic concat complete source is missing")
    return row.original, True


def _common_edges(sequences: Sequence[tuple[str, ...]]) -> tuple[int, int]:
    if not sequences:
        return 0, 0
    shortest = min(len(value) for value in sequences)
    prefix = 0
    while prefix < shortest and len({value[prefix] for value in sequences}) == 1:
        prefix += 1
    suffix = 0
    while (
        suffix < shortest - prefix
        and len({value[len(value) - 1 - suffix] for value in sequences}) == 1
    ):
        suffix += 1
    return prefix, suffix


def _branch_order(label: str) -> tuple[int, str]:
    return ({"then": 0, "otherwise": 1}.get(label, 2), label)


def _render_branch_group(
    records: Sequence[tuple[tuple[str, ...], tuple[str, ...]]],
    depth: int,
) -> str:
    unique: list[tuple[tuple[str, ...], tuple[str, ...]]] = []
    seen: set[tuple[tuple[str, ...], tuple[str, ...]]] = set()
    for record in records:
        if record not in seen:
            seen.add(record)
            unique.append(record)
    sequences = [sequence for _, sequence in unique]
    prefix_count, suffix_count = _common_edges(sequences)
    prefix = "".join(sequences[0][:prefix_count]) if sequences else ""
    suffix = "".join(sequences[0][len(sequences[0]) - suffix_count :]) if suffix_count else ""
    trimmed = [
        (path, sequence[prefix_count : len(sequence) - suffix_count if suffix_count else None])
        for path, sequence in unique
    ]
    if len(trimmed) == 1:
        return prefix + "".join(trimmed[0][1]) + suffix

    groups: dict[str, list[tuple[tuple[str, ...], tuple[str, ...]]]] = {}
    terminal: list[tuple[tuple[str, ...], tuple[str, ...]]] = []
    for path, sequence in trimmed:
        if depth >= len(path):
            terminal.append((path, sequence))
        else:
            groups.setdefault(path[depth], []).append((path, sequence))
    alternatives: list[str] = []
    alternatives.extend("".join(sequence) for _, sequence in terminal)
    alternatives.extend(
        _render_branch_group(groups[label], depth + 1)
        for label in sorted(groups, key=_branch_order)
    )
    distinct = list(dict.fromkeys(alternatives))
    middle = distinct[0] if len(distinct) == 1 else "{" + "|".join(distinct) + "}"
    return prefix + middle + suffix


def _branch_expression(
    window: Mapping[str, object],
    leaf_sources: Mapping[tuple[str, str], str],
) -> str:
    document = window.get("document")
    branches = window.get("branch_captures")
    if not isinstance(document, str) or not isinstance(branches, list) or not branches:
        raise ImportValidationError("sentence corpus branch window is invalid")
    records: list[tuple[tuple[str, ...], tuple[str, ...]]] = []
    for raw_branch in branches:
        if not isinstance(raw_branch, Mapping):
            raise ImportValidationError("sentence corpus branch record is invalid")
        name = raw_branch.get("branch")
        captures = raw_branch.get("captures")
        if not isinstance(name, str) or not isinstance(captures, list):
            raise ImportValidationError("sentence corpus branch captures are invalid")
        units: list[str] = []
        for capture in captures:
            if not isinstance(capture, Mapping):
                raise ImportValidationError("sentence corpus capture is invalid")
            kind = capture.get("kind")
            pointer = capture.get("path")
            if kind == "literal":
                value = capture.get("value")
            elif kind == "slot" and isinstance(pointer, str):
                value = leaf_sources.get((document, pointer))
            else:
                value = None
            if not isinstance(value, str):
                raise ImportValidationError(
                    f"sentence corpus branch leaf is missing: {document}{pointer or ''}"
                )
            units.append(value)
        parts = tuple(name.split("/"))
        if not parts or parts[0] != "root":
            raise ImportValidationError(f"sentence corpus branch path is invalid: {name}")
        records.append((parts, tuple(units)))
    records.sort(key=lambda item: tuple(_branch_order(part) for part in item[0][1:]))
    return _render_branch_group(records, 1)


def export_sentence_corpus(
    translations_root: Path,
    registry_path: Path,
    output_root: Path,
) -> SentenceCorpusResult:
    """Write deterministic UTF-8 text corpora without altering translation JSON."""

    translations_root = Path(translations_root).resolve(strict=True)
    registry_path = Path(registry_path).resolve(strict=True)
    output_root = Path(output_root).resolve(strict=False)
    try:
        registry = json.loads(registry_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise ImportValidationError(f"invalid sentence corpus registry: {registry_path}") from exc
    if not isinstance(registry, Mapping) or registry.get("schema") != "sorcery-localization-import-manifest/v3":
        raise ImportValidationError("sentence corpus requires registry v3")
    raw_paths = registry.get("translation_paths")
    if not isinstance(raw_paths, list) or not all(isinstance(path, str) for path in raw_paths):
        raise ImportValidationError("sentence corpus registry translation_paths are invalid")
    snapshot = load_translation_snapshot(translations_root, allowlist=tuple(raw_paths))

    leaf_sources: dict[tuple[str, str], str] = {}
    for entry in registry.get("entries", []):
        if not isinstance(entry, Mapping) or entry.get("target_kind", "string") != "string":
            continue
        document = entry.get("document")
        pointer = entry.get("json_pointer")
        sentinel = entry.get("original_sentinel")
        value = sentinel.get("value") if isinstance(sentinel, Mapping) else None
        if isinstance(document, str) and isinstance(pointer, str) and isinstance(value, str):
            identity = (document, pointer)
            previous = leaf_sources.get(identity)
            if previous is not None:
                reason = "conflicts" if previous != value else "is duplicated"
                raise ImportValidationError(
                    f"sentence corpus registry leaf identity {reason}: {document}{pointer}"
                )
            leaf_sources[identity] = value

    branch_by_identity: dict[tuple[str, str], Mapping[str, object]] = {}
    for window in registry_branch_flush_windows(registry):
        relative = window.get("translation_file")
        key = window.get("key")
        if not isinstance(relative, str) or not isinstance(key, str):
            raise ImportValidationError("sentence corpus branch identity is invalid")
        identity = (relative, key)
        if identity in branch_by_identity:
            raise ImportValidationError(
                f"sentence corpus branch identity is duplicated: {relative}::{key}"
            )
        branch_by_identity[identity] = window

    row_by_identity = {row.exact_identity: row for row in snapshot.rows}
    rows_by_path: dict[str, list[TranslationRow]] = {}
    for relative in snapshot.relative_paths:
        raw_rows = _parse_json_bytes(
            translations_root.joinpath(*PurePosixPath(relative).parts).read_bytes(), relative
        )
        if not isinstance(raw_rows, list):
            raise ImportValidationError(f"translation root must be an array: {relative}")
        ordered: list[TranslationRow] = []
        for raw in raw_rows:
            if not isinstance(raw, Mapping):
                raise ImportValidationError(f"translation row must be an object: {relative}")
            identity = (relative, raw.get("key"), raw.get("original"))
            row = row_by_identity.get(identity)
            if row is None:
                raise ImportValidationError(f"sentence corpus row is not in snapshot: {relative}")
            ordered.append(row)
        rows_by_path[relative] = ordered

    output_root.mkdir(parents=True, exist_ok=True)
    sentence_count = 0
    fallback_count = 0
    branch_count = 0
    for relative in snapshot.relative_paths:
        sentences: list[str] = []
        seen: set[str] = set()
        for row in rows_by_path[relative]:
            if row.key.startswith(_BRANCH_PREFIX):
                window = branch_by_identity.get((relative, row.key))
                if window is None:
                    raise ImportValidationError(
                        f"sentence corpus branch row is unregistered: {relative}::{row.key}"
                    )
                value = _branch_expression(window, leaf_sources)
                used_fallback = False
                branch_count += 1
            else:
                value, used_fallback = _complete_source(row)
            value = _one_line(value)
            if not value.strip() or value in seen:
                continue
            seen.add(value)
            sentences.append(value)
            fallback_count += int(used_fallback)
        relative_path = PurePosixPath(relative)
        destination = output_root.joinpath(*relative_path.parts).with_suffix(".txt")
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_text("\n".join(sentences) + ("\n" if sentences else ""), encoding="utf-8", newline="\n")
        sentence_count += len(sentences)
    return SentenceCorpusResult(
        files=len(snapshot.relative_paths),
        sentences=sentence_count,
        direct_fallbacks=fallback_count,
        branch_windows=branch_count,
    )


__all__ = ("SentenceCorpusResult", "export_sentence_corpus")
