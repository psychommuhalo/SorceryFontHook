from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import stat
import sys
import tempfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path, PurePosixPath
from typing import Any, Mapping
from urllib.parse import quote

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from packages.packager.build_contracts import _sha256_file, safe_relative
from packages.packager.incremental_tasks import ContentAddressedCache, localization_identity, materialize_task
from packages.packager.apply import ObbIndexEntry, read_obb_index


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


def _verify_payload_pair(decoded: bytes, packed: bytes, policy: str, member: str) -> None:
    if policy == "raw":
        valid = packed == decoded
    else:
        valid = _strict_zlib_decode(packed, f"packed payload for {member!r}") == decoded
    if not valid:
        raise ValueError(f"packed and decoded payload differ for {member!r}")


def _encoded_path(value: str) -> str:
    return quote(value, safe="/!$&'()+,-.;=@_~")


def _ordinal(value: str) -> bytes:
    return value.encode("utf-8")


def _paths_overlap(left: Path, right: Path) -> bool:
    return left == right or left.is_relative_to(right) or right.is_relative_to(left)


def _localized_files(localized_root: Path) -> list[tuple[str, str, Path]]:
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


def _verify_staged_file_set(root: Path, expected: dict[str, int]) -> None:
    actual = {
        path.relative_to(root).as_posix()
        for path in root.rglob("*")
        if path.is_file()
    }
    if actual != set(expected):
        raise ValueError("staged payload file set changed")
    for relative, size in expected.items():
        path = root.joinpath(*PurePosixPath(relative).parts)
        if path.stat().st_size != size:
            raise ValueError(f"staged payload verification failed: {relative}")


def _member_parts(context: PayloadContext, member: str) -> tuple[str, str, ObbIndexEntry]:
    safe = safe_relative(member, "localized member")
    if len(safe.parts) < 2:
        raise ValueError(f"localized member has no container: {member}")
    stem = safe.parts[0]
    entry_name = PurePosixPath(*safe.parts[1:]).as_posix()
    try:
        entry = context.entries[stem][entry_name]
    except KeyError as error:
        raise ValueError(f"localized entry {entry_name!r} is not in {stem}.obb") from error
    return stem, entry_name, entry


def prepare_payload(original_root: Path, members: tuple[str, ...]) -> PayloadContext:
    """Validate the game structures once and plan exact localized members."""

    original = _reject_reparse_components(original_root, "original root").resolve(strict=True)
    game_size, game_sha256 = _file_identity(original / "Sorcery!.exe")
    planned = tuple(sorted(members, key=_ordinal))
    if len(set(planned)) != len(planned):
        raise ValueError("localized payload members contain duplicates")
    targets: dict[str, set[str]] = {}
    for member in planned:
        safe = safe_relative(member, "localized member")
        if len(safe.parts) < 2:
            raise ValueError(f"localized member has no container: {member}")
        stem = safe.parts[0]
        targets.setdefault(stem, set()).add(PurePosixPath(*safe.parts[1:]).as_posix())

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
    context = PayloadContext(
        original,
        entries,
        planned,
        game_size,
        game_sha256,
        obbs,
        zlib_size,
        zlib_sha256,
        obb_stats,
    )
    return context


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
    targets: dict[str, list[str]] = {}
    for member in context.members:
        stem, entry_name, _ = _member_parts(context, member)
        targets.setdefault(stem, []).append(entry_name)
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

    planned = tuple(sorted(members, key=_ordinal))
    if len(set(planned)) != len(planned):
        raise ValueError("localized payload members contain duplicates")
    targets: dict[str, set[str]] = {}
    for member in planned:
        safe = safe_relative(member, "localized member")
        if len(safe.parts) < 2:
            raise ValueError(f"localized member has no container: {member}")
        stem = safe.parts[0]
        targets.setdefault(stem, set()).add(PurePosixPath(*safe.parts[1:]).as_posix())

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
        planned,
        game_size,
        game_sha256,
        obbs,
        zlib_size,
        zlib_sha256,
    )


def payload_member_inputs(context: PayloadContext, member: str) -> dict[str, object]:
    stem, entry_name, entry = _member_parts(context, member)
    if member not in context.members:
        raise ValueError(f"localized member was not planned: {member}")
    return {
        "entry": entry_name,
        "obb": f"{stem}.obb",
        "original_size": entry.original_size,
        "packed_size": entry.packed_size,
        "policy": "zlib" if entry.compressed else "raw",
        "zlib": zlib.ZLIB_VERSION if entry.compressed else None,
    }


def encode_payload_member(
    context: PayloadContext,
    member: str,
    decoded_path: Path,
    destination: Path,
) -> None:
    inputs = payload_member_inputs(context, member)
    decoded = Path(decoded_path).read_bytes()
    packed = zlib.compress(decoded, level=9) if inputs["policy"] == "zlib" else decoded
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(packed)


def write_payload_manifest(
    context: PayloadContext,
    records: tuple[Mapping[str, Any], ...],
    destination: Path,
) -> dict[str, object]:
    """Compose a fresh install manifest from verified cached member artifacts."""

    replacements: list[list[str]] = []
    seen: set[str] = set()
    for record in records:
        member = record.get("member")
        decoded_path = record.get("decoded")
        packed_path = record.get("packed")
        if not isinstance(member, str) or member in seen:
            raise ValueError("payload manifest member record is invalid")
        seen.add(member)
        stem, entry_name, _ = _member_parts(context, member)
        inputs = payload_member_inputs(context, member)
        decoded = Path(decoded_path).read_bytes()
        packed = Path(packed_path).read_bytes()
        policy = str(inputs["policy"])
        _verify_payload_pair(decoded, packed, policy, member)
        payload_relative = PurePosixPath(
            "localization", "payload", member + "." + policy
        ).as_posix()
        replacements.append(
            [
                "replace",
                f"{stem}.obb",
                _encoded_path(entry_name),
                _encoded_path(payload_relative),
                str(len(packed)),
                _sha256_bytes(packed),
                str(len(decoded)),
                _sha256_bytes(decoded),
                policy,
            ]
        )
    if seen != set(context.members):
        raise ValueError("payload manifest member set differs from the plan")
    lines = [
        ["schema", SCHEMA],
        ["release", str(RELEASE)],
        ["game", "Sorcery!.exe", str(context.game_size), context.game_sha256],
        ["zlib", "zlib1.dll", str(context.zlib_size), context.zlib_sha256],
    ]
    lines.extend(
        ["obb", name, str(size), digest]
        for name, (size, digest) in sorted(context.obbs.items())
    )
    lines.extend(sorted(replacements, key=lambda fields: (_ordinal(fields[1]), _ordinal(fields[2]))))
    encoded = "".join("\t".join(fields) + "\r\n" for fields in lines).encode("ascii")
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(encoded)
    return {
        "status": "verified",
        "release": RELEASE,
        "containers": len(context.obbs),
        "replacements": len(replacements),
        "manifest_sha256": _sha256_bytes(encoded),
    }


def verify_payload_source(context: PayloadContext) -> None:
    """Keep only the OBB prepare-to-publish race check required by replacement offsets."""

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


def build_locale_payload(
    original_root: Path | None, game_metadata: Path | None, members: Mapping[str, bytes],
) -> tuple[dict[str, bytes], dict[str, object]]:
    """Build the legacy update payload directly from rendered members."""
    if game_metadata is not None:
        context = prepare_payload_from_metadata(game_metadata, tuple(members))
    elif original_root is not None:
        context = prepare_payload(original_root, tuple(members))
    else:
        raise ValueError("original_root or game_metadata is required")

    def encode(member: str):
        stem, name, entry = _member_parts(context, member)
        decoded = members[member]
        policy = "zlib" if entry.compressed else "raw"
        data = zlib.compress(decoded, level=6) if entry.compressed else decoded
        path = f"localization/payload/{member}.{policy}"
        return path, data, [
            "replace", f"{stem}.obb", _encoded_path(name), _encoded_path(path),
            str(len(data)), _sha256_bytes(data), str(len(decoded)), _sha256_bytes(decoded), policy,
        ]

    headers = [
        ["schema", SCHEMA],
        ["release", str(RELEASE)],
        ["game", "Sorcery!.exe", str(context.game_size), context.game_sha256],
        ["zlib", "zlib1.dll", str(context.zlib_size), context.zlib_sha256],
        *[["obb", name, str(size), digest] for name, (size, digest) in sorted(context.obbs.items())],
    ]
    with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as pool:
        encoded = list(pool.map(encode, context.members))
    files = {path: data for path, data, _ in encoded}
    rows = sorted((record for _, _, record in encoded), key=lambda row: (_ordinal(row[1]), _ordinal(row[2])))
    manifest = "".join("\t".join(row) + "\r\n" for row in (*headers, *rows)).encode("ascii")
    files["localization/install.manifest"] = manifest
    verify_payload_source(context)
    return files, {
        "status": "verified",
        "release": RELEASE,
        "containers": len(context.obbs),
        "replacements": len(rows),
        "manifest_sha256": _sha256_bytes(manifest),
    }


def _project_cache_root(localized_root: Path) -> Path | None:
    for candidate in (localized_root, *localized_root.parents):
        if (candidate / "config" / "localization-build.toml").is_file():
            return candidate / ".generated" / "cache" / "localization-toolchain"
    return None


def build_payload(
    original_root: Path | None,
    localized_root: Path,
    output_root: Path,
    *,
    cache_root: Path | None = None,
    no_cache: bool = False,
    game_metadata: Path | None = None,
) -> dict[str, object]:
    """Validate all replacements against original OBB entries and publish atomically."""
    resolved_original: Path | None = None
    if game_metadata is None:
        if original_root is None:
            raise ValueError("original_root or game_metadata is required")
        resolved_original = _reject_reparse_components(original_root, "original root").resolve(
            strict=True
        )
    localized_root = _reject_reparse_components(localized_root, "localized root").resolve(
        strict=True
    )
    output_root = _reject_reparse_components(output_root, "output root").resolve(
        strict=False
    )
    if (
        (resolved_original is not None and _paths_overlap(output_root, resolved_original))
        or _paths_overlap(output_root, localized_root)
    ):
        raise ValueError("output directory overlaps an input root")
    if output_root.exists():
        raise ValueError(f"output directory already exists: {output_root}")
    cache = None
    if cache_root is None:
        cache_root = _project_cache_root(localized_root)
    if cache_root is not None:
        cache_path = _reject_reparse_components(cache_root, "cache root").resolve(strict=False)
        if (
            (
                resolved_original is not None
                and (cache_path == resolved_original or resolved_original.is_relative_to(cache_path))
            )
            or _paths_overlap(cache_path, localized_root)
        ):
            raise ValueError("cache directory overlaps an input root")
        cache = ContentAddressedCache(cache_path, "obb-payload-v1")

    localized_files = _localized_files(localized_root)
    planned_members = tuple(f"{stem}/{entry_name}" for stem, entry_name, _ in localized_files)
    if game_metadata is not None:
        context = prepare_payload_from_metadata(game_metadata, planned_members)
    else:
        assert resolved_original is not None
        context = prepare_payload(resolved_original, planned_members)
    obb_entries = context.entries
    localization = localization_identity(localized_root)

    output_root.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(
        tempfile.mkdtemp(prefix=f".{output_root.name}.staging-", dir=output_root.parent)
    )
    publish = staging / "publish"
    publish.mkdir()

    def build_member(localized_file):
        stem, entry_name, source = localized_file
        entry = obb_entries[stem][entry_name]
        decoded = source.read_bytes()
        policy = "zlib" if entry.compressed else "raw"
        payload_relative = f"localization/payload/{stem}/{entry_name}.{policy}"
        payload_parts = PurePosixPath(payload_relative).parts
        payload_path = publish.joinpath(*payload_parts)
        decoded_hash = _sha256_bytes(decoded)

        def write_member(staging: Path) -> None:
            packed = zlib.compress(decoded, level=6) if entry.compressed else decoded
            staged_path = staging.joinpath(*payload_parts)
            staged_path.parent.mkdir(parents=True, exist_ok=True)
            staged_path.write_bytes(packed)

        if cache is None:
            write_member(publish)
            hit = None
        else:
            result = cache.run(
                "obb-member",
                {
                    "adapter": "sorcery-obb-member/v2",
                    "decoded_sha256": decoded_hash,
                    "entry": entry_name,
                    "obb": f"{stem}.obb",
                    "policy": policy,
                    "zlib": zlib.ZLIB_VERSION if entry.compressed else None,
                },
                write_member,
                no_cache=no_cache,
            )
            materialize_task(result, publish)
            hit = result.hit
        packed_size = payload_path.stat().st_size
        packed_hash = _sha256_file(payload_path).upper()
        return payload_relative, packed_size, hit, [
            "replace",
            f"{stem}.obb",
            _encoded_path(entry_name),
            _encoded_path(payload_relative),
            str(packed_size),
            packed_hash,
            str(len(decoded)),
            decoded_hash,
            policy,
        ]

    expected_files: dict[str, int] = {}
    replacements: list[list[str]] = []
    cache_hits = 0
    cache_misses = 0
    try:
        with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as executor:
            for relative, size, hit, record in executor.map(build_member, localized_files):
                expected_files[relative] = size
                replacements.append(record)
                cache_hits += hit is True
                cache_misses += hit is False

        lines = [
            ["schema", SCHEMA],
            ["release", str(RELEASE)],
            ["game", "Sorcery!.exe", str(context.game_size), context.game_sha256],
            ["zlib", "zlib1.dll", str(context.zlib_size), context.zlib_sha256],
        ]
        lines.extend(
            ["obb", name, str(size), digest]
            for name, (size, digest) in sorted(context.obbs.items())
        )
        lines.extend(
            sorted(replacements, key=lambda fields: (_ordinal(fields[1]), _ordinal(fields[2])))
        )
        manifest = "".join("\t".join(fields) + "\r\n" for fields in lines).encode("ascii")
        manifest_relative = "localization/install.manifest"
        manifest_path = publish / "localization" / "install.manifest"
        manifest_path.parent.mkdir(parents=True, exist_ok=True)
        manifest_path.write_bytes(manifest)
        manifest_hash = _sha256_bytes(manifest)
        expected_files[manifest_relative] = len(manifest)

        _verify_staged_file_set(publish, expected_files)
        verify_payload_source(context)
        os.replace(publish, output_root)
        return {
            "status": "verified",
            "release": RELEASE,
            "containers": len(context.obbs),
            "replacements": len(replacements),
            "manifest_sha256": manifest_hash,
            "authoritative_localization": localization.manifest(),
            "cache": {
                "hits": cache_hits,
                "misses": cache_misses,
                "schema": "obb-payload-v1" if cache is not None else None,
            },
        }
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def _main() -> int:
    parser = argparse.ArgumentParser(
        description="Build a verified Sorcery! localization install payload."
    )
    parser.add_argument("original_root", type=Path)
    parser.add_argument("localized_root", type=Path)
    parser.add_argument("output_root", type=Path)
    parser.add_argument("--cache-root", type=Path)
    parser.add_argument("--no-cache", action="store_true")
    arguments = parser.parse_args()
    report = build_payload(
        arguments.original_root,
        arguments.localized_root,
        arguments.output_root,
        cache_root=arguments.cache_root,
        no_cache=arguments.no_cache,
    )
    print(json.dumps(report, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(_main())
