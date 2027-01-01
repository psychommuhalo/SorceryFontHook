from __future__ import annotations

import os
import re
import shutil
import struct
import zlib
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import Any, BinaryIO


class ImportValidationError(ValueError):
    pass


def child_pointer(pointer: str, token: str | int) -> str:
    return pointer + "/" + str(token).replace("~", "~0").replace("/", "~1")


def canonical_pointer(tokens: Sequence[str | int]) -> str:
    return "".join(child_pointer("", token) for token in tokens)


def _pointer_tokens(pointer: str) -> tuple[str, ...]:
    if pointer == "":
        return ()
    if not isinstance(pointer, str) or not pointer.startswith("/"):
        raise ImportValidationError(f"non-canonical JSON pointer: {pointer!r}")
    if re.search(r"~(?![01])", pointer):
        raise ImportValidationError(f"invalid JSON pointer escape: {pointer!r}")
    return tuple(token.replace("~1", "/").replace("~0", "~") for token in pointer[1:].split("/"))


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


def safe_relative(value: str, label: str) -> PurePosixPath:
    path = PurePosixPath(value)
    if (
        not value or "\\" in value or "\0" in value or path.is_absolute()
        or not path.parts or ".." in path.parts or ":" in path.parts[0]
    ):
        raise ValueError(f"unsafe {label}: {value!r}")
    return path


@dataclass(frozen=True)
class ObbIndexEntry:
    name: str
    data_offset: int
    packed_size: int
    original_size: int

    @property
    def compressed(self) -> bool:
        return self.packed_size != self.original_size


def read_obb_index(path: Path) -> tuple[ObbIndexEntry, ...]:
    with path.open("rb") as stream:
        return _read_obb_index(stream)


def _read_obb_index(stream: BinaryIO) -> tuple[ObbIndexEntry, ...]:
    def read_at(offset: int, count: int) -> bytes:
        stream.seek(offset)
        return stream.read(count)

    size = stream.seek(0, os.SEEK_END)
    header = read_at(0, 16)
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


def read_obb_member(archive: Path | BinaryIO, entry_or_name: ObbIndexEntry | str) -> bytes:
    """Read one member. Pass an index entry to reuse an open stream without rescanning."""
    if isinstance(archive, Path):
        with archive.open("rb") as stream:
            return read_obb_member(stream, entry_or_name)

    if isinstance(entry_or_name, str):
        entries = {item.name: item for item in _read_obb_index(archive)}
        entry = entries[entry_or_name]
    else:
        entry = entry_or_name
    archive.seek(entry.data_offset)
    data = archive.read(entry.packed_size)
    if entry.compressed:
        try:
            data = zlib.decompress(data)
        except zlib.error as error:
            raise ValueError(f"{entry.name}: {error}") from error
    if len(data) != entry.original_size:
        raise ValueError(f"{entry.name}: OBB size mismatch")
    return data


def atomic_publish_dir(staged: Path, output: Path) -> None:
    """Replace the output tree, restoring it if installing the staged tree fails."""
    previous = output.with_name(f".{output.name}.previous")
    exists = output.exists()
    if output.is_symlink() or (exists and not output.is_dir()) or os.path.lexists(previous):
        raise ValueError(f"invalid package output directory: {output}")
    if not exists:
        staged.replace(output)
        return

    output.replace(previous)
    try:
        staged.replace(output)
    except BaseException:
        previous.replace(output)
        raise
    shutil.rmtree(previous)
