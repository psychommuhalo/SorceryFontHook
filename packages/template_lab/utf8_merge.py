"""Deterministically join the UTF-8 complete-sentence and template exports.

The two folders under ``utf8`` are review material, not runtime inputs.  This
module deliberately treats the complete-sentence tree as the newest source of
translated values and the template tree as the structural/output source.  A
row is joinable only by its route, key, and exact ``original`` string; no text
similarity or row-position matching is performed.

Template upload shards are joined before any row matching.  In particular, a
part file is never considered a small independent translation file.
"""

from __future__ import annotations

import json
import os
import shutil
import tempfile
# Keep ProcessPoolExecutor as a compatibility seam for callers/tests that
# patch the historical executor. Context sanitization now uses a reusable
# thread pool because it is small string work and per-route process startup
# dominated full exports.
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import Any, Iterable, Mapping, Sequence

from .context_sanitize import sanitize_context
from packages.packager.primitives import exact_identity
from packages.packager.story_io import Utf8MergeError, _read_csv_rows, _read_json_rows, _read_utf8, _shard_info


SCHEMA = "sorcery-utf8-merge/v1"
_MAX_WORKERS = 8
_DEFAULT_WORKERS = _MAX_WORKERS
_CONTEXT_PARALLEL_WORKERS = 4
_CONTEXT_PARALLEL_CHUNKSIZE = 256
# Process startup and IPC dominate small inputs.  Require two full batches so
# the opt-in path is used only when enough independent context work exists to
# amortize that fixed cost.
_CONTEXT_PARALLEL_MIN_ITEMS = _CONTEXT_PARALLEL_CHUNKSIZE * 2
_PUBLICATION_BLOCKING_CONFLICTS = frozenset(
    {
        "duplicate_canonical_route",
        "duplicate_complete_identity",
        "duplicate_shard_part",
        "duplicate_template_route",
        "duplicate_template_source_route",
        "duplicate_template_identity",
        "incomplete_shard_set",
        "invalid_shard_set",
    }
)


def _is_synthetic_template_key(key: str) -> bool:
    """Return whether a template-only row is structural metadata.

    Both exporters have used a template suffix over time.  Treating only the
    original suffix as structural makes the newer body-template rows appear
    as unresolved translation conflicts and can tempt an unsafe manual merge.
    """

    return key.endswith((
        ".__template__",
        ".__body_template__",
        ".__postpositive_template__",
    ))


@dataclass(frozen=True)
class MergeConflict:
    """A row that could not be safely joined, or an ambiguous identity."""

    route: str
    kind: str
    key: str
    original: str
    detail: str = ""
    complete_translation: str = ""
    template_translation: str = ""

    def as_dict(self) -> dict[str, str]:
        result = {
            "route": self.route,
            "kind": self.kind,
            "key": self.key,
            "original": self.original,
        }
        if self.detail:
            result["detail"] = self.detail
        if self.complete_translation:
            result["complete_translation"] = self.complete_translation
        if self.template_translation:
            result["template_translation"] = self.template_translation
        return result


@dataclass(frozen=True)
class MergeRouteResult:
    route: str
    complete_rows: int
    template_rows: int
    exact_matches: int
    backfilled: int
    complete_wins: int
    context_cleaned: int
    conflicts: tuple[MergeConflict, ...]
    rows: tuple[dict[str, Any], ...]

    def as_dict(self) -> dict[str, Any]:
        return {
            "route": self.route,
            "complete_rows": self.complete_rows,
            "template_rows": self.template_rows,
            "exact_matches": self.exact_matches,
            "backfilled": self.backfilled,
            "complete_wins": self.complete_wins,
            "context_cleaned": self.context_cleaned,
            "conflicts": [item.as_dict() for item in self.conflicts],
        }


@dataclass(frozen=True)
class Utf8MergeResult:
    routes: tuple[MergeRouteResult, ...]
    conflicts: tuple[MergeConflict, ...]
    output_dir: Path | None = None

    @property
    def complete_rows(self) -> int:
        return sum(item.complete_rows for item in self.routes)

    @property
    def template_rows(self) -> int:
        return sum(item.template_rows for item in self.routes)

    @property
    def exact_matches(self) -> int:
        return sum(item.exact_matches for item in self.routes)

    @property
    def backfilled(self) -> int:
        return sum(item.backfilled for item in self.routes)

    @property
    def complete_wins(self) -> int:
        return sum(item.complete_wins for item in self.routes)

    @property
    def context_cleaned(self) -> int:
        return sum(item.context_cleaned for item in self.routes)

    def report(self) -> dict[str, Any]:
        return {
            "schema": SCHEMA,
            "counts": {
                "routes": len(self.routes),
                "complete_rows": self.complete_rows,
                "template_rows": self.template_rows,
                "exact_matches": self.exact_matches,
                "backfilled": self.backfilled,
                "complete_wins": self.complete_wins,
                "context_cleaned": self.context_cleaned,
                "conflicts": len(self.conflicts),
            },
            "routes": [item.as_dict() for item in self.routes],
            "conflicts": [item.as_dict() for item in self.conflicts],
        }


@dataclass(frozen=True)
class _RowsFile:
    route: str
    path: Path
    rows: tuple[dict[str, Any], ...]
    source_kind: str


@dataclass(frozen=True)
class _PreparedRoute:
    """Precomputed exact-identity indexes for one merge route.

    The indexes are built independently for each route.  They contain only
    immutable-by-convention dictionaries/sets and are consumed in the stable
    route order chosen by ``merge_utf8_translations``.
    """

    route: str
    complete_by_identity: dict[tuple[str, str, str], dict[str, Any]]
    template_by_identity: dict[tuple[str, str, str], dict[str, Any]]
    template_identities: frozenset[tuple[str, str, str]]
    complete_conflicts: tuple[MergeConflict, ...]
    template_conflicts: tuple[MergeConflict, ...]


def _translation_is_explicit(row: Mapping[str, Any]) -> bool:
    """Return whether a complete-tree value is an intentional translation.

    Complete CSV exports do not carry a stage, so a non-empty value is the
    only available evidence and must be retained even when it is a single
    punctuation mark or a deliberate ASCII space.  An empty value is different:
    stage zero means "not translated", while a positive stage is the existing
    explicit-delete convention used by the snapshot/runtime pipeline.
    """

    translation = row["translation"]
    stage = row.get("stage")
    positive_stage = isinstance(stage, int) and not isinstance(stage, bool) and stage > 0
    if translation == "":
        return positive_stage
    # ASCII whitespace is occasionally an intentional separator emitted by
    # the complete-sentence translator.  Non-ASCII layout whitespace (most
    # notably U+3000) remains the old export's untranslated marker unless a
    # positive stage explicitly records deletion.
    if all(character.isspace() for character in translation):
        return positive_stage or all(ord(character) < 128 for character in translation)
    return True


def _canonical_relative(path: Path, root: Path) -> str:
    try:
        relative = path.relative_to(root)
    except ValueError as exc:
        raise Utf8MergeError(f"path is outside root: {path}") from exc
    if not relative.parts or any(part in ("", ".", "..") for part in relative.parts):
        raise Utf8MergeError(f"unsafe relative path: {relative}")
    return PurePosixPath(*relative.parts).as_posix()


def _effective_workers(workers: int | None) -> int:
    """Return a bounded worker count for independent merge preparation."""

    if workers is None:
        return _DEFAULT_WORKERS
    if isinstance(workers, bool) or not isinstance(workers, int):
        raise Utf8MergeError("workers must be a positive integer")
    if workers < 1:
        raise Utf8MergeError("workers must be a positive integer")
    return min(workers, _MAX_WORKERS)


def _ordered_parallel_map(
    function: Any,
    values: Sequence[Any],
    *,
    workers: int | None,
) -> list[Any]:
    """Map independent work while retaining input order.

    File discovery is sorted before this helper is called.  ``Executor.map``
    then gives us concurrency without allowing completion timing to reorder
    rows or routes.  Small/serial requests avoid creating a pool altogether.
    """

    items = tuple(values)
    if not items:
        return []
    count = _effective_workers(workers)
    if count <= 1 or len(items) <= 1:
        return [function(item) for item in items]
    with ThreadPoolExecutor(max_workers=min(count, len(items))) as executor:
        return list(executor.map(function, items))


def _read_complete_file_task(
    task: tuple[Path, Path, str],
) -> _RowsFile:
    """Read and validate one complete-tree file for the ordered worker map."""

    _root, path, relative = task
    if path.suffix.lower() == ".csv":
        rows = _read_csv_rows(path)
    else:
        rows = _read_json_rows(path)
    return _RowsFile(relative, path, rows, "complete")


def _read_template_file_task(
    task: tuple[Path, str],
) -> _RowsFile:
    """Read and validate one ordinary template JSON route."""

    path, relative = task
    return _RowsFile(relative, path, _read_json_rows(path), "template")


def _identity(route: str, row: Mapping[str, Any]) -> tuple[str, str, str]:
    return exact_identity((route, row["key"], row["original"]))


def _normal_template_route(complete_route: str) -> str:
    return _logical_template_route(complete_route)


def _logical_template_route(route: str) -> str:
    """Return the canonical logical JSON route for a physical route name.

    ParaTranz exchange files may use either slash direction and a stale shard
    suffix.  Closure evidence is about the logical template route, never the
    physical name of the file carrying it.  A complete ``.csv`` route maps to
    its canonical ``.csv.json`` output route; an already canonical JSON route
    is retained.
    """

    if not isinstance(route, str) or not route:
        raise Utf8MergeError("logical route must be a non-empty string")
    normalized = route.replace("\\", "/")
    shard = _shard_info(normalized)
    if shard is not None:
        normalized = shard[0]
    path = PurePosixPath(normalized)
    if path.is_absolute() or any(part in ("", ".", "..") for part in path.parts):
        raise Utf8MergeError(f"unsafe logical route: {route!r}")
    normalized = path.as_posix()
    return normalized if normalized.endswith(".json") else f"{normalized}.json"


def _template_output_route(complete_route: str, template_route: str) -> str:
    """Map a template route to its canonical output name.

    Ordinary template JSON routes are named ``<complete-route>.json``.  A
    joined exchange shard retains ``<complete-route>.csv`` as its base route;
    output therefore needs to add ``.json`` only for the latter.
    """

    # The output is always addressed by its logical JSON route.  This covers
    # both the traditional ``foo.csv`` physical route and exchange shards
    # produced from an already-JSON route (``foo.__ptpart-...json``).
    return _logical_template_route(complete_route)


def _load_registry_identity_closures(
    registry_path: Path,
) -> dict[str, frozenset[tuple[str, str, str]]]:
    """Read exact route/key/original identities from a v2/v3 registry.

    This is deliberately a set of strings rather than a row-count or digest
    check.  A sharded filename can be accepted as a canonical snapshot only
    when every identity, including source-only and template-owned records, is
    present exactly once in the current registry route.
    """

    try:
        registry = json.loads(_read_utf8(registry_path))
    except json.JSONDecodeError as exc:
        raise Utf8MergeError(f"invalid registry JSON: {registry_path}: {exc}") from exc
    if not isinstance(registry, dict):
        raise Utf8MergeError(f"registry must be an object: {registry_path}")

    closures: dict[str, set[tuple[str, str, str]]] = {}
    # ``shadowed`` is only a display list of route::key strings.  The exact
    # original for those rows lives in ``shadowed_entries`` and is therefore
    # the only shadow collection that participates in closure.
    for field in ("entries", "template_owned", "shadowed_entries", "review_only_entries"):
        raw_entries = registry.get(field, [])
        if not isinstance(raw_entries, list):
            raise Utf8MergeError(f"registry {field} must be an array: {registry_path}")
        for index, entry in enumerate(raw_entries):
            if not isinstance(entry, dict):
                raise Utf8MergeError(
                    f"registry {field}[{index}] must be an object: {registry_path}"
                )
            route = entry.get("translation_file")
            key = entry.get("key")
            sentinel = entry.get("original_sentinel")
            original = sentinel.get("value") if isinstance(sentinel, dict) else None
            if not all(isinstance(value, str) for value in (route, key, original)):
                raise Utf8MergeError(
                    f"registry {field}[{index}] lacks exact identity: {registry_path}"
                )
            # Registry paths are logical translation routes.  Normalize path
            # separators here so a Windows-produced registry and a POSIX
            # exchange directory describe the same snapshot.
            normalized_route = _logical_template_route(route)
            identity = (normalized_route, key, original)
            route_identities = closures.setdefault(normalized_route, set())
            if identity in route_identities:
                raise Utf8MergeError(
                    f"registry duplicate exact identity in {field}[{index}]: "
                    f"{route}::{key}: {registry_path}"
                )
            route_identities.add(identity)
    return {route: frozenset(identities) for route, identities in closures.items()}


def _load_registry_route_order(registry_path: Path | None) -> tuple[str, ...]:
    """Read the registry's stable route presentation order.

    The registry path list is a presentation hint: routes that are absent from
    the current input trees are ignored and newly discovered routes are
    appended in canonical path order.  Invalid or missing route lists do not
    change the historical lexical fallback; identity closure validation still
    remains strict in ``_load_registry_identity_closures``.
    """

    if registry_path is None:
        return ()
    try:
        registry = json.loads(_read_utf8(registry_path))
    except json.JSONDecodeError as exc:
        raise Utf8MergeError(f"invalid registry JSON: {registry_path}: {exc}") from exc
    if not isinstance(registry, dict):
        return ()
    raw_routes = registry.get("translation_paths")
    if not isinstance(raw_routes, list):
        return ()
    routes: list[str] = []
    for route in raw_routes:
        if not isinstance(route, str):
            continue
        try:
            normalized = _normalize_route(route)
        except Utf8MergeError:
            continue
        # Registry routes are normally logical JSON paths.  Route resolution
        # later compares physical/JSON aliases, so retaining the registry's
        # own spelling keeps its order intact without inventing extra entries.
        if normalized not in routes:
            routes.append(normalized)
    return tuple(routes)


def _normalize_route(route: str) -> str:
    """Normalize a logical route without changing its extension semantics."""

    if not isinstance(route, str) or not route:
        raise Utf8MergeError("logical route must be a non-empty string")
    normalized = route.replace("\\", "/")
    path = PurePosixPath(normalized)
    if path.is_absolute() or any(part in ("", ".", "..") for part in path.parts):
        raise Utf8MergeError(f"unsafe logical route: {route!r}")
    return path.as_posix()


def _expected_identity(
    value: object,
    *,
    label: str,
) -> tuple[str, str, str]:
    """Read one exact identity from a snapshot or an explicit identity list."""

    raw = getattr(value, "exact_identity", None)
    if raw is None and isinstance(value, (tuple, list)):
        raw = value
    if raw is None and isinstance(value, Mapping):
        raw = (
            value.get("relative_path", value.get("translation_file")),
            value.get("key"),
            value.get("original", value.get("original_sentinel")),
        )
        if isinstance(raw[2], Mapping):
            raw = (raw[0], raw[1], raw[2].get("value"))
    if not isinstance(raw, (tuple, list)) or len(raw) != 3:
        raise Utf8MergeError(f"{label} must be an exact (route, key, original) triple")
    route, key, original = raw
    if not all(isinstance(item, str) for item in (route, key, original)):
        raise Utf8MergeError(f"{label} exact identity fields must be strings")
    return _logical_template_route(route), key, original


def _snapshot_identity_closures(
    snapshot: object,
) -> dict[str, frozenset[tuple[str, str, str]]]:
    """Build route closures from a TemplateExportResult output snapshot.

    Only exact identity is read.  Translation, stage, context and any digest
    on the snapshot are intentionally ignored.  Duplicate identities are
    rejected because a closure cannot safely identify one physical row.
    """

    rows = getattr(snapshot, "rows", None)
    if rows is None and isinstance(snapshot, Mapping):
        rows = snapshot.get("rows")
    if not isinstance(rows, (tuple, list)):
        raise Utf8MergeError("template snapshot must expose a rows sequence")
    grouped: dict[str, set[tuple[str, str, str]]] = {}
    for index, row in enumerate(rows):
        identity = _expected_identity(row, label=f"template snapshot row {index}")
        route_identities = grouped.setdefault(identity[0], set())
        if identity in route_identities:
            raise Utf8MergeError(
                f"duplicate template snapshot exact identity: {identity[0]}::{identity[1]}"
            )
        route_identities.add(identity)
    return {route: frozenset(items) for route, items in grouped.items()}


def _explicit_identity_closures(
    expected_identities: object,
) -> dict[str, frozenset[tuple[str, str, str]]]:
    """Normalize a flat or route-grouped exact identity input."""

    grouped: dict[str, set[tuple[str, str, str]]] = {}
    if isinstance(expected_identities, Mapping):
        values: list[object] = []
        for route, raw_items in expected_identities.items():
            if not isinstance(route, str) or not isinstance(raw_items, (tuple, list, set, frozenset)):
                raise Utf8MergeError(
                    "expected_identities mapping must map route strings to exact identities"
                )
            for item in raw_items:
                if isinstance(item, (tuple, list)) and len(item) == 3:
                    values.append(item)
                elif isinstance(item, (tuple, list)) and len(item) == 2:
                    values.append((route, item[0], item[1]))
                else:
                    raise Utf8MergeError(
                        "expected_identities entries must be exact triples or (key, original) pairs"
                    )
    elif isinstance(expected_identities, (tuple, list, set, frozenset)):
        values = list(expected_identities)
    else:
        raise Utf8MergeError("expected_identities must be a sequence or route mapping")

    for index, item in enumerate(values):
        identity = _expected_identity(item, label=f"expected identity {index}")
        route_identities = grouped.setdefault(identity[0], set())
        if identity in route_identities:
            raise Utf8MergeError(f"duplicate expected exact identity: {identity[0]}::{identity[1]}")
        route_identities.add(identity)
    return {route: frozenset(items) for route, items in grouped.items()}


def _lookup_expected_closure(
    closures: Mapping[str, frozenset[tuple[str, str, str]]],
    base: str,
) -> frozenset[tuple[str, str, str]] | None:
    """Find one unambiguous closure for a physical CSV base route."""

    normalized_base = _normalize_route(base)
    aliases = (normalized_base, _normal_template_route(normalized_base))
    candidates = [closures[item] for item in aliases if item in closures]
    if not candidates:
        return None
    first = candidates[0]
    if any(candidate != first for candidate in candidates[1:]):
        raise Utf8MergeError(f"ambiguous snapshot route closure: {base}")
    return first


def _snapshot_identity_closure(
    route: str,
    rows: Sequence[Mapping[str, Any]],
) -> frozenset[tuple[str, str, str]]:
    """Return identities under the canonical JSON route for a CSV base."""

    canonical_route = _logical_template_route(route)
    return frozenset(_identity(canonical_route, row) for row in rows)


def _join_shards(
    root: Path,
    paths: Sequence[Path],
    *,
    snapshot_closures: Mapping[str, frozenset[tuple[str, str, str]]] | None = None,
    workers: int | None = _DEFAULT_WORKERS,
) -> tuple[dict[str, _RowsFile], tuple[MergeConflict, ...]]:
    groups: dict[str, list[tuple[int, int, Path]]] = {}
    conflicts: list[MergeConflict] = []
    for path in paths:
        relative = _canonical_relative(path, root)
        info = _shard_info(relative)
        if info is None:
            continue
        base, part, total = info
        groups.setdefault(base, []).append((part, total, path))

    # Validate all shard sets first so malformed/incomplete groups preserve the
    # old fail-closed behavior without reading files that cannot be joined.
    pending: dict[str, tuple[str, tuple[Path, ...]]] = {}
    for base, members in sorted(groups.items()):
        totals = {total for _, total, _ in members}
        total = next(iter(totals)) if len(totals) == 1 else -1
        if total <= 0 or len(totals) != 1:
            conflicts.append(
                MergeConflict(base, "invalid_shard_set", "", "", "inconsistent shard totals")
            )
            continue
        part_groups: dict[int, list[Path]] = {}
        for part, _part_total, path in members:
            part_groups.setdefault(part, []).append(path)
        duplicate_parts = {
            part: tuple(sorted(paths, key=lambda item: _canonical_relative(item, root)))
            for part, paths in part_groups.items()
            if len(paths) > 1
        }
        if duplicate_parts:
            detail = "; ".join(
                f"part={part}: "
                + ", ".join(_canonical_relative(path, root) for path in paths)
                for part, paths in sorted(duplicate_parts.items())
            )
            conflicts.append(
                MergeConflict(base, "duplicate_shard_part", "", "", detail)
            )
            continue
        parts = {part: paths[0] for part, paths in part_groups.items()}
        expected = set(range(1, total + 1))
        # A ParaTranz export can occasionally put an entire canonical JSON
        # snapshot in one file while retaining an old ``__ptpart-001-of-002``
        # basename.  The basename alone is not evidence either way.  Accept
        # that shape only when the exact route/key/original set closes against
        # the current registry; otherwise preserve the explicit incomplete
        # shard conflict.
        if len(members) == 1 and snapshot_closures is not None:
            # A single stale-looking shard can be a complete canonical
            # snapshot, but only the exact closure check below can establish
            # that.  Queue its read alongside other independent routes.
            pending[base] = ("canonical", (members[0][2],))
            continue
        if set(parts) != expected:
            missing = sorted(expected - set(parts))
            extra = sorted(set(parts) - expected)
            detail = f"missing={missing}" if missing else f"unexpected={extra}"
            conflicts.append(MergeConflict(base, "incomplete_shard_set", "", "", detail))
            continue
        pending[base] = (
            "parts",
            tuple(parts[part] for part in range(1, total + 1)),
        )

    read_paths = [
        path
        for base in sorted(pending)
        for path in pending[base][1]
    ]
    loaded_rows = _ordered_parallel_map(_read_json_rows, read_paths, workers=workers)
    rows_by_path = dict(zip(read_paths, loaded_rows))

    result: dict[str, _RowsFile] = {}
    for base in sorted(pending):
        kind, member_paths = pending[base]
        if kind == "canonical":
            path = member_paths[0]
            sole_rows = rows_by_path[path]
            canonical_route = _logical_template_route(base)
            expected_identities = _lookup_expected_closure(snapshot_closures or {}, base)
            actual_identities = _snapshot_identity_closure(base, sole_rows)
            if (
                expected_identities is not None
                and len(sole_rows) == len(actual_identities)
                and actual_identities == expected_identities
            ):
                result[base] = _RowsFile(
                    base,
                    path,
                    sole_rows,
                    "template-canonical-snapshot",
                )
                continue
            if expected_identities is not None:
                missing = len(expected_identities - actual_identities)
                extra = len(actual_identities - expected_identities)
                duplicate = len(sole_rows) - len(actual_identities)
                detail = (
                    "identity closure mismatch: "
                    f"missing={missing}, extra={extra}, duplicate={duplicate}"
                )
            else:
                detail = f"no registry route identity closure for {canonical_route}"
            conflicts.append(MergeConflict(base, "incomplete_shard_set", "", "", detail))
            continue

        joined: list[dict[str, Any]] = []
        for path in member_paths:
            joined.extend(rows_by_path[path])
        result[base] = _RowsFile(base, member_paths[0], tuple(joined), "template-shards")
    return result, tuple(conflicts)


def _load_complete(
    root: Path,
    *,
    workers: int | None = _DEFAULT_WORKERS,
) -> dict[str, _RowsFile]:
    root = root.resolve(strict=True)
    tasks: list[tuple[Path, Path, str]] = []
    for path in sorted(root.rglob("*"), key=lambda item: _canonical_relative(item, root)):
        if not path.is_file() or _shard_info(_canonical_relative(path, root)) is not None:
            continue
        relative = _canonical_relative(path, root)
        if path.suffix.lower() not in (".csv", ".json"):
            continue
        tasks.append((root, path, relative))
    loaded = _ordered_parallel_map(_read_complete_file_task, tasks, workers=workers)
    return {rows_file.route: rows_file for rows_file in loaded}


def _load_templates(
    root: Path,
    *,
    snapshot_closures: Mapping[str, frozenset[tuple[str, str, str]]] | None = None,
    workers: int | None = _DEFAULT_WORKERS,
) -> tuple[dict[str, _RowsFile], tuple[MergeConflict, ...]]:
    root = root.resolve(strict=True)
    ordinary_tasks: list[tuple[Path, str]] = []
    shard_paths: list[Path] = []
    for path in sorted(root.rglob("*.json"), key=lambda item: _canonical_relative(item, root)):
        relative = _canonical_relative(path, root)
        if _shard_info(relative) is not None:
            shard_paths.append(path)
            continue
        # Exchange metadata is not a translation route.
        if relative.endswith(".manifest.json") or relative.endswith(".report.json"):
            continue
        ordinary_tasks.append((path, relative))
    ordinary_files = _ordered_parallel_map(
        _read_template_file_task,
        ordinary_tasks,
        workers=workers,
    )
    ordinary = {rows_file.route: rows_file for rows_file in ordinary_files}
    joined, conflicts = _join_shards(
        root,
        shard_paths,
        snapshot_closures=snapshot_closures,
        workers=workers,
    )
    for route, rows_file in joined.items():
        if route in ordinary:
            conflicts += (
                MergeConflict(route, "duplicate_template_route", "", "", "ordinary and sharded route both exist"),
            )
            continue
        ordinary[route] = rows_file
    return ordinary, conflicts


def _template_source_route(
    template_route: str,
    complete_routes: set[str],
) -> str:
    """Resolve one template/shard name to an existing complete route.

    A normal export names a template ``<physical>.json``; a shard is named
    from ``Path.stem`` and therefore carries only the base ``<physical>``.
    The latter also occurs for a logical route that was already ``.json``
    (``story.__ptpart-001-of-002.json``).  Prefer an exact route, then the
    conventional physical route, and finally the logical route.  No text or
    row-position matching is involved.
    """

    candidates: list[str] = [template_route]
    if template_route.endswith(".json"):
        candidates.append(template_route[:-5])
    logical = _logical_template_route(template_route)
    candidates.append(logical)
    if logical.endswith(".json"):
        candidates.append(logical[:-5])
    for candidate in dict.fromkeys(candidates):
        if candidate in complete_routes:
            return candidate
    return template_route


def _route_aliases(route: str) -> tuple[str, ...]:
    """Return physical/logical aliases used for registry route ordering."""

    logical = _logical_template_route(route)
    aliases = [route, logical]
    if route.endswith(".json"):
        aliases.append(route[:-5])
    if logical.endswith(".json"):
        aliases.append(logical[:-5])
    return tuple(dict.fromkeys(aliases))


def _ordered_merge_routes(
    routes: Iterable[str],
    preferred_order: Sequence[str],
) -> tuple[str, ...]:
    """Order physical routes by registry order, then canonical path order."""

    available = set(routes)
    ordered: list[str] = []
    # Registry paths identify logical output routes.  Normalize them once and
    # resolve each preferred route against at most one physical input alias.
    preferred_aliases = tuple(
        (preferred, set(_route_aliases(preferred)))
        for preferred in preferred_order
    )
    for _preferred, aliases in preferred_aliases:
        matches = sorted(
            route
            for route in available
            if aliases.intersection(_route_aliases(route))
        )
        for route in matches:
            if route in available:
                available.remove(route)
                ordered.append(route)
    ordered.extend(sorted(available))
    return tuple(ordered)


def _duplicate_identities(route: str, rows: Sequence[Mapping[str, Any]], kind: str) -> tuple[set[tuple[str, str, str]], tuple[MergeConflict, ...]]:
    seen: set[tuple[str, str, str]] = set()
    duplicates: set[tuple[str, str, str]] = set()
    conflicts: list[MergeConflict] = []
    for row in rows:
        identity = _identity(route, row)
        if identity in seen:
            duplicates.add(identity)
        seen.add(identity)
    for route_name, key, original in sorted(duplicates):
        conflicts.append(
            MergeConflict(
                _logical_template_route(route_name),
                f"duplicate_{kind}_identity",
                key,
                original,
                "row occurrence is not uniquely addressable",
            )
        )
    return duplicates, tuple(conflicts)


def _prepare_route_task(
    task: tuple[str, _RowsFile | None, _RowsFile | None],
) -> _PreparedRoute:
    """Build exact-identity lookup tables for one route independently."""

    route, complete_file, template_file = task
    complete_rows = complete_file.rows if complete_file is not None else ()
    template_rows = template_file.rows if template_file is not None else ()
    duplicate_complete, complete_conflicts = _duplicate_identities(
        route, complete_rows, "complete"
    )
    duplicate_template, template_conflicts = _duplicate_identities(
        route, template_rows, "template"
    )
    complete_by_identity = {
        _identity(route, row): dict(row)
        for row in complete_rows
        if _identity(route, row) not in duplicate_complete
    }
    template_by_identity = {
        _identity(route, row): dict(row)
        for row in template_rows
        if _identity(route, row) not in duplicate_template
    }
    return _PreparedRoute(
        route,
        complete_by_identity,
        template_by_identity,
        frozenset(template_by_identity),
        complete_conflicts,
        template_conflicts,
    )


def _select_context(
    template_context: str | None,
    complete_context: str | None,
) -> str | None:
    """Select the structural context before the cleanup pass."""

    return (
        template_context
        if isinstance(template_context, str) and template_context
        else complete_context
    )


def _sanitize_context_worker(context: str | None) -> str | None:
    """Process-pool entry point for one independent context value."""

    return sanitize_context(context)


def _sanitize_contexts(
    contexts: Sequence[str | None],
    *,
    parallel: bool,
    workers: int | None = _DEFAULT_WORKERS,
) -> list[str | None]:
    """Sanitize contexts in input order, optionally using bounded processes.

    The default path remains a direct list comprehension for compatibility and
    low-volume calls.  ``Executor.map`` preserves ordering, while the fixed
    threshold bounds per-row scheduling overhead.  Worker exceptions are
    deliberately allowed to propagate to the caller before any output write.
    """

    effective_workers = _effective_workers(workers)
    context_workers = min(_CONTEXT_PARALLEL_WORKERS, effective_workers)
    if (
        not parallel
        or context_workers <= 1
        or len(contexts) < _CONTEXT_PARALLEL_MIN_ITEMS
    ):
        return [_sanitize_context_worker(context) for context in contexts]
    # Context cleanup is pure and order preserving.  Use a bounded pool per
    # merge invocation so the public ``workers`` setting constrains every
    # parallel seam and worker failures propagate before any output commit.
    with ThreadPoolExecutor(max_workers=context_workers) as executor:
        return list(executor.map(_sanitize_context_worker, contexts))


def _write_rows(output_root: Path, route: str, rows: Sequence[Mapping[str, Any]]) -> None:
    target = output_root.joinpath(*PurePosixPath(route).parts)
    target.parent.mkdir(parents=True, exist_ok=True)
    payload = json.dumps(list(rows), ensure_ascii=False, indent=2) + "\n"
    target.write_bytes(payload.encode("utf-8"))


def _path_exists(path: Path) -> bool:
    """Return whether a destination occupies a directory entry.

    ``Path.exists`` intentionally returns false for a dangling symlink.  A
    no-replace publication must treat that entry as occupied as well.
    """

    return os.path.lexists(str(path))


def _rename_without_overwrite(staging: Path, target: Path) -> None:
    """Atomically publish a staged path without replacing a concurrent target."""

    try:
        # On Windows os.rename maps to MoveFileEx without replacement.  Keep
        # this operation in one helper so all formal merge artifacts use the
        # same no-replace seam and tests can exercise the real executor/path.
        os.rename(staging, target)
    except FileExistsError as exc:
        raise Utf8MergeError(
            f"destination already exists; refusing to overwrite: {target}"
        ) from exc


def _report_bytes(report: Mapping[str, Any]) -> bytes:
    return (json.dumps(report, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


def _write_report_file(path: Path, payload: bytes) -> Path:
    """Write one report to a temporary sibling and return that staged path."""

    path.parent.mkdir(parents=True, exist_ok=True)
    if _path_exists(path):
        raise Utf8MergeError(f"conflict report already exists: {path}")
    descriptor, temporary_name = tempfile.mkstemp(
        prefix=f".{path.name}.staging-", dir=path.parent
    )
    temporary = Path(temporary_name)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(payload)
            stream.flush()
            os.fsync(stream.fileno())
    except BaseException:
        try:
            temporary.unlink()
        except OSError:
            pass
        raise
    return temporary


def _ensure_fresh_output(output_root: Path, inputs: Iterable[Path]) -> None:
    output = output_root.resolve(strict=False)
    if _path_exists(output):
        raise Utf8MergeError(f"output already exists: {output_root}")
    for source in inputs:
        source_resolved = source.resolve(strict=False)
        if output.is_relative_to(source_resolved) or source_resolved.is_relative_to(output):
            raise Utf8MergeError(f"output overlaps input: {output_root} <> {source}")


def _commit_output_rows(
    output_root: Path,
    outputs: Sequence[tuple[str, Sequence[Mapping[str, Any]]]],
    *,
    conflict_report: Path | None = None,
    report_payload: bytes | None = None,
) -> None:
    """Write formal routes and the optional conflict report transactionally.

    Routes are always serialized below a sibling staging directory.  When the
    report is inside that output directory it joins the same directory rename;
    an external report is staged first and published before the output tree.
    If the later no-replace directory publish fails, the report is removed so a
    failed transaction leaves neither formal artifact behind.
    """

    if conflict_report is None and not outputs:
        return
    output_root = Path(output_root)
    parent = output_root.parent
    parent.mkdir(parents=True, exist_ok=True)
    output_absolute = output_root.resolve(strict=False)
    report_absolute = (
        Path(conflict_report).resolve(strict=False) if conflict_report is not None else None
    )
    report_inside_output = bool(
        report_absolute is not None
        and report_absolute != output_absolute
        and report_absolute.is_relative_to(output_absolute)
    )
    staging: Path | None = None
    staged_report: Path | None = None
    published_report = False
    try:
        if report_absolute is not None and report_payload is None:
            raise Utf8MergeError("conflict report payload is required")
        if report_absolute is not None and _path_exists(report_absolute):
            raise Utf8MergeError(f"conflict report already exists: {report_absolute}")
        staging = Path(
            tempfile.mkdtemp(prefix=f".{output_root.name}.staging-", dir=parent)
        )
        for route, rows in outputs:
            _write_rows(staging, route, rows)
        if report_inside_output:
            assert report_absolute is not None
            relative_report = report_absolute.relative_to(output_absolute)
            report_target = staging.joinpath(*relative_report.parts)
            report_target.parent.mkdir(parents=True, exist_ok=True)
            report_target.write_bytes(report_payload or b"")
            with report_target.open("r+b") as stream:
                stream.flush()
                os.fsync(stream.fileno())
        elif report_absolute is not None:
            staged_report = _write_report_file(report_absolute, report_payload or b"")
            _rename_without_overwrite(staged_report, report_absolute)
            staged_report = None
            published_report = True
        if outputs or report_inside_output:
            _rename_without_overwrite(staging, output_root)
            staging = None
        elif staging is not None:
            shutil.rmtree(staging, ignore_errors=True)
            staging = None
    except BaseException:
        if staged_report is not None:
            try:
                staged_report.unlink()
            except OSError:
                pass
        if published_report and report_absolute is not None:
            try:
                report_absolute.unlink()
            except OSError:
                pass
        if staging is not None:
            shutil.rmtree(staging, ignore_errors=True)
        raise


def _commit_conflict_report(path: Path, payload: bytes) -> None:
    """Publish a report alone with the same no-replace primitive."""

    target = Path(path).resolve(strict=False)
    staged: Path | None = _write_report_file(target, payload)
    try:
        assert staged is not None
        _rename_without_overwrite(staged, target)
        staged = None
    finally:
        if staged is not None:
            try:
                staged.unlink()
            except OSError:
                pass


def merge_utf8_translations(
    complete_root: Path,
    template_root: Path,
    *,
    output_dir: Path | None = None,
    conflict_report: Path | None = None,
    registry_path: Path | None = None,
    template_snapshot: object | None = None,
    expected_identities: object | None = None,
    template_authority: bool = False,
    parallel_context: bool = False,
    workers: int | None = _DEFAULT_WORKERS,
) -> Utf8MergeResult:
    """Merge complete-sentence translations into the template tree.

    ``template_root`` supplies row order and synthetic template rows.  The
    complete tree supplies a translation only when its exact identity matches
    one template row and the complete row carries an explicit value.  Empty
    stage-zero values are untranslated; an empty positive-stage value is the
    existing explicit-delete form.  Non-empty values, including ASCII
    punctuation and spaces, are always retained exactly.  When
    ``template_authority`` is explicit, the template tree is the current
    author input: its non-empty values and positive-stage intentional empty
    values are retained, while complete rows only backfill untranslated
    template values at the same exact identity. The historical complete-first
    default is unchanged.
    When
    ``workers`` bounds independent file reads, JSON parsing and route-index
    preparation to at most eight threads.  ``parallel_context`` remains an
    opt-in context-cleanup setting; both modes preserve route and row order.
    """

    effective_workers = _effective_workers(workers)

    authority_count = sum(
        value is not None
        for value in (registry_path, template_snapshot, expected_identities)
    )
    if authority_count > 1:
        raise Utf8MergeError(
            "supply only one of registry_path, template_snapshot, expected_identities"
        )
    complete = _load_complete(complete_root, workers=effective_workers)
    if template_snapshot is not None:
        snapshot_closures = _snapshot_identity_closures(template_snapshot)
    elif expected_identities is not None:
        snapshot_closures = _explicit_identity_closures(expected_identities)
    else:
        # An ancestor registry describes the current release, not necessarily
        # the exchange snapshot being merged.  Auto-discovering it can accept
        # a stale/mislabeled shard against a larger release route.  Registry
        # closure is therefore an explicit fallback; callers that have the
        # export result should pass ``template_snapshot`` instead.
        authority_path = registry_path
        snapshot_closures = (
            _load_registry_identity_closures(Path(authority_path))
            if authority_path is not None
            else None
        )
    templates, shard_conflicts = _load_templates(
        template_root,
        snapshot_closures=snapshot_closures,
        workers=effective_workers,
    )
    if output_dir is not None:
        _ensure_fresh_output(output_dir, (Path(complete_root), Path(template_root)))

    routes: list[MergeRouteResult] = []
    all_conflicts: list[MergeConflict] = list(shard_conflicts)
    complete_routes = set(complete)
    template_routes: dict[str, _RowsFile] = {}
    template_sources: dict[str, list[_RowsFile]] = {}
    for route, rows_file in templates.items():
        # Normal template exports append .json to the complete route.  A
        # sharded route is named after Path.stem and may therefore be either
        # a physical CSV base or the stem of an already-JSON route.
        source_route = _template_source_route(route, complete_routes)
        template_sources.setdefault(source_route, []).append(rows_file)

    # A normal route and a canonical joined shard can both resolve to the
    # same complete route (for example ``x.csv.json`` and ``x.csv``).  Neither
    # source is privileged: choosing one would silently discard translations.
    # Fail closed and leave the duplicate in the deterministic report.
    for source_route, candidates in sorted(template_sources.items()):
        if len(candidates) > 1:
            names = ", ".join(sorted(item.route for item in candidates))
            all_conflicts.append(
                MergeConflict(
                    source_route,
                    "duplicate_template_source_route",
                    "",
                    "",
                    f"multiple template sources: {names}",
                )
            )
            continue
        template_routes[source_route] = candidates[0]

    route_order = _load_registry_route_order(Path(registry_path) if registry_path is not None else None)
    merge_routes = _ordered_merge_routes(
        complete_routes | set(template_routes),
        route_order,
    )
    prepared = _ordered_parallel_map(
        _prepare_route_task,
        tuple(
            (
                route,
                complete.get(route),
                template_routes.get(route),
            )
            for route in merge_routes
        ),
        workers=effective_workers,
    )

    # Every physical route is eventually written under its canonical logical
    # JSON name.  Detect aliases up front so one merge cannot overwrite the
    # same formal file twice (for example ``story.csv`` and
    # ``story.csv.json``).  Colliding routes remain visible in the report but
    # block the output transaction altogether.
    canonical_targets: dict[str, list[str]] = {}
    for route in merge_routes:
        template_file = template_routes.get(route)
        if template_file is None:
            continue
        target = _template_output_route(route, template_file.route)
        canonical_targets.setdefault(target, []).append(route)
    duplicate_canonical_targets = {
        target: tuple(routes)
        for target, routes in canonical_targets.items()
        if len(routes) > 1
    }
    for target, physical_routes in sorted(duplicate_canonical_targets.items()):
        all_conflicts.append(
            MergeConflict(
                target,
                "duplicate_canonical_route",
                "",
                "",
                f"multiple physical routes: {', '.join(physical_routes)}",
            )
        )

    if conflict_report is not None and output_dir is not None:
        report_target = Path(conflict_report).resolve(strict=False)
        output_target = Path(output_dir).resolve(strict=False)
        if report_target == output_target:
            raise Utf8MergeError("conflict report must not overwrite output route directory")
        for target in canonical_targets:
            route_target = output_target.joinpath(*PurePosixPath(target).parts)
            same_route = os.path.normcase(str(report_target)) == os.path.normcase(str(route_target))
            overlaps_route = (
                report_target.is_relative_to(route_target)
                or route_target.is_relative_to(report_target)
            )
            if same_route or overlaps_route:
                raise Utf8MergeError(
                    f"conflict report must not overlap route: {target}"
                )

    pending_outputs: list[tuple[str, Sequence[Mapping[str, Any]]]] = []

    for route, prepared_route in zip(merge_routes, prepared):
        # The complete tree is physically CSV-named, while all downstream
        # template/export consumers address the logical JSON route.  Keep
        # matching on ``route`` (the physical complete-file key), but expose
        # only the canonical route in the in-memory result and conflicts.
        logical_route = _logical_template_route(route)
        complete_file = complete.get(route)
        template_file = template_routes.get(route)
        route_conflicts: list[MergeConflict] = []
        if complete_file is None:
            output_rows: list[dict[str, Any]] = []
            template_rows = template_file.rows if template_file else ()
            cleaned_contexts = _sanitize_contexts(
                [row.get("context") for row in template_rows],
                parallel=parallel_context,
                workers=effective_workers,
            )
            context_cleaned = 0
            for raw_template, cleaned_context in zip(template_rows, cleaned_contexts):
                row = dict(raw_template)
                if cleaned_context != row.get("context"):
                    context_cleaned += 1
                row["context"] = cleaned_context
                output_rows.append(row)
            rows = tuple(output_rows)
            route_conflicts.append(MergeConflict(logical_route, "template_only_route", "", "", "no exact complete route"))
            routes.append(MergeRouteResult(logical_route, 0, len(rows), 0, 0, 0, context_cleaned, tuple(route_conflicts), rows))
            all_conflicts.extend(route_conflicts)
            if (
                output_dir is not None
                and template_file is not None
                and _template_output_route(route, template_file.route)
                not in duplicate_canonical_targets
            ):
                pending_outputs.append(
                    (_template_output_route(route, template_file.route), rows)
                )
            continue
        if template_file is None:
            route_conflicts.append(MergeConflict(logical_route, "complete_only_route", "", "", "no exact template route"))
            routes.append(MergeRouteResult(logical_route, len(complete_file.rows), 0, 0, 0, 0, 0, tuple(route_conflicts), ()))
            all_conflicts.extend(route_conflicts)
            continue

        route_conflicts.extend(prepared_route.complete_conflicts)
        route_conflicts.extend(prepared_route.template_conflicts)
        complete_by_identity = prepared_route.complete_by_identity
        template_identities = prepared_route.template_identities
        # Keep the original row available by exact identity.  The previous
        # implementation searched the complete template sequence for every
        # template-only identity, turning a large route with many synthetic
        # rows into an avoidable O(n²) pass.
        template_rows_by_identity = prepared_route.template_by_identity
        output_rows: list[dict[str, Any]] = []
        exact_matches = backfilled = complete_wins = context_cleaned = 0
        selected_contexts: list[str | None] = []
        for raw_template in template_file.rows:
            row = dict(raw_template)
            identity = _identity(route, row)
            complete_row = complete_by_identity.get(identity)
            if complete_row is not None and identity in template_identities:
                exact_matches += 1
                complete_translation = str(complete_row["translation"])
                template_translation = str(row["translation"])
                template_has_author_value = (
                    template_translation != "" or _translation_is_explicit(row)
                )
                if _translation_is_explicit(complete_row) and not (
                    template_authority and template_has_author_value
                ):
                    if complete_translation != template_translation:
                        if not template_translation:
                            backfilled += 1
                        else:
                            # ``complete_wins`` is deliberately the conflict
                            # count; empty-template backfills are reported
                            # independently so the two acceptance numbers do
                            # not double-count one row.
                            complete_wins += 1
                        row["translation"] = complete_translation
                selected_contexts.append(
                    _select_context(row.get("context"), complete_row.get("context"))
                )
            else:
                selected_contexts.append(row.get("context"))
            output_rows.append(row)

        cleaned_contexts = _sanitize_contexts(
            selected_contexts,
            parallel=parallel_context,
            workers=effective_workers,
        )
        for row, cleaned_context, selected_context in zip(
            output_rows,
            cleaned_contexts,
            selected_contexts,
        ):
            row["context"] = cleaned_context
            if cleaned_context != selected_context:
                context_cleaned += 1

        complete_only = sorted(set(complete_by_identity) - template_identities)
        for identity in complete_only:
            _, key, original = identity
            source = complete_by_identity[identity]
            route_conflicts.append(
                MergeConflict(logical_route, "unmatched_complete_identity", key, original, "exact template identity missing", str(source["translation"]), "")
            )
        template_only = sorted(template_identities - set(complete_by_identity))
        for _, key, original in template_only:
            row = template_rows_by_identity[(route, key, original)]
            # Synthetic template rows are intentionally absent from the legacy
            # complete tree.  They are carried forward, not reported as an
            # unresolved conflict.  A non-synthetic template row with no exact
            # complete identity, however, needs operator attention.
            if not _is_synthetic_template_key(key):
                route_conflicts.append(
                    MergeConflict(
                        logical_route,
                        "unmatched_template_identity",
                        key,
                        original,
                        "exact complete identity missing",
                        "",
                        str(row["translation"]),
                    )
                )

        route_conflicts.sort(key=lambda item: (item.kind, item.key, item.original))
        route_result = MergeRouteResult(
            logical_route,
            len(complete_file.rows),
            len(template_file.rows),
            exact_matches,
            backfilled,
            complete_wins,
            context_cleaned,
            tuple(route_conflicts),
            tuple(output_rows),
        )
        routes.append(route_result)
        all_conflicts.extend(route_conflicts)

        if (
            output_dir is not None
            and _template_output_route(route, template_file.route)
            not in duplicate_canonical_targets
        ):
            # Write the canonical joined route.  Shards are intentionally not
            # reproduced: the output is one canonical file per route.
            pending_outputs.append(
                (_template_output_route(route, template_file.route), output_rows)
            )

    all_conflicts.sort(key=lambda item: (item.route, item.kind, item.key, item.original, item.detail))
    result = Utf8MergeResult(tuple(routes), tuple(all_conflicts), output_dir)
    report_payload = _report_bytes(result.report()) if conflict_report is not None else None
    publication_blocked = any(
        item.kind in _PUBLICATION_BLOCKING_CONFLICTS for item in all_conflicts
    )
    if output_dir is not None and not publication_blocked:
        _commit_output_rows(
            output_dir,
            pending_outputs,
            conflict_report=conflict_report,
            report_payload=report_payload,
        )
    elif conflict_report is not None and report_payload is not None:
        # A fatal identity/route conflict must leave formal route files absent,
        # but its diagnostic report is still useful.  An external report can
        # be committed independently; an in-tree report is committed as a
        # report-only output tree, so no route is published with the conflict.
        if output_dir is None:
            _commit_conflict_report(conflict_report, report_payload)
        else:
            report_target = Path(conflict_report).resolve(strict=False)
            output_target = Path(output_dir).resolve(strict=False)
            if report_target.is_relative_to(output_target):
                _commit_output_rows(
                    output_dir,
                    (),
                    conflict_report=conflict_report,
                    report_payload=report_payload,
                )
            else:
                _commit_conflict_report(conflict_report, report_payload)
    return result


merge_utf8 = merge_utf8_translations


__all__ = [
    "SCHEMA",
    "MergeConflict",
    "MergeRouteResult",
    "Utf8MergeError",
    "Utf8MergeResult",
    "merge_utf8",
    "merge_utf8_translations",
    "sanitize_context",
]
