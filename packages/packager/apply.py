from __future__ import annotations

from .story_io import Change, join_story, split_story

import copy
import hashlib
import json
import os
import shutil
import struct
import tempfile
import zlib
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import AbstractSet, Any, Iterable, Mapping

from .primitives import _pointer_tokens, child_pointer
from .core import (
    ImportValidationError,
    TranslationRow,
    TranslationSnapshot,
    _DocumentSpec,
    _container_record,
    _document_entry_names,
    _document_for,
    _html_blocks,
    _indexed_stitch_names,
    _is_synthetic_template_key,
    _l_number,
    _parse_json_bytes,
    _read_source_document,
    _resolve_row,
    _snapshot_digest,
    canonical_pointer,
    effective_text_stage,
    load_translation_rows,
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
    entries: Iterable[Mapping[str, Any]], rows: Mapping[tuple[str, str, str] | tuple[str, str], Any]
) -> frozenset[str]:
    return frozenset(
        entry["json_pointer"]
        for entry in entries
        if entry.get("target_kind") == "concat-layout"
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
    if has_published_string:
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
) -> bytes:
    source = source_path.read_bytes()
    value = _parse_json_bytes(source, str(source_path))
    before = json.dumps(value, ensure_ascii=False, separators=(",", ":"))
    ordered = tuple(changes)
    apply_changes(
        value, ordered,
        layout_managed_pointers=layout_managed_pointers,
        layout_managed_windows=layout_managed_windows,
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


def _packed_data(path: Path, compressed: bool, *, preserve_json_bytes: bool) -> tuple[bytes, int]:
    data = path.read_bytes()
    if not preserve_json_bytes and path.suffix.lower() == ".json":
        data = json.dumps(
            json.loads(data.decode("utf-8")), ensure_ascii=False, separators=(",", ":")
        ).encode("utf-8")
    original_size = len(data)
    if compressed:
        encoded = zlib.compress(data, zlib.Z_BEST_COMPRESSION)
        if len(encoded) != original_size:
            return encoded, original_size
    return data, original_size


def pack_obb(
    tree: Path, metadata: dict[str, Any], output: Path, *, preserve_json_names: AbstractSet[str] = frozenset(),
) -> None:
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
        data, original_size = _packed_data(
            source, bool(item.get("is_compressed")), preserve_json_bytes=original_name in preserve_json_names,
        )
        records.append({
            "name": original_name,
            "name_bytes": original_name.encode("utf-8"),
            "data": data,
            "original_size": original_size,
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


def _read_obb_index(data: bytes) -> tuple[ObbIndexEntry, ...]:
    return _parse_obb_index(data[:16], len(data), lambda offset, count: data[offset:offset + count])


def read_obb_index(path: Path) -> tuple[ObbIndexEntry, ...]:
    with path.open("rb") as stream:
        size = os.fstat(stream.fileno()).st_size

        def read_at(offset, count):
            stream.seek(offset)
            return stream.read(count)

        return _parse_obb_index(stream.read(16), size, read_at)


def read_obb_index_bytes(data: bytes) -> tuple[ObbIndexEntry, ...]:
    return _read_obb_index(data)


def read_obb(path: Path) -> dict[str, bytes]:
    data = path.read_bytes()
    files = {}
    for entry in _read_obb_index(data):
        name = entry.name
        packed_size = entry.packed_size
        original_size = entry.original_size
        data_offset = entry.data_offset
        payload = data[data_offset : data_offset + packed_size]
        if packed_size != original_size:
            payload = zlib.decompress(payload)
            if len(payload) != original_size:
                raise ValueError(f"OBB size mismatch: {name}")
        files[name] = payload
    return files


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as file:
        for chunk in iter(lambda: file.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _write_json(path: Path, value: Any) -> None:
    path.write_text(
        json.dumps(value, ensure_ascii=False, separators=(",", ":")),
        encoding="utf-8",
        newline="",
    )


def _verify_tree(
    files: dict[str, bytes], tree: Path, metadata: dict[str, Any], *, preserve_json_names: AbstractSet[str],
) -> None:
    expected_names = {item["original_name"] for item in metadata["extracted_files"]}
    if set(files) != expected_names:
        raise ValueError("repacked OBB file set changed")
    for item in metadata["extracted_files"]:
        source = _safe_tree_path(tree, item["name"])
        name = item["original_name"]
        actual = files[name]
        if name not in preserve_json_names and source.suffix.lower() == ".json":
            if json.loads(actual) != json.loads(source.read_bytes()):
                raise ValueError(f"repacked JSON mismatch: {item['original_name']}")
        elif actual != source.read_bytes():
            raise ValueError(f"repacked file mismatch: {item['original_name']}")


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


def run_import(
    translations_root: Path,
    source_root: Path,
    obb_root: Path,
    output_dir: Path,
    *,
    snapshot: TranslationSnapshot | None = None,
) -> dict[str, Any]:
    """Resolve ordinary source rows and publish verified localized OBBs."""
    translations_root = translations_root.resolve(strict=True)
    source_root = source_root.resolve(strict=True)
    obb_root = obb_root.resolve(strict=True)
    output_dir = output_dir.resolve(strict=False)
    if output_dir.exists():
        raise ValueError(f"output directory already exists: {output_dir}")
    for source_obb in obb_root.glob("*.obb"):
        if output_dir == source_obb.resolve():
            raise ValueError("output cannot replace a source OBB")

    if snapshot is None:
        rows = load_translation_rows(translations_root)
    else:
        rows = snapshot.rows
        if snapshot.canonical_sha256 != _snapshot_digest(rows, snapshot.relative_paths):
            raise ImportValidationError("import snapshot digest mismatch")
        identities = [row.exact_identity for row in rows]
        if identities != sorted(set(identities)) or any(
            row.relative_path not in snapshot.relative_paths for row in rows
        ):
            raise ImportValidationError("import snapshot rows must have unique, canonical and declared identities")
    documents, changes_by_document, shadowed = _resolve_import_changes(rows, source_root)
    container_targets: dict[str, set[str]] = {}
    for spec in documents.values():
        container_targets.setdefault(spec.container, set()).update(_document_entry_names(spec, source_root))
    containers = [
        _container_record(container, obb_root, source_root=source_root,
                          target_names=tuple(sorted(names)), validate_structure=True)
        for container, names in sorted(container_targets.items())
    ]
    target_count = sum(map(len, changes_by_document.values()))

    output_dir.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix=f".{output_dir.name}.staging-", dir=output_dir.parent))
    publish = staging / "publish"
    publish.mkdir()
    applied = preserved = cleared = display_name_rows = 0
    containers_report = []
    try:
        for container in containers:
            tree = staging / container["source_tree"]
            shutil.copytree(source_root / container["source_tree"], tree)
            document_count = 0
            for document in sorted(documents.values(), key=lambda spec: spec.id):
                if document.container != container["id"]:
                    continue
                changes = changes_by_document[document.id]
                for change in changes:
                    if change.target_kind == "display-name":
                        display_name_rows += 1
                    elif effective_text_stage(change.translation, change.stage) <= 0:
                        preserved += 1
                    else:
                        applied += 1
                        cleared += change.translation == ""

                document_path = tree.joinpath(*PurePosixPath(document.relative_path).parts)
                if document.derived_main and document.derived_inkcontent:
                    main_path = tree / document.derived_main
                    ink_path = tree / document.derived_inkcontent
                    main = json.loads(main_path.read_bytes())
                    reference = join_story(main, ink_path.read_bytes())
                    apply_changes(reference, changes)
                    rebuilt_main, rebuilt_ink = split_story(reference, main["indexed-content"])
                    _write_json(main_path, rebuilt_main)
                    ink_path.write_bytes(rebuilt_ink)
                    _write_json(document_path, reference)
                elif document.adapter == "html-blocks":
                    text = document_path.read_bytes().decode("utf-8")
                    document_path.write_bytes(_apply_html_blocks(text, changes).encode("utf-8"))
                elif document.adapter == "fight-scenes":
                    document_path.write_bytes(_apply_fight_scene(document_path, changes))
                else:
                    value = json.loads(document_path.read_bytes())
                    apply_changes(value, changes)
                    _write_json(document_path, value)
                document_count += 1

            metadata_path = tree / "repack_metadata.json"
            metadata = json.loads(metadata_path.read_bytes())
            fight_members = set()
            if container["id"] in {"s1-data", "s2-data"}:
                fight_members = {
                    item["original_name"] for item in metadata["extracted_files"]
                    if PurePosixPath(item["name"]).parent == PurePosixPath("FightScenes")
                    and PurePosixPath(item["name"]).suffix == ".json"
                }
            localized_name = Path(container["source_obb"]).stem + ".localized.obb"
            localized_obb = publish / localized_name
            pack_obb(tree, metadata, localized_obb, preserve_json_names=fight_members)
            packed_files = read_obb(localized_obb)
            _verify_tree(packed_files, tree, metadata, preserve_json_names=fight_members)
            containers_report.append({
                "source": container["source_obb"],
                "source_sha256": container.get("source_obb_sha256"),
                "output": localized_name,
                "output_sha256": _sha256(localized_obb),
                "files": len(packed_files),
                "documents": document_count,
            })

        report = {
            "status": "verified",
            "rows": len(rows),
            "targets": target_count,
            "applied": applied,
            "preserved": preserved,
            "intentionally_cleared": cleared,
            "display_name_rows": display_name_rows,
            "shadowed": shadowed,
            "containers": containers_report,
        }
        (publish / "localization-import-report.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )
        (publish / "localization-import-report.txt").write_text(
            f"status=verified\nrows={len(rows)}\ntargets={target_count}\n"
            f"applied={applied}\npreserved={preserved}\ncleared={cleared}\n"
            f"display_name_rows={display_name_rows}\n",
            encoding="utf-8",
        )
        os.replace(publish, output_dir)
        return report
    finally:
        shutil.rmtree(staging, ignore_errors=True)
