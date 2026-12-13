from __future__ import annotations

import hashlib
import json
import os
import stat
import zlib
from dataclasses import dataclass, field
from pathlib import Path, PurePosixPath
from typing import Mapping

from .apply import ObbIndexEntry, read_obb_index
from .build_contracts import _sha256_file, safe_relative


SCHEMA = "sorcery-font-hook-obb-install/v1"
GAME_METADATA_SCHEMA = "sorcery-game-metadata/v1"
RELEASE = 1


@dataclass(frozen=True)
class PayloadContext:
    original_root: Path | None
    entries: dict[str, dict[str, ObbIndexEntry]]
    members: tuple[str, ...]
    game_size: int
    game_sha256: str
    obbs: dict[str, tuple[int, str]]
    zlib_size: int
    zlib_sha256: str
    obb_stats: dict[str, tuple[int, int, int, int, int]] = field(default_factory=dict)


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().upper()


def _is_reparse_point(path: Path) -> bool:
    metadata = os.lstat(path)
    attributes = getattr(metadata, "st_file_attributes", 0)
    return stat.S_ISLNK(metadata.st_mode) or bool(attributes & 0x400)


def _reject_reparse_components(path: Path, label: str) -> Path:
    absolute = Path(os.path.abspath(path))
    current = Path(absolute.anchor)
    for part in absolute.parts[1:]:
        current /= part
        try:
            if _is_reparse_point(current):
                raise ValueError(f"{label} contains a reparse point: {current}")
        except FileNotFoundError:
            break
    return absolute


def _file_identity(path: Path) -> tuple[int, str]:
    _reject_reparse_components(path, "source path")
    if not path.is_file():
        raise ValueError(f"required file is missing: {path.name}")
    return path.stat().st_size, _sha256_file(path).upper()


def _obb_stamp(path: Path) -> tuple[int, int, int, int, int]:
    metadata = path.stat()
    return (metadata.st_dev, metadata.st_ino, metadata.st_size,
            metadata.st_mtime_ns, metadata.st_ctime_ns)


def _verify_unchanged(path: Path, expected_size: int, expected_hash: str) -> None:
    try:
        actual_size, actual_hash = _file_identity(path)
        if actual_size != expected_size or actual_hash != expected_hash:
            raise ValueError("size or SHA-256 differs from the prepared source")
    except ValueError as exc:
        raise ValueError(f"{path.name} changed after validation: {exc}") from exc


def _strict_zlib_decode(packed: bytes, label: str) -> bytes:
    decompressor = zlib.decompressobj()
    try:
        decoded = decompressor.decompress(packed) + decompressor.flush()
    except zlib.error as exc:
        raise ValueError(f"{label} has invalid zlib data") from exc
    if not decompressor.eof or decompressor.unused_data or decompressor.unconsumed_tail:
        raise ValueError(f"{label} has invalid zlib framing")
    return decoded


def _verify_target_entry(stream, entry: ObbIndexEntry, obb_name: str) -> None:
    if not entry.compressed:
        return
    stream.seek(entry.data_offset)
    packed = stream.read(entry.packed_size)
    decoded = _strict_zlib_decode(packed, f"target entry {entry.name!r} in {obb_name}")
    if len(decoded) != entry.original_size:
        raise ValueError(
            f"target entry {entry.name!r} in {obb_name} has invalid decoded size"
        )


def _ordinal(value: str) -> bytes:
    return value.encode("utf-8")


def _localized_files(localized_root: Path) -> list[tuple[str, str, Path]]:
    _reject_reparse_components(localized_root, "localized root")
    records: list[tuple[str, str, Path]] = []
    collisions: dict[str, str] = {}

    def visit(directory: Path) -> None:
        with os.scandir(directory) as iterator:
            children = sorted(iterator, key=lambda item: _ordinal(item.name))
        for child in children:
            path = Path(child.path)
            if _is_reparse_point(path):
                raise ValueError(f"localized resource contains a reparse point: {path}")
            if child.is_dir(follow_symlinks=False):
                visit(path)
                continue
            if not child.is_file(follow_symlinks=False):
                raise ValueError(f"localized resource is not a regular file: {path}")
            add_file(path)

    def add_file(path: Path) -> None:
        relative = path.relative_to(localized_root).as_posix()
        safe = safe_relative(relative, "localized resource path")
        if len(safe.parts) < 2:
            raise ValueError(f"localized resource has no container: {relative}")
        entry = PurePosixPath(*safe.parts[1:]).as_posix()
        key = relative.casefold()
        other = collisions.setdefault(key, relative)
        if other != relative:
            raise ValueError(f"case-colliding Windows paths: {other!r} and {relative!r}")
        records.append((safe.parts[0], entry, path))

    visit(localized_root)
    records.sort(key=lambda item: _ordinal(f"{item[0]}/{item[1]}"))
    return records


def _entry_map(entries: tuple[ObbIndexEntry, ...], obb_name: str) -> dict[str, ObbIndexEntry]:
    result: dict[str, ObbIndexEntry] = {}
    for entry in entries:
        safe_name = safe_relative(entry.name, f"entry in {obb_name}").as_posix()
        if safe_name in result:
            raise ValueError(f"duplicate OBB entry in {obb_name}: {safe_name}")
        result[safe_name] = entry
    return result


def _member_targets(members: tuple[str, ...]) -> dict[str, set[str]]:
    if len(set(members)) != len(members):
        raise ValueError("localized payload members contain duplicates")
    targets: dict[str, set[str]] = {}
    for member in members:
        safe = safe_relative(member, "localized member")
        if len(safe.parts) < 2:
            raise ValueError(f"localized member has no container: {member}")
        stem = safe.parts[0]
        targets.setdefault(stem, set()).add(PurePosixPath(*safe.parts[1:]).as_posix())
    return targets


def prepare_payload(original_root: Path, members: tuple[str, ...]) -> PayloadContext:
    """Validate original game files and exact localized members for the overlay."""

    original = _reject_reparse_components(original_root, "original root").resolve(strict=True)
    game_size, game_sha256 = _file_identity(original / "Sorcery!.exe")
    targets = _member_targets(members)
    entries: dict[str, dict[str, ObbIndexEntry]] = {}
    obbs: dict[str, tuple[int, str]] = {}
    obb_stats = {}
    for stem in sorted(targets, key=_ordinal):
        obb_name = f"{stem}.obb"
        path = _reject_reparse_components(original / obb_name, "source path")
        if not path.is_file():
            raise ValueError(f"required file is missing: {path.name}")
        before = _obb_stamp(path)
        entry_map = _entry_map(read_obb_index(path), obb_name)
        with path.open("rb") as stream:
            for entry_name in sorted(targets[stem]):
                entry = entry_map.get(entry_name)
                if entry is None:
                    raise ValueError(f"localized entry {entry_name!r} is not in {obb_name}")
                _verify_target_entry(stream, entry, obb_name)
        entries[stem] = entry_map
        obbs[obb_name] = (path.stat().st_size, _sha256_file(path).upper())
        if _obb_stamp(path) != before:
            raise ValueError(f"{obb_name} changed during validation")
        obb_stats[obb_name] = before
    zlib_size, zlib_sha256 = _file_identity(original / "zlib1.dll")
    return PayloadContext(
        original,
        entries,
        tuple(sorted(members, key=_ordinal)),
        game_size,
        game_sha256,
        obbs,
        zlib_size,
        zlib_sha256,
        obb_stats,
    )


def _metadata_file_identity(record: object, label: str) -> tuple[int, str]:
    if not isinstance(record, Mapping):
        raise ValueError(f"game metadata {label} is invalid")
    size = record.get("size")
    digest = record.get("sha256")
    if isinstance(size, bool) or not isinstance(size, int) or size < 0:
        raise ValueError(f"game metadata {label}.size is invalid")
    if (
        not isinstance(digest, str)
        or len(digest) != 64
        or any(ch not in "0123456789abcdefABCDEF" for ch in digest)
    ):
        raise ValueError(f"game metadata {label}.sha256 is invalid")
    return size, digest.upper()


def export_game_metadata(original_root: Path, members: tuple[str, ...]) -> dict[str, object]:
    """Export minimal verified game and OBB member metadata for cloud locale builds."""

    context = prepare_payload(original_root, members)
    targets = _member_targets(context.members)
    obbs_payload: dict[str, object] = {}
    for stem in sorted(targets, key=_ordinal):
        obb_name = f"{stem}.obb"
        size, digest = context.obbs[obb_name]
        entry_records = {}
        for entry_name in sorted(targets[stem], key=_ordinal):
            entry = context.entries[stem][entry_name]
            entry_records[entry_name] = {
                "original_size": entry.original_size,
                "packed_size": entry.packed_size,
            }
        obbs_payload[obb_name] = {
            "size": size,
            "sha256": digest,
            "entries": entry_records,
        }
    return {
        "schema": GAME_METADATA_SCHEMA,
        "game": {"name": "Sorcery!.exe", "size": context.game_size, "sha256": context.game_sha256},
        "zlib": {"name": "zlib1.dll", "size": context.zlib_size, "sha256": context.zlib_sha256},
        "obbs": obbs_payload,
    }


def prepare_payload_from_metadata(metadata_path: Path, members: tuple[str, ...]) -> PayloadContext:
    """Plan exact localized members from frozen verified game metadata without raw OBB files."""

    resolved_path = _reject_reparse_components(metadata_path, "game metadata").resolve(strict=True)
    if not resolved_path.is_file():
        raise ValueError(f"game metadata is not a file: {resolved_path}")
    data = json.loads(resolved_path.read_text(encoding="utf-8"))
    if not isinstance(data, Mapping) or data.get("schema") != GAME_METADATA_SCHEMA:
        raise ValueError(f"unsupported game metadata schema: {resolved_path}")
    game_size, game_sha256 = _metadata_file_identity(data.get("game"), "game")
    zlib_size, zlib_sha256 = _metadata_file_identity(data.get("zlib"), "zlib")
    raw_obbs = data.get("obbs")
    if not isinstance(raw_obbs, Mapping):
        raise ValueError("game metadata obbs table is invalid")

    targets = _member_targets(members)

    entries: dict[str, dict[str, ObbIndexEntry]] = {}
    obbs: dict[str, tuple[int, str]] = {}
    for stem in sorted(targets, key=_ordinal):
        obb_name = f"{stem}.obb"
        obb_record = raw_obbs.get(obb_name)
        obb_size, obb_sha256 = _metadata_file_identity(obb_record, f"obbs.{obb_name}")
        raw_entries = obb_record.get("entries") if isinstance(obb_record, Mapping) else None
        if not isinstance(raw_entries, Mapping):
            raise ValueError(f"game metadata entries missing for {obb_name}")
        entry_map: dict[str, ObbIndexEntry] = {}
        for entry_name in sorted(targets[stem], key=_ordinal):
            item = raw_entries.get(entry_name)
            if not isinstance(item, Mapping):
                raise ValueError(f"localized entry {entry_name!r} is not in {obb_name} metadata")
            orig = item.get("original_size")
            packed = item.get("packed_size")
            if (
                isinstance(orig, bool) or not isinstance(orig, int) or orig < 0
                or isinstance(packed, bool) or not isinstance(packed, int) or packed < 0
            ):
                raise ValueError(f"game metadata sizes invalid for {obb_name}:{entry_name}")
            entry_map[entry_name] = ObbIndexEntry(
                name=entry_name,
                data_offset=0,
                packed_size=packed,
                original_size=orig,
            )
        entries[stem] = entry_map
        obbs[obb_name] = (obb_size, obb_sha256)
    return PayloadContext(
        None,
        entries,
        tuple(sorted(members, key=_ordinal)),
        game_size,
        game_sha256,
        obbs,
        zlib_size,
        zlib_sha256,
    )


def verify_payload_source(context: PayloadContext) -> None:
    """Recheck original OBB identities if their file state changed during packaging."""

    if context.original_root is None:
        return
    for obb_name, (size, digest) in sorted(context.obbs.items()):
        path = context.original_root / obb_name
        before = context.obb_stats.get(obb_name)
        try:
            current = _obb_stamp(_reject_reparse_components(path, "source path"))
        except (OSError, ValueError):
            current = None
        if current is None or before != current:
            _verify_unchanged(path, size, digest)
