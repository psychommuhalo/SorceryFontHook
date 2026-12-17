import os
import struct
import zlib
from dataclasses import dataclass
from pathlib import Path, PurePosixPath


@dataclass(frozen=True)
class ObbIndexEntry:
    name: str
    data_offset: int
    packed_size: int
    original_size: int

    @property
    def compressed(self) -> bool:
        return self.packed_size != self.original_size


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


def pack_obb(tree: Path, metadata: dict, output: Path) -> None:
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
        for record in records:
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
