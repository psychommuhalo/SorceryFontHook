from __future__ import annotations

import copy
import json
import os
import struct
import zlib
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import AbstractSet, Any, Iterable, Mapping

from .primitives import _pointer_tokens, child_pointer
from .story_io import Change
from .core import (
    ImportValidationError,
    TranslationRow,
    _DocumentSpec,
    _document_for,
    _html_blocks,
    _indexed_stitch_names,
    _is_synthetic_template_key,
    _l_number,
    _parse_json_bytes,
    _read_source_document,
    _resolve_row,
    canonical_pointer,
    effective_text_stage,
    resolve_pointer,
)


def _visible_text_flags(value: Any) -> tuple[bool, bool]:
    """Return (has_cjk, has_ascii_alnum) for visible string leaves."""
    has_cjk = False
    has_ascii_alnum = False

    def visit(current: Any) -> None:
        nonlocal has_cjk, has_ascii_alnum
        if isinstance(current, str):
            inside_tag = False
            for character in current:
                if character == "<":
                    inside_tag = True
                    continue
                if inside_tag:
                    if character == ">":
                        inside_tag = False
                    continue
                codepoint = ord(character)
                if character.isascii() and character.isalnum():
                    has_ascii_alnum = True
                if (
                    0x3400 <= codepoint <= 0x4DBF
                    or 0x4E00 <= codepoint <= 0x9FFF
                    or 0xF900 <= codepoint <= 0xFAFF
                    or 0x3000 <= codepoint <= 0x303F
                    or 0xFF01 <= codepoint <= 0xFF20
                    or 0xFF3B <= codepoint <= 0xFF40
                    or 0xFF5B <= codepoint <= 0xFF65
                ):
                    has_cjk = True
            return
        if isinstance(current, list):
            for child in current:
                visit(child)
            return
        if isinstance(current, dict):
            for child in current.values():
                visit(child)

    visit(value)
    return has_cjk, has_ascii_alnum


def _is_definite_cjk_fragment(value: Any) -> bool:
    has_cjk, has_ascii_alnum = _visible_text_flags(value)
    return has_cjk and not has_ascii_alnum


def remove_structured_cjk_glue_spaces(
    document: Any,
    *,
    layout_managed_pointers: AbstractSet[str] = frozenset(),
    layout_managed_windows: AbstractSet[tuple[str, int, int]] = frozenset(),
    space_pointers: AbstractSet[str] = frozenset(),
) -> int:
    """Remove only standalone ASCII glue between two definite CJK fragments."""
    removed = 0
    windows_by_parent: dict[str, list[tuple[int, int]]] = {}
    for parent, begin, end in layout_managed_windows:
        windows_by_parent.setdefault(parent, []).append((begin, end))
    last_space_child: dict[str, int] = {}
    for space in space_pointers:
        parent = space
        while parent:
            parent, _, child = parent.rpartition("/")
            if child.isdecimal():
                last_space_child[parent] = max(int(child), last_space_child.get(parent, -1))

    def visit(value: Any, pointer: str) -> None:
        nonlocal removed
        if pointer in layout_managed_pointers:
            return
        windows = windows_by_parent.get(pointer, ())
        if isinstance(value, dict):
            for key, child in value.items():
                if windows and key.isdecimal() and any(begin <= int(key) < end for begin, end in windows):
                    continue
                visit(child, child_pointer(pointer, key))
            return
        if not isinstance(value, list):
            return
        protected = {index for begin, end in windows for index in range(max(0, begin), min(len(value), end))}
        for index, child in enumerate(value):
            if index not in protected:
                visit(child, f"{pointer}/{index}")
        discard = {
            index
            for index in range(1, len(value) - 1)
            if index not in protected
            if isinstance(value[index], str)
            and value[index] != ""
            and all(character in " \t" for character in value[index])
            and f"{pointer}/{index}" not in space_pointers
            and _is_definite_cjk_fragment(value[index - 1])
            and _is_definite_cjk_fragment(value[index + 1])
        }
        if discard:
            for index in sorted(discard, reverse=True):
                if windows or index < last_space_child.get(pointer, -1):
                    value[index] = ""
                else:
                    del value[index]
            removed += len(discard)

    visit(document, "")
    return removed


@dataclass(frozen=True)
class ObbIndexEntry:
    name: str
    data_offset: int
    packed_size: int
    original_size: int

    @property
    def compressed(self) -> bool:
        return self.packed_size != self.original_size


def _published_layout_pointers(
    entries: Iterable[Mapping[str, Any]], rows: Mapping[tuple[str, str, str] | tuple[str, str], Any],
    *, preview_templates: bool = False,
) -> frozenset[str]:
    def runtime_layout(entry):
        evidence = entry.get("backend_evidence")
        if evidence is None:
            # Legacy imports supply already published pointers without registry metadata.
            return "document" not in entry
        return evidence.get("status") == "supported" and (
            preview_templates or evidence.get("reason") != "preview-structurally-validated-fight-scene"
        )

    return frozenset(
        entry["json_pointer"]
        for entry in entries
        if entry.get("target_kind") == "concat-layout"
        and runtime_layout(entry)
        and _row_for_entry(rows, entry).stage > 0
    )


def _published_layout_windows(
    entries: Iterable[Mapping[str, Any]], rows: Mapping[tuple[str, str, str] | tuple[str, str], Any]
) -> frozenset[tuple[str, int, int]]:
    windows: set[tuple[str, int, int]] = set()
    for entry in entries:
        if entry.get("target_kind") not in {"branch-flush-layout", "source-template"}:
            continue
        row = _row_for_entry(rows, entry)
        if effective_text_stage(row.translation, row.stage) <= 0:
            continue
        pointer = entry.get("json_pointer")
        span = entry.get("window")
        if (
            not isinstance(pointer, str)
            or not isinstance(span, list)
            or len(span) != 2
            or not all(
                isinstance(value, int) and not isinstance(value, bool)
                for value in span
            )
            or span[0] < 0
            or span[1] <= span[0]
        ):
            raise ValueError("published branch-flush window is invalid")
        windows.add((pointer, span[0], span[1]))
    return frozenset(windows)


def _entry_identity(entry: Mapping[str, Any]) -> tuple[str, str, str]:
    """Resolve a registry entry by its complete ParaTranz identity.

    Keys are not unique across a translation route: template migration and
    repeated source occurrences may legitimately share a key while carrying
    different source sentinels.  Applying by ``(path, key)`` therefore risks
    silently selecting the last row loaded.  Registry entries already carry
    the immutable source sentinel, so include it in every lookup.
    """
    relative = entry.get("translation_file")
    key = entry.get("key")
    sentinel = entry.get("original_sentinel")
    original = sentinel.get("value") if isinstance(sentinel, Mapping) else None
    if not all(isinstance(value, str) for value in (relative, key, original)):
        raise ValueError("registry entry has an invalid exact translation identity")
    return relative, key, original


def _row_for_entry(
    rows: Mapping[tuple[str, str, str] | tuple[str, str], Any],
    entry: Mapping[str, Any],
) -> Any:
    # An entry carrying a sentinel (including the valid empty-string value)
    # must resolve by that exact triple.  Legacy fallback is only for entries
    # that omit the sentinel field entirely.
    legacy_lookup = "original_sentinel" not in entry
    try:
        identity = _entry_identity(entry)
    except ValueError:
        if not legacy_lookup:
            raise
        relative, key = entry.get("translation_file"), entry.get("key")
        if not isinstance(relative, str) or not isinstance(key, str):
            raise
        identity = (relative, key, "")
        # A production registry always carries an original sentinel.  The
        # 2-tuple fallback below exists only for legacy unit-callers that pass
        # hand-built ``(path, key)`` row maps.
        if not any(
            isinstance(candidate_identity, tuple) and len(candidate_identity) == 2
            for candidate_identity in rows
        ):
            raise
    row = rows.get(identity)
    if row is not None:
        return row
    if legacy_lookup:
        candidates = [
            candidate
            for candidate_identity, candidate in rows.items()
            if (
                isinstance(candidate_identity, tuple)
                and len(candidate_identity) == 3
                and candidate_identity[:2] == identity[:2]
            )
        ]
        if len(candidates) == 1:
            return candidates[0]
        if len(candidates) > 1:
            raise ValueError(
                f"registry entry has ambiguous translation identity: {identity[0]}::{identity[1]}"
            )
    if not legacy_lookup:
        raise KeyError(identity)
    # Keep the small public helpers usable with legacy hand-built fixtures;
    # production registry entries carry ``original_sentinel`` and use exact
    # identity lookups above.
    legacy = (identity[0], identity[1])
    row = rows.get(legacy)  # type: ignore[arg-type]
    if row is None:
        raise KeyError(identity)
    return row


def _parent(document: Any, pointer: str) -> tuple[Any, str | int]:
    tokens = _pointer_tokens(pointer)
    if not tokens:
        raise ValueError("the document root cannot be replaced")
    current = document
    for token in tokens[:-1]:
        if isinstance(current, list):
            current = current[int(token)]
        elif isinstance(current, dict):
            current = current[token]
        else:
            raise ValueError(f"pointer traverses a scalar: {pointer}")
    final: str | int = int(tokens[-1]) if isinstance(current, list) else tokens[-1]
    return current, final


def apply_changes(
    document: object,
    changes: Iterable[Change],
    *,
    layout_managed_pointers: AbstractSet[str] = frozenset(),
    layout_managed_windows: AbstractSet[tuple[str, int, int]] = frozenset(),
    concat_plans=(),
    body_plans=(),
) -> None:
    ordered = tuple(changes)
    has_published_string = False
    space_pointers: set[str] = set()
    for change in ordered:
        if change.target_kind != "display-name":
            continue
        parent, key = _parent(document, change.pointer)
        if not isinstance(parent, dict) or key != change.original or key not in parent:
            raise ValueError(f"display-name mismatch at {change.pointer}")

    # Validate every original occurrence before changing any string.
    for change in ordered:
        if change.target_kind != "string":
            continue
        current = resolve_pointer(document, change.pointer)
        if current != change.original:
            raise ValueError(f"original mismatch at {change.pointer}")
    for change in ordered:
        if change.target_kind != "string":
            continue
        if effective_text_stage(change.translation, change.stage) > 0:
            parent, key = _parent(document, change.pointer)
            parent[key] = change.translation
            if change.translation == " ":
                space_pointers.add(change.pointer)
            has_published_string = True
    if concat_plans or body_plans:
        from .fixed_template_projection import apply_ast_template_rewrites

        apply_ast_template_rewrites(document, concat_plans, body_plans)
    if has_published_string or concat_plans or body_plans:
        remove_structured_cjk_glue_spaces(
            document,
            layout_managed_pointers=layout_managed_pointers,
            layout_managed_windows=layout_managed_windows,
            space_pointers=space_pointers,
        )


def _apply_html_blocks(text: str, changes: Iterable[Change]) -> str:
    blocks = _html_blocks(text)
    replacements = []
    for change in changes:
        key, = _pointer_tokens(change.pointer)
        span = blocks.get(key)
        if span is None or text[span[0]:span[1]] != change.original:
            raise ImportValidationError(f"original mismatch at {change.pointer}")
        if effective_text_stage(change.translation, change.stage) > 0:
            replacements.append((*span, change.translation))
    for start, end, translated in sorted(replacements, reverse=True):
        text = text[:start] + translated + text[end:]
    return text


def _apply_fight_scene(
    source_path: Path,
    changes: Iterable[Change],
    *,
    layout_managed_pointers: AbstractSet[str] = frozenset(),
    layout_managed_windows: AbstractSet[tuple[str, int, int]] = frozenset(),
    concat_plans=(),
    body_plans=(),
) -> bytes:
    source = source_path.read_bytes()
    value = _parse_json_bytes(source, str(source_path))
    before = json.dumps(value, ensure_ascii=False, separators=(",", ":"))
    ordered = tuple(changes)
    apply_changes(
        value, ordered,
        layout_managed_pointers=layout_managed_pointers,
        layout_managed_windows=layout_managed_windows,
        concat_plans=concat_plans,
        body_plans=body_plans,
    )
    if any(
        change.pointer in {"/name", "/possessive"}
        and change.target_kind == "string"
        and effective_text_stage(change.translation, change.stage) > 0
        and change.translation.strip()
        and change.translation != change.original
        for change in ordered
    ):
        value["proper"] = True
    after = json.dumps(value, ensure_ascii=False, separators=(",", ":"))
    return source if before == after else after.encode("utf-8")


def _safe_tree_path(root: Path, relative: str) -> Path:
    path = PurePosixPath(relative)
    if path.is_absolute() or not path.parts or any(part in ("", ".", "..") for part in path.parts):
        raise ValueError(f"unsafe input path: {relative}")
    result = root.joinpath(*path.parts)
    if not result.resolve().is_relative_to(root.resolve()):
        raise ValueError(f"input path escapes tree: {relative}")
    return result


def _align(file, multiple: int = 16) -> None:
    padding = (-file.tell()) % multiple
    if padding:
        file.write(b"\0" * padding)


def pack_obb(tree: Path, metadata: dict[str, Any], output: Path) -> None:
    """Write a synthetic archive for format and packaging tests."""

    records = []
    seen = set()
    for item in metadata.get("extracted_files", []):
        safe_name = item.get("name")
        original_name = item.get("original_name")
        if not isinstance(safe_name, str) or not isinstance(original_name, str) or original_name in seen:
            raise ValueError("invalid or duplicate OBB metadata entry")
        seen.add(original_name)
        source = _safe_tree_path(tree, safe_name)
        if not source.is_file():
            raise ValueError(f"missing input file: {safe_name}")
        original = source.read_bytes()
        data = zlib.compress(original) if item.get("is_compressed") else original
        if len(data) == len(original):
            data = original
        records.append({
            "name": original_name,
            "name_bytes": original_name.encode("utf-8"),
            "data": data,
            "original_size": len(original),
        })

    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("wb") as file:
        file.write(b"AP_Pack!" + b"\0" * 8)
        for record in records:
            record["data_offset"] = file.tell()
            file.write(record["data"])
            _align(file)
        for record in records:
            record["name_offset"] = file.tell()
            file.write(record["name_bytes"])
        _align(file)
        table_offset = file.tell()
        for record in sorted(records, key=lambda item: item["name"]):
            file.write(struct.pack(
                "<IIIII",
                record["name_offset"],
                len(record["name_bytes"]),
                record["data_offset"],
                len(record["data"]),
                record["original_size"],
            ))
        size = file.tell()
        file.seek(8)
        file.write(struct.pack("<II", size, table_offset))


def _parse_obb_index(header, size, read_at) -> tuple[ObbIndexEntry, ...]:
    if len(header) < 16 or header[:8] != b"AP_Pack!":
        raise ValueError("invalid OBB signature")
    declared_size, table_offset = struct.unpack_from("<II", header, 8)
    if declared_size != size or not 16 <= table_offset <= size or (size - table_offset) % 20:
        raise ValueError("invalid OBB header or file table")
    table = read_at(table_offset, size - table_offset)
    if len(table) != size - table_offset:
        raise ValueError("truncated OBB file table")
    entries = []
    names = set()
    for name_offset, name_size, data_offset, packed_size, original_size in struct.iter_unpack("<IIIII", table):
        if name_offset + name_size > table_offset or data_offset + packed_size > size:
            raise ValueError("OBB entry exceeds file bounds")
        name_bytes = read_at(name_offset, name_size)
        if len(name_bytes) != name_size:
            raise ValueError("truncated OBB entry name")
        name = name_bytes.decode("utf-8")
        if name in names or PurePosixPath(name).is_absolute() or ".." in PurePosixPath(name).parts:
            raise ValueError(f"unsafe or duplicate OBB entry: {name}")
        names.add(name)
        entries.append(ObbIndexEntry(name, data_offset, packed_size, original_size))
    return tuple(entries)


def read_obb_index(path: Path) -> tuple[ObbIndexEntry, ...]:
    with path.open("rb") as stream:
        size = os.fstat(stream.fileno()).st_size

        def read_at(offset, count):
            stream.seek(offset)
            return stream.read(count)

        return _parse_obb_index(stream.read(16), size, read_at)


def read_obb_index_bytes(data: bytes) -> tuple[ObbIndexEntry, ...]:
    return _parse_obb_index(data[:16], len(data), lambda offset, count: data[offset:offset + count])


def read_obb(path: Path) -> dict[str, bytes]:
    data = path.read_bytes()
    files = {}
    for entry in read_obb_index_bytes(data):
        payload = data[entry.data_offset : entry.data_offset + entry.packed_size]
        if entry.compressed:
            payload = zlib.decompress(payload)
            if len(payload) != entry.original_size:
                raise ValueError(f"OBB size mismatch: {entry.name}")
        files[entry.name] = payload
    return files


def _resolve_import_changes(
    rows: Iterable[TranslationRow], source_root: Path,
) -> tuple[dict[str, _DocumentSpec], dict[str, list[Change]], list[str]]:
    rows_by_route: dict[str, list[TranslationRow]] = {}
    for row in rows:
        if not _is_synthetic_template_key(row.key):
            rows_by_route.setdefault(row.relative_path, []).append(row)
    specs = {relative: _document_for(relative) for relative in rows_by_route}
    document_specs = {spec.id: spec for spec in specs.values()}
    documents = {spec.id: _read_source_document(source_root, spec)[1] for spec in document_specs.values()}
    targets: dict[tuple[str, str, str], TranslationRow] = {}
    shadowed: list[str] = []
    for relative, route_rows in rows_by_route.items():
        spec = specs[relative]
        value = documents[spec.id]
        stitches = _indexed_stitch_names(source_root, spec) if spec.derived_main else ()
        for row in route_rows:
            display_name = spec.relative_path == "spirits.json" and row.key.endswith("_name")
            if display_name:
                path = ("spirits", row.key.removesuffix("_name"))
            else:
                number = _l_number(row.key)
                stitch = stitches[number] if number is not None and number < len(stitches) else None
                path = _resolve_row(value, row, spec, stitch, catalog_rows=route_rows)
            pointer = canonical_pointer(path)
            source = resolve_pointer(value, pointer)
            leaf = path[-1] if display_name else source
            if not isinstance(leaf, str) or leaf != row.original:
                raise ImportValidationError(f"original mismatch at {pointer}: source={leaf!r}, row={row.original!r}")
            target = (spec.id, pointer, "display-name" if display_name else "string")
            previous = targets.get(target)
            if previous is not None:
                previous_is_l = _l_number(previous.key) is not None
                if previous_is_l == (_l_number(row.key) is not None):
                    raise ImportValidationError(
                        f"duplicate target {spec.id}{pointer}: {previous.relative_path}::{previous.key} "
                        f"and {relative}::{row.key}"
                    )
                alias = previous if previous_is_l else row
                shadowed.append(f"{alias.relative_path}::{alias.key}")
                if not previous_is_l:
                    continue
            targets[target] = row

    changes_by_document: dict[str, list[Change]] = {}
    for (document_id, pointer, target_kind), row in targets.items():
        changes_by_document.setdefault(document_id, []).append(
            Change(pointer, row.original, row.translation, row.stage, target_kind)
        )
    return document_specs, changes_by_document, sorted(shadowed)
