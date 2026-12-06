from __future__ import annotations

import hashlib
import json
import tempfile
from collections import defaultdict
from collections.abc import Mapping
from pathlib import Path, PurePosixPath
from typing import Any, Sequence

from packages.packager.core import _parse_json_bytes, load_translation_snapshot
from .context_sanitize import sanitize_context
from packages.packager.primitives import ImportValidationError, exact_identity as primitive_identity
from packages.packager.registry_v3 import registry_branch_flush_windows
from .review_context import translator_context
from .review_index_schema import validate_review_index


SCHEMA = "sorcery-paratranz-exchange/v1"
# ParaTranz's hard per-file ceiling is 20 MB.  Keep the normal exchange below
# that ceiling so platform-side metadata or newline normalization cannot push
# a valid local payload over the limit.
DEFAULT_MAX_BYTES = 19_000_000
MAX_UPLOAD_BYTES = 20_000_000
SORCERY2_ROUTE = "Sorcery2/Sorcery2.csv.json"
TEMPLATE_SUFFIXES = (".__template__", ".__body_template__", ".__postpositive_template__")
_ROW_FIELDS = ("key", "original", "translation", "stage", "context")
_ROW_FIELD_SET = frozenset(_ROW_FIELDS)
_REQUIRED_ROW_FIELDS = frozenset(("key", "original", "translation", "stage"))


def _safe_relative(value: str, label: str) -> PurePosixPath:
    if not value or "\\" in value or (len(value) >= 2 and value[1] == ":"):
        raise ImportValidationError(f"unsafe {label}: {value!r}")
    path = PurePosixPath(value)
    if path.is_absolute() or ".." in path.parts:
        raise ImportValidationError(f"unsafe {label}: {value!r}")
    raw_parts = value.split("/")
    if (
        any(part.endswith((".", " ")) for part in raw_parts)
        or path.as_posix() != value
    ):
        raise ImportValidationError(f"non-canonical {label}: {value!r}")
    return path


def _path_under(root: Path, relative: str, label: str) -> Path:
    posix_path = _safe_relative(relative, label)
    candidate = root.joinpath(*posix_path.parts)
    if not candidate.resolve(strict=False).is_relative_to(root.resolve(strict=False)):
        raise ImportValidationError(f"unsafe {label}: {relative!r}")
    return candidate


def _read_json(path: Path, label: str) -> Any:
    try:
        return _parse_json_bytes(path.read_bytes(), label)
    except OSError as exc:
        raise ImportValidationError(f"cannot read {label}: {exc}") from exc


def _load_registry_paths(registry_path: Path) -> tuple[str, ...]:
    registry = _read_json(registry_path, str(registry_path))
    if not isinstance(registry, dict):
        raise ImportValidationError("localization registry root must be an object")
    paths = registry.get("translation_paths")
    if not isinstance(paths, list) or not all(isinstance(path, str) for path in paths):
        raise ImportValidationError(
            "localization registry translation_paths must be an array of strings"
        )
    if len(paths) != len(set(paths)):
        raise ImportValidationError("duplicate path in registry translation_paths")
    casefolded_paths: dict[str, str] = {}
    for path in paths:
        _safe_relative(path, "registry translation path")
        casefolded = path.casefold()
        previous = casefolded_paths.get(casefolded)
        if previous is not None:
            raise ImportValidationError(
                f"ParaTranz path collision (Windows case-insensitive): "
                f"{previous!r} <> {path!r}"
            )
        casefolded_paths[casefolded] = path
    return tuple(paths)


def _ensure_fresh_output(output_dir: Path, inputs: Sequence[Path]) -> None:
    output = output_dir.resolve(strict=False)
    if output_dir.exists():
        raise ImportValidationError(f"output already exists: {output_dir}")
    for input_path in inputs:
        source = input_path.resolve(strict=False)
        if output.is_relative_to(source) or source.is_relative_to(output):
            raise ImportValidationError(
                f"output overlaps an input: {output_dir} <> {input_path}"
            )


def _load_array(
    path: Path,
    label: str,
    *,
    normalize_unknown: bool = False,
) -> list[dict[str, Any]]:
    value = _read_json(path, label)
    if not isinstance(value, list):
        raise ImportValidationError(f"ParaTranz JSON must be an array: {label}")
    if not all(isinstance(row, dict) for row in value):
        raise ImportValidationError(f"ParaTranz row must be an object: {label}")
    normalized: list[dict[str, Any]] = []
    for index, row in enumerate(value):
        row_label = f"{label}[{index}]"
        unknown = set(row) - _ROW_FIELD_SET
        if unknown and not normalize_unknown:
            raise ImportValidationError(
                f"unknown fields in {row_label}: {sorted(unknown)}"
            )
        missing = _REQUIRED_ROW_FIELDS - set(row)
        if missing:
            raise ImportValidationError(
                f"missing fields in {row_label}: {sorted(missing)}"
            )
        for field in ("key", "original", "translation"):
            if not isinstance(row[field], str):
                raise ImportValidationError(f"{field} must be a string: {row_label}")
        if isinstance(row["stage"], bool) or not isinstance(row["stage"], int):
            raise ImportValidationError(f"stage must be an integer: {row_label}")
        if "context" in row and not isinstance(row["context"], str):
            # ``context`` is optional in the canonical snapshot.  ParaTranz
            # sometimes serializes an absent context as null; dropping that
            # transport-only null keeps the restored row loadable without
            # allowing an unknown platform field into the snapshot.
            if normalize_unknown and row["context"] is None:
                pass
            else:
                raise ImportValidationError(f"context must be a string: {row_label}")
        normalized.append(
            {
                field: row[field]
                for field in _ROW_FIELDS
                if field in row and not (field == "context" and row[field] is None)
            }
        )
    return normalized


def _indented_row_bytes(row: dict[str, Any]) -> bytes:
    encoded = json.dumps(row, ensure_ascii=False, indent=2).encode("utf-8")
    return b"\n".join(b"  " + line for line in encoded.splitlines())


def _array_bytes(rows: Sequence[bytes]) -> bytes:
    return b"[\n" + b",\n".join(rows) + b"\n]\n"


def _compact_row_bytes(row: dict[str, Any]) -> bytes:
    return json.dumps(row, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def _compact_array_bytes(rows: Sequence[bytes]) -> bytes:
    return b"[" + b",".join(rows) + b"]\n"


def _sanitize_rows(rows: Sequence[dict[str, Any]]) -> bool:
    """Clean only row context, returning whether any row changed."""

    changed = False
    for row in rows:
        if "context" not in row:
            continue
        context = row.get("context")
        cleaned = sanitize_context(context) if isinstance(context, str) or context is None else context
        if cleaned != context:
            row["context"] = cleaned
            changed = True
    return changed


def _part_relative(relative_path: str, index: int, total: int) -> str:
    path = PurePosixPath(relative_path)
    name = f"{path.stem}.__ptpart-{index:03d}-of-{total:03d}.json"
    return (path.parent / name).as_posix()


def _part_paths(counts: dict[str, int]) -> dict[str, list[str]]:
    logical = {route.casefold(): route for route in counts}
    occupied: dict[str, str] = {}
    result = {}
    for route, count in counts.items():
        paths = [route] if count == 1 else [_part_relative(route, index, count) for index in range(1, count + 1)]
        for path in paths:
            folded = path.casefold()
            if folded in logical and path != route:
                raise ImportValidationError(f"ParaTranz path collision (Windows case-insensitive): "
                                            f"logical route {logical[folded]!r} <> generated part {path!r}")
            if folded in occupied:
                raise ImportValidationError(f"ParaTranz path collision (Windows case-insensitive): "
                                            f"generated parts {occupied[folded]!r} <> {path!r}")
            occupied[folded] = path
        result[route] = paths
    return result


def export_paratranz_shards(
    translations_root: Path,
    registry_path: Path,
    output_dir: Path,
    *,
    max_bytes: int = DEFAULT_MAX_BYTES,
    lossless: bool = False,
) -> dict[str, int]:
    if (
        isinstance(max_bytes, bool)
        or not isinstance(max_bytes, int)
        or not 0 < max_bytes <= MAX_UPLOAD_BYTES
    ):
        raise ImportValidationError(
            f"max bytes must be between 1 and {MAX_UPLOAD_BYTES}"
        )
    paths = _load_registry_paths(registry_path)
    _ensure_fresh_output(output_dir, (translations_root, registry_path))

    prepared: list[tuple[str, list[dict[str, Any]], bytes, list[bytes]]] = []
    exact_identities: set[tuple[str, str, str]] = set()
    for relative in paths:
        source = _path_under(translations_root, relative, "translation path")
        try:
            source_bytes = source.read_bytes()
        except OSError as exc:
            raise ImportValidationError(f"cannot read {source}: {exc}") from exc
        rows = _load_array(source, relative)
        for index, row in enumerate(rows):
            key, original = _row_identity(row, f"{relative}[{index}]")
            exact_identity = (relative, key, original)
            if exact_identity in exact_identities:
                raise ImportValidationError(
                    f"duplicate exact identity: {relative}::{key}::{original!r}"
                )
            exact_identities.add(exact_identity)
        context_changed = False if lossless else _sanitize_rows(rows)
        sanitized_bytes = (
            _compact_array_bytes([_compact_row_bytes(row) for row in rows])
            if context_changed or len(source_bytes) > max_bytes else source_bytes
        )
        if not rows:
            parts = []
        elif not context_changed and len(source_bytes) <= max_bytes:
            parts = [source_bytes]
        elif len(sanitized_bytes) <= max_bytes:
            parts = [sanitized_bytes]
        else:
            parts = _split_rows(rows, max_bytes, relative)
        prepared.append((relative, rows, source_bytes, parts))

    paths_by_route = _part_paths({relative: len(parts) for relative, _, _, parts in prepared})

    output_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="paratranz-export-", dir=output_dir.parent) as temporary:
        staged = Path(temporary) / "payload"
        upload = staged / "upload"
        upload.mkdir(parents=True)
        files: list[dict[str, Any]] = []
        part_count = 0
        for relative, rows, _, encoded_parts in prepared:
            manifest_parts = []
            row_offset = 0
            written_rows: list[dict[str, Any]] = []
            for part_relative, payload in zip(paths_by_route[relative], encoded_parts, strict=True):
                target = _path_under(upload, part_relative, "ParaTranz part path")
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(payload)
                # Re-read the materialized file.  This catches accidental
                # field/context loss in the actual upload tree, including a
                # lossless supplemental row whose source text repeats another
                # row under a different key.
                materialized_rows = _load_array(target, part_relative)
                written_rows.extend(materialized_rows)
                part_rows = len(materialized_rows)
                row_offset += part_rows
                manifest_parts.append({"path": part_relative, "rows": part_rows})
                part_count += 1
            if row_offset != len(rows):
                raise ImportValidationError(f"internal split row count mismatch: {relative}")
            if written_rows != rows:
                raise ImportValidationError(
                    f"written shards changed row data or physical order: {relative}"
                )
            files.append({"relative_path": relative, "parts": manifest_parts})
        manifest = {"schema": SCHEMA, "files": files}
        (staged / "paratranz-shards.manifest.json").write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
        staged.replace(output_dir)
    # The registry is the explicit input allowlist.  A regeneration candidate
    # may also contain its manifest, registry, and reports next to the route
    # files; those metadata documents are not upload payloads and must not
    # make the exchange fail before the allowlisted rows are read.
    return {
        "files": len(paths),
        "rows": sum(len(rows) for _, rows, _, _ in prepared),
        "parts": part_count,
    }


def _load_manifest(manifest_path: Path) -> list[tuple[str, list[tuple[str, int]]]]:
    manifest = _read_json(manifest_path, str(manifest_path))
    if not isinstance(manifest, dict) or manifest.get("schema") != SCHEMA:
        raise ImportValidationError(f"unsupported ParaTranz exchange manifest: {manifest_path}")
    files = manifest.get("files")
    if not isinstance(files, list) or not files:
        raise ImportValidationError(
            "ParaTranz exchange manifest files must be a non-empty array"
        )
    result = []
    routes: set[str] = set()
    route_casefolds: dict[str, str] = {}
    part_paths: set[str] = set()
    part_casefolds: dict[str, str] = {}
    for file_index, entry in enumerate(files):
        if not isinstance(entry, dict) or not isinstance(entry.get("relative_path"), str):
            raise ImportValidationError(f"invalid manifest file entry: files[{file_index}]")
        relative = entry["relative_path"]
        _safe_relative(relative, "manifest translation path")
        if relative in routes:
            raise ImportValidationError(f"duplicate manifest translation path: {relative}")
        previous_route = route_casefolds.get(relative.casefold())
        if previous_route is not None:
            raise ImportValidationError(
                "duplicate manifest translation path (Windows case-insensitive): "
                f"{previous_route} <> {relative}"
            )
        previous_part = part_casefolds.get(relative.casefold())
        if previous_part is not None:
            raise ImportValidationError(
                "manifest route and part path collide (Windows case-insensitive): "
                f"{relative} <> {previous_part}"
            )
        routes.add(relative)
        route_casefolds[relative.casefold()] = relative
        raw_parts = entry.get("parts")
        if not isinstance(raw_parts, list):
            raise ImportValidationError(f"manifest parts must be an array: {relative}")
        parts = []
        for part_index, part in enumerate(raw_parts):
            if not isinstance(part, dict) or not isinstance(part.get("path"), str):
                raise ImportValidationError(
                    f"invalid manifest part: {relative}[{part_index}]"
                )
            path = part["path"]
            rows = part.get("rows")
            _safe_relative(path, "manifest part path")
            previous_route = route_casefolds.get(path.casefold())
            if previous_route is not None and not (
                previous_route == relative and path == relative
            ):
                raise ImportValidationError(
                    "manifest route and part path collide (Windows case-insensitive): "
                    f"{previous_route} <> {path}"
                )
            if isinstance(rows, bool) or not isinstance(rows, int) or rows <= 0:
                raise ImportValidationError(
                    f"manifest part row count must be positive: {path}"
                )
            if path in part_paths:
                raise ImportValidationError(f"duplicate manifest part path: {path}")
            previous_part = part_casefolds.get(path.casefold())
            if previous_part is not None:
                raise ImportValidationError(
                    "duplicate manifest part path (Windows case-insensitive): "
                    f"{previous_part} <> {path}"
                )
            part_paths.add(path)
            part_casefolds[path.casefold()] = path
            parts.append((path, rows))
        result.append((relative, parts))
    return result


def _baseline_route_paths(baseline_root: Path) -> tuple[str, ...]:
    """Return every JSON-array route in the complete baseline tree."""

    if not baseline_root.is_dir():
        raise ImportValidationError(f"baseline root must be a directory: {baseline_root}")
    routes: list[str] = []
    for path in sorted(baseline_root.rglob("*.json"), key=lambda item: item.as_posix()):
        relative = path.relative_to(baseline_root).as_posix()
        if isinstance(_read_json(path, relative), list):
            routes.append(relative)
    return tuple(routes)


def _row_identity(row: dict[str, Any], label: str) -> tuple[str, str]:
    key = row.get("key")
    original = row.get("original")
    if not isinstance(key, str) or not isinstance(original, str):
        raise ImportValidationError(f"key and original must be strings: {label}")
    return key, original


def _verified_carrier_bytes(path: Path, expected: Any, label: str) -> bytes:
    if not isinstance(expected, str) or len(expected) != 64 or any(c not in "0123456789abcdef" for c in expected):
        raise ImportValidationError(f"invalid context carrier hash: {label}")
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise ImportValidationError(f"missing context carrier: {label}") from exc
    if hashlib.sha256(data).hexdigest() != expected:
        raise ImportValidationError(f"context carrier hash mismatch: {label}")
    return data


def _context_projection_baseline(
    manifest_path: Path, baseline_root: Path, allowlist: tuple[str, ...]
) -> tuple[Path, bytes] | None:
    """Verify the portable, complete context carrier before accepting a download."""
    manifest = _read_json(manifest_path, str(manifest_path))
    if "context_projection" not in manifest:
        return None
    projection = manifest["context_projection"]
    fields = {"version", "baseline_root", "review_index", "baseline_sha256", "index_sha256"}
    if not isinstance(projection, dict) or set(projection) != fields or type(projection["version"]) is not int or projection["version"] != 1:
        raise ImportValidationError("invalid context projection contract")
    if not isinstance(projection["baseline_root"], str) or not isinstance(projection["review_index"], str):
        raise ImportValidationError("invalid context projection carrier paths")
    carrier = _path_under(manifest_path.parent, projection["baseline_root"], "context carrier")
    index_path = _path_under(manifest_path.parent, projection["review_index"], "context index")
    if not index_path.resolve().is_relative_to(carrier.resolve()):
        raise ImportValidationError("context index must be inside its canonical carrier")
    hashes = projection["baseline_sha256"]
    if not isinstance(hashes, dict) or set(hashes) != set(allowlist):
        raise ImportValidationError("context carrier route closure mismatch")

    index_bytes = _verified_carrier_bytes(index_path, projection["index_sha256"], "review index")

    index = _read_json(index_path, "context review index")
    try:
        validated = validate_review_index(index)
    except ValueError as exc:
        raise ImportValidationError(f"invalid context review index: {exc}") from exc
    expected_index = [(r["relative_path"], r["key"], r["original"]) for r in validated["rows"]]
    actual_index = []
    indexed = set(expected_index)
    for relative in allowlist:
        route_path = _path_under(carrier, relative, "context carrier route")
        _verified_carrier_bytes(route_path, hashes[relative], relative)
        # The caller may pass the original canonical root or the packaged
        # relative carrier, but never a merely similar/stale display tree.
        supplied = _path_under(baseline_root, relative, "baseline translation path")
        _verified_carrier_bytes(supplied, hashes[relative], f"supplied baseline {relative}")
        rows = _load_array(route_path, relative)
        keys = [r["key"] for r in rows]
        if len(keys) != len(set(keys)):
            raise ImportValidationError(f"duplicate context carrier key: {relative}")
        actual_index.extend((relative, r["key"], r["original"]) for r in rows
                            if (relative, r["key"], r["original"]) in indexed)
    # Routes are ordered by the manifest, so compare order within each route.
    for relative in allowlist:
        if [i for i in actual_index if i[0] == relative] != [i for i in expected_index if i[0] == relative]:
            raise ImportValidationError(f"context index exact identity/order mismatch: {relative}")
    if set(actual_index) != indexed:
        raise ImportValidationError("context index identity lies outside canonical carrier")
    return carrier, index_bytes


def restore_paratranz_shards(
    input_dir: Path,
    manifest_path: Path,
    baseline_root: Path,
    output_dir: Path,
    *,
    lossless: bool = False,
) -> dict[str, int]:
    files = _load_manifest(manifest_path)
    allowlist = tuple(relative for relative, _ in files)
    projection = _context_projection_baseline(manifest_path, baseline_root, allowlist)
    _ensure_fresh_output(output_dir, (input_dir, manifest_path, baseline_root))
    if projection is not None:
        baseline_root, index_bytes = projection
        _ensure_fresh_output(output_dir, (baseline_root,))
    baseline_routes = _baseline_route_paths(baseline_root)
    missing_routes = sorted(set(baseline_routes) - set(allowlist))
    extra_routes = sorted(set(allowlist) - set(baseline_routes))
    if missing_routes or extra_routes:
        raise ImportValidationError(
            "baseline route closure mismatch (FAIL; refusing subset output): "
            f"missing={missing_routes} extra={extra_routes}"
        )

    restored_files: list[tuple[str, list[dict[str, Any]]]] = []
    baseline_exact_identities: set[tuple[str, str, str]] = set()
    for relative, parts in files:
        baseline_path = _path_under(baseline_root, relative, "baseline translation path")
        baseline_rows = _load_array(baseline_path, relative)
        downloaded: dict[tuple[str, str], dict[str, Any]] = {}
        downloaded_keys: set[str] = set()
        downloaded_count = 0
        for part_relative, expected_rows in parts:
            part_path = _path_under(input_dir, part_relative, "ParaTranz part path")
            if not part_path.is_file():
                raise ImportValidationError(f"missing ParaTranz part: {part_relative}")
            # A ParaTranz download may add transport fields such as ``id`` or
            # ``status``.  They are useful to the website but are not part of
            # our occurrence identity/snapshot schema; retain only the
            # canonical row fields before writing the restored snapshot.
            part_rows = _load_array(part_path, part_relative, normalize_unknown=True)
            if len(part_rows) != expected_rows:
                raise ImportValidationError(
                    f"ParaTranz part row count mismatch: {part_relative}: "
                    f"expected {expected_rows}, got {len(part_rows)}"
                )
            if projection is not None:
                expected_part = baseline_rows[downloaded_count:downloaded_count + expected_rows]
                if set(_row_identity(r, relative) for r in part_rows) != set(_row_identity(r, relative) for r in expected_part):
                    raise ImportValidationError(f"projected ParaTranz part identity mismatch: {part_relative}")
            downloaded_count += len(part_rows)
            for index, row in enumerate(part_rows):
                identity = _row_identity(row, f"{part_relative}[{index}]")
                if identity in downloaded:
                    raise ImportValidationError(
                        f"duplicate ParaTranz identity: {relative}::{identity[0]}::{identity[1]!r}"
                    )
                if projection is not None and identity[0] in downloaded_keys:
                    raise ImportValidationError(f"duplicate projected ParaTranz key: {relative}::{identity[0]}")
                downloaded_keys.add(identity[0])
                downloaded[identity] = row
        if downloaded_count != len(baseline_rows):
            raise ImportValidationError(
                f"ParaTranz route row count mismatch: {relative}: "
                f"expected {len(baseline_rows)}, got {downloaded_count}"
            )
        baseline_identities = [
            _row_identity(row, f"{relative}[{index}]")
            for index, row in enumerate(baseline_rows)
        ]
        if len(set(baseline_identities)) != len(baseline_identities):
            raise ImportValidationError(f"duplicate baseline identity: {relative}")
        baseline_identity_set = set(baseline_identities)
        missing = [identity for identity in baseline_identity_set if identity not in downloaded]
        extra = [identity for identity in downloaded if identity not in baseline_identity_set]
        if missing or extra:
            raise ImportValidationError(
                f"ParaTranz identity mismatch: {relative}: missing={len(missing)} extra={len(extra)}"
            )
        baseline_exact_identities.update(
            (relative, key, original) for key, original in baseline_identities
        )
        restored_rows = [dict(downloaded[identity]) for identity in baseline_identities]
        if projection is not None:
            for restored, canonical in zip(restored_rows, baseline_rows):
                # Only context comes from the carrier. Updated website author
                # translations/stages always remain the downloaded values.
                if "context" in canonical:
                    restored["context"] = canonical["context"]
                else:
                    restored.pop("context", None)
        restored_files.append((relative, restored_rows))

    output_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="paratranz-restore-", dir=output_dir.parent) as temporary:
        staged = Path(temporary) / "payload"
        staged.mkdir()
        restored_exact_identities: set[tuple[str, str, str]] = set()
        for relative, rows in restored_files:
            if not lossless and projection is None:
                _sanitize_rows(rows)
            target = _path_under(staged, relative, "restored translation path")
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(
                (json.dumps(rows, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
            )
            materialized_rows = _load_array(target, relative)
            if materialized_rows != rows:
                raise ImportValidationError(
                    f"restored rows changed after writing: {relative}"
                )
            restored_exact_identities.update(
                (relative, *_row_identity(row, relative)) for row in materialized_rows
            )
        # Lossless exchange preserves author whitespace; publication validates it later.
        if not lossless:
            load_translation_snapshot(staged, allowlist=allowlist)
        if restored_exact_identities != baseline_exact_identities:
            raise ImportValidationError("restored exact identity closure differs from baseline")
        if projection is not None:
            index_target = staged / "reports/review-index.json"
            index_target.parent.mkdir(parents=True, exist_ok=True)
            index_target.write_bytes(index_bytes)
        staged.replace(output_dir)
    return {"files": len(files), "rows": len(restored_exact_identities)}


def _identity(value: Mapping[str, Any]) -> tuple[str, str, str]:
    result = (value.get("relative_path", value.get("translation_file")),
              value.get("key"), value.get("original"))
    try:
        return primitive_identity(result)
    except ValueError:
        raise ImportValidationError("template group requires exact route/key/original identity") from None


def _branch_contracts(registry: Mapping[str, Any], route: str) -> dict[
    tuple[str, str, str], tuple[tuple[str, str, str], ...]
]:
    """Index exact branch-flush contracts used by proof-only groups."""
    result = {}
    for record in registry_branch_flush_windows(registry):
        raw_root = record.get("root")
        if not isinstance(raw_root, Mapping):
            raise ImportValidationError("branch-flush contract root identity is missing")
        root = _identity(raw_root)
        if root[0] != route:
            continue
        if record.get("target_kind") != "branch-flush-layout":
            raise ImportValidationError("branch-flush contract target kind is invalid")
        raw_members = record.get("members")
        if not isinstance(raw_members, list) or not raw_members or not all(
            isinstance(member, Mapping) for member in raw_members
        ):
            raise ImportValidationError("branch-flush contract member closure is missing")
        members = tuple(_identity(member) for member in raw_members)
        if len(members) != len(set(members)):
            raise ImportValidationError("branch-flush contract has duplicate members")
        if any(member[0] != route for member in members):
            raise ImportValidationError("branch-flush contract member route disagrees")
        if root in members:
            raise ImportValidationError("branch-flush contract root is also a member")
        if root in result:
            raise ImportValidationError("duplicate branch-flush contract root")
        result[root] = members
    return result


def _groups(registry: dict[str, Any], report: Any, route: str,
            rows: Sequence[dict[str, Any]]) -> list[set[int]]:
    positions = {(route, row["key"], row["original"]): index for index, row in enumerate(rows)}
    if len(positions) != len(rows):
        raise ImportValidationError(f"duplicate exact identity: {route}")
    groups: list[set[int]] = []
    proven_roots: set[tuple[str, str, str]] = set()
    branch_contracts = _branch_contracts(registry, route)
    if report is not None:
        if (not isinstance(report, dict) or report.get("schema") != "sorcery-template-groups/v1"
                or not isinstance(report.get("groups"), list)):
            raise ImportValidationError("template groups report requires a groups array")
        for group in report["groups"]:
            if not isinstance(group, dict) or not isinstance(group.get("root"), dict):
                raise ImportValidationError("invalid template group root")
            root = _identity(group["root"])
            if root[0] != route:
                continue
            members = group.get("members")
            if not isinstance(members, list) or not all(isinstance(member, dict) for member in members):
                raise ImportValidationError("invalid template group members")
            if not members and not group.get("source_ordinal"):
                raise ImportValidationError(f"empty template group lacks source proof: {root}")
            member_ids = tuple(_identity(member) for member in members)
            if len(member_ids) != len(set(member_ids)):
                raise ImportValidationError(f"template group contains duplicate members: {root}")
            proof_fields = {"proof_only", "proof_members", "proof_of"} & group.keys()
            proof_only = group.get("proof_only") is True
            if proof_fields and not proof_only:
                raise ImportValidationError(f"proof-only template group marker is invalid: {root}")
            if proof_only:
                if members:
                    raise ImportValidationError(f"proof-only template group must not own members: {root}")
                proof_of = group.get("proof_of")
                if not isinstance(proof_of, Mapping):
                    raise ImportValidationError(f"proof-only template group owner proof is missing: {root}")
                owner = _identity(proof_of)
                if owner == root:
                    raise ImportValidationError(f"proof-only template group root equals proof owner: {root}")
                branch_members = branch_contracts.get(owner)
                if branch_members is None:
                    raise ImportValidationError(f"proof-only template group owner contract is missing: {owner}")
                proof_members = group.get("proof_members")
                if not isinstance(proof_members, list) or not all(isinstance(member, Mapping) for member in proof_members):
                    raise ImportValidationError(f"proof-only template group member closure is missing: {root}")
                proof_member_ids = tuple(_identity(member) for member in proof_members)
                if len(proof_member_ids) != len(set(proof_member_ids)) or set(proof_member_ids) != set(branch_members):
                    raise ImportValidationError(f"proof-only template group proof member closure disagrees with branch contract: {root}")
                identities = {root, owner, *branch_members}
            else:
                expected_members = branch_contracts.get(root)
                if expected_members is not None and set(member_ids) != set(expected_members):
                    raise ImportValidationError(f"branch template group member closure disagrees with contract: {root}")
                identities = {root, *member_ids}
            absent = identities - positions.keys()
            if absent:
                raise ImportValidationError(f"template group member missing from candidate: {sorted(absent)[0]}")
            groups.append({positions[value] for value in identities})
            proven_roots.add(root)

    by_publication: dict[str, set[int]] = defaultdict(set)
    structural = []
    for section in ("entries", "template_owned", "review_only_entries", "shadowed_entries"):
        for entry in registry.get(section, []):
            if entry.get("translation_file") != route:
                continue
            sentinel = entry.get("original_sentinel", {})
            identity = (route, entry.get("key"), sentinel.get("value"))
            if identity not in positions:
                continue
            publication = entry.get("publication_group") or entry.get("publication", {}).get("group")
            if isinstance(publication, str) and publication:
                by_publication[publication].add(positions[identity])
            structural.append((identity, entry))
    groups.extend(by_publication.values())
    complete_structure = len({identity for identity, entry in structural
                              if isinstance(entry.get("json_pointer"), str)
                              and isinstance(entry.get("document"), str)}) == len(rows)
    if complete_structure:
        for identity, entry in structural:
            if not identity[1].endswith(TEMPLATE_SUFFIXES):
                continue
            pointer = entry["json_pointer"]
            members = {positions[other] for other, child in structural
                       if child["document"] == entry["document"]
                       and (child["json_pointer"] == pointer
                            or child["json_pointer"].startswith(pointer.rstrip("/") + "/"))}
            groups.append(members)
            proven_roots.add(identity)

    missing_roots = {identity for identity in positions
                     if identity[1].endswith(TEMPLATE_SUFFIXES)} - proven_roots
    if missing_roots:
        raise ImportValidationError(
            f"template membership proof missing: {sorted(missing_roots)[0]}; "
            "provide reports/template-groups.json or a complete structural registry")
    return groups


def _atomic_blocks(count: int, groups: Sequence[set[int]]) -> list[tuple[int, int]]:
    farthest = list(range(count))
    for group in groups:
        if group:
            start, end = min(group), max(group)
            farthest[start] = max(farthest[start], end)
    blocks = []
    start = 0
    while start < count:
        end = farthest[start]
        cursor = start
        while cursor <= end:
            end = max(end, farthest[cursor])
            cursor += 1
        blocks.append((start, end + 1))
        start = end + 1
    return blocks


def _split_rows(rows: Sequence[dict[str, Any]], max_bytes: int, relative_path: str, *,
                groups: Sequence[set[int]] | None = None, force_split: bool = False) -> list[bytes]:
    if not rows:
        if force_split:
            raise ImportValidationError("Sorcery2 has no rows to split")
        if max_bytes < 3:
            raise ImportValidationError(f"empty JSON array exceeds max bytes: {relative_path}: limit {max_bytes}")
        return [b"[]\n"]
    encoded = [_compact_row_bytes(row) for row in rows]
    prefix = [0]
    for value in encoded:
        prefix.append(prefix[-1] + len(value) + 1)

    def size(start: int, end: int) -> int:
        return 2 + prefix[end] - prefix[start]

    blocks = _atomic_blocks(len(rows), groups or ())
    spans: list[tuple[int, int]] = []
    start = end = 0
    for block_start, block_end in blocks:
        if size(block_start, block_end) > max_bytes:
            if groups is None:
                raise ImportValidationError(f"single row exceeds max bytes: {relative_path}[{block_start}] "
                                            f"requires {size(block_start, block_end)}, limit {max_bytes}")
            raise ImportValidationError(
                f"atomic template block exceeds max bytes: rows {block_start}:{block_end}, "
                f"requires {size(block_start, block_end)}, limit {max_bytes}")
        if end > start and size(start, block_end) > max_bytes:
            spans.append((start, end))
            start = block_start
        end = block_end
    spans.append((start, end))
    if force_split and len(spans) == 1:
        if len(blocks) < 2:
            raise ImportValidationError("Sorcery2 cannot split without cutting its only atomic block")
        cut = min((end for _, end in blocks[:-1]),
                  key=lambda index: abs(size(0, index) - size(index, len(rows))))
        spans = [(0, cut), (cut, len(rows))]
    return [_compact_array_bytes(encoded[start:end]) for start, end in spans]


def export_candidate(candidate: Path, output: Path, *, max_bytes: int = DEFAULT_MAX_BYTES,
                     groups_path: Path | None = None) -> dict[str, Any]:
    """Write source-proven atomic shards and any canonical restoration carriers."""
    if type(max_bytes) is not int or not 3 <= max_bytes <= MAX_UPLOAD_BYTES:
        raise ImportValidationError(f"max bytes must be between 3 and {MAX_UPLOAD_BYTES}")
    candidate, output = Path(candidate), Path(output)
    registry_path = candidate / "paratranz-registry.json"
    _ensure_fresh_output(output, (candidate,))
    registry = _read_json(registry_path, str(registry_path))
    routes = _load_registry_paths(registry_path)
    if SORCERY2_ROUTE not in routes:
        raise ImportValidationError("candidate is missing Sorcery2 route")
    groups_path = groups_path or candidate / "reports/template-groups.json"
    report = _read_json(groups_path, str(groups_path)) if groups_path.exists() else None
    index_path = candidate / "reports/review-index.json"
    index_bytes = index_path.read_bytes() if index_path.is_file() else None
    contracts = {}
    if index_bytes is not None:
        index = _read_json(index_path, "official review index")
        try:
            validated = validate_review_index(index)
        except ValueError as exc:
            raise ImportValidationError(f"invalid upload review index: {exc}") from exc
        contracts = {_identity(row): row for row in validated["rows"]}
    prepared = []
    canonical_data = {}
    for route in routes:
        source = _path_under(candidate, route, "translation path")
        raw_rows = _load_array(source, route)
        if len({row["key"] for row in raw_rows}) != len(raw_rows):
            raise ImportValidationError(f"duplicate ParaTranz upload key: {route}")
        data = source.read_bytes()
        canonical_data[route] = data
        needs_split = len(data) > max_bytes or route == SORCERY2_ROUTE
        if index_bytes is not None:
            projected = []
            for row in raw_rows:
                exact = (route, row["key"], row["original"])
                contract = contracts.get(exact)
                if row["key"].endswith(TEMPLATE_SUFFIXES) and (
                        contract is None or "source_window" not in contract):
                    raise ImportValidationError(f"template upload lacks current source-window proof: {route}::{row['key']}")
                projected.append({**row, "context": translator_context(row, contract=contract)})
            raw_rows = projected
            final_size = len(_compact_array_bytes([_compact_row_bytes(row) for row in raw_rows]))
            needs_split = final_size > max_bytes or route == SORCERY2_ROUTE
        groups = _groups(registry, report, route, raw_rows) if needs_split else []
        if not raw_rows and route != SORCERY2_ROUTE:
            parts = []
        elif not needs_split and index_bytes is None:
            parts = [data]
        else:
            parts = _split_rows(raw_rows, max_bytes, route, groups=groups, force_split=route == SORCERY2_ROUTE)
        prepared.append((route, raw_rows, groups, parts))

    if index_bytes is not None:
        physical = {(route, row["key"], row["original"]) for route, rows, _, _ in prepared for row in rows}
        if not set(contracts).issubset(physical):
            raise ImportValidationError("upload review index has unresolved physical identities")
        for route, rows, _, _ in prepared:
            current = [(route, row["key"], row["original"]) for row in rows
                       if (route, row["key"], row["original"]) in contracts]
            declared = [node for node in contracts if node[0] == route]
            if current != declared:
                raise ImportValidationError(f"upload review index order differs from physical rows: {route}")

    paths_by_route = _part_paths({route: len(parts) for route, _, _, parts in prepared})
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="atomic-paratranz-", dir=output.parent) as temporary:
        staged = Path(temporary) / "payload"
        upload = staged / "upload"
        upload.mkdir(parents=True)
        files = []
        for route, rows, groups, parts in prepared:
            manifest_parts = []
            restored = []
            part_by_row: dict[int, int] = {}
            for index, data in enumerate(parts, 1):
                relative = paths_by_route[route][index - 1]
                target = _path_under(upload, relative, "part path")
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
                actual = target.read_bytes()
                if len(actual) > max_bytes:
                    raise ImportValidationError(f"written upload exceeds max bytes: {relative}")
                part_rows = _read_json(target, relative)
                for row_index in range(len(restored), len(restored) + len(part_rows)):
                    part_by_row[row_index] = index
                restored.extend(part_rows)
                manifest_parts.append({"path": relative, "rows": len(part_rows), "bytes": len(actual)})
            if restored != rows:
                raise ImportValidationError(f"written shards changed row data or physical order: {route}")
            cross_groups = sum(len({part_by_row[index] for index in group}) > 1 for group in groups)
            if cross_groups:
                raise ImportValidationError(f"written shards split {cross_groups} template groups: {route}")
            files.append({"relative_path": route, "parts": manifest_parts,
                          "atomicity": {"groups": len(groups), "cross_part_groups": cross_groups,
                                        "concatenated_rows_equal": True}})
        manifest = {"schema": SCHEMA, "source_candidate": str(candidate.resolve()),
                    "max_upload_bytes": max_bytes, "files": files}
        if index_bytes is not None:
            carrier = staged / "canonical-context"
            for route, data in canonical_data.items():
                canonical_path = _path_under(carrier, route, "canonical context route")
                canonical_path.parent.mkdir(parents=True, exist_ok=True)
                canonical_path.write_bytes(data)
            (carrier / "reports").mkdir(exist_ok=True)
            (carrier / "reports/review-index.json").write_bytes(index_bytes)
            manifest["context_projection"] = {
                "version": 1, "baseline_root": "canonical-context",
                "review_index": "canonical-context/reports/review-index.json",
                "baseline_sha256": {route: hashlib.sha256(data).hexdigest() for route, data in canonical_data.items()},
                "index_sha256": hashlib.sha256(index_bytes).hexdigest(),
            }
        (staged / "paratranz-shards.manifest.json").write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        if output.exists():
            raise ImportValidationError(f"output already exists: {output}")
        staged.rename(output)
    return {"files": len(files), "rows": sum(len(rows) for _, rows, _, _ in prepared),
            "parts": sum(len(entry["parts"]) for entry in files), "cross_part_groups": 0,
            "concatenated_rows_equal": True, "output": str(output.resolve())}
