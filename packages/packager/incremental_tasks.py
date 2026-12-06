"""Deterministic content-addressed tasks for localization build artifacts."""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import stat
import tempfile
import time
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Iterable, Mapping

from packages.packager.build_contracts import _sha256_file, canonical_json_bytes, safe_relative

CACHE_MANIFEST_SCHEMA = "sorcery-localization-task-cache/v1"
_SAFE_SCHEMA = re.compile(r"[A-Za-z0-9._-]+\Z")


def _canonical_digest(value: Any) -> str:
    return hashlib.sha256(canonical_json_bytes(value)).hexdigest()


def _is_reparse_point(path: Path) -> bool:
    metadata = os.lstat(path)
    return stat.S_ISLNK(metadata.st_mode) or bool(
        getattr(metadata, "st_file_attributes", 0) & 0x400
    )


def _reject_reparse_components(path: Path, label: str) -> Path:
    """Reject reparse points in the lexical path before following it.

    ``Path.resolve`` follows junctions and symlinks, so it cannot be used for
    publication destinations: a link in an existing ancestor could redirect a
    write outside the selected output root.  Walk the absolute lexical path
    instead and inspect each component with ``lstat``.  Missing descendants are
    left for the caller to create; any existing component is still checked.
    """

    absolute = Path(os.path.abspath(path))
    current = Path(absolute.anchor)
    for part in absolute.parts[1:]:
        current /= part
        try:
            if _is_reparse_point(current):
                raise ValueError(f"{label} contains a reparse point: {current}")
        except FileNotFoundError:
            # Once a component is absent, all following components are absent
            # as well.  The caller may safely create them after this check.
            break
    return absolute


def _reject_existing_reparse(path: Path, label: str) -> None:
    """Reject an existing final path if it is a symlink/junction/reparse point."""

    try:
        if _is_reparse_point(path):
            raise ValueError(f"{label} is a reparse point: {path}")
    except FileNotFoundError:
        return


@dataclass(frozen=True)
class LocalizationIdentity:
    root: Path
    paths: tuple[str, ...]
    digest: str

    def manifest(self, *, include_root: bool = False) -> dict[str, Any]:
        value: dict[str, Any] = {
            "digest": self.digest,
            "paths": list(self.paths),
        }
        if include_root:
            value["root"] = str(self.root)
        return value


def _checkout_root(project_root: Path) -> Path:
    """Return the primary checkout root when called from a linked worktree."""

    marker = project_root / ".git"
    if not marker.is_file():
        return project_root
    try:
        line = marker.read_text(encoding="utf-8").strip()
    except OSError:
        return project_root
    prefix = "gitdir: "
    if not line.startswith(prefix):
        return project_root
    git_dir = Path(line[len(prefix) :])
    if not git_dir.is_absolute():
        git_dir = project_root / git_dir
    git_dir = Path(os.path.abspath(git_dir))
    if git_dir.parent.name != "worktrees" or git_dir.parent.parent.name != ".git":
        return project_root
    return git_dir.parent.parent.parent


def developer_workspace_root(project_root: Path) -> Path:
    """Resolve the game/workspace root shared by a primary or linked checkout."""

    project_root = Path(project_root).resolve(strict=True)
    if not project_root.is_dir():
        raise ValueError("developer project root is not a directory")
    return _checkout_root(project_root).parent.resolve()


def _localization_identity(
    root: Path, expected_paths: Iterable[str] | None = None
) -> LocalizationIdentity:
    root = Path(os.path.abspath(root))
    if not root.is_dir() or _is_reparse_point(root):
        raise ValueError(f"authoritative Localization root is not a safe directory: {root}")
    actual: list[tuple[str, Path]] = []
    for path in root.rglob("*"):
        if _is_reparse_point(path):
            raise ValueError(f"authoritative Localization root contains a reparse point: {path}")
        if path.is_file() and path.suffix.casefold() == ".json":
            relative = path.relative_to(root).as_posix()
            safe_relative(relative, "task output path")
            actual.append((relative, path))
    actual.sort(key=lambda item: item[0].encode("utf-8"))
    paths = tuple(relative for relative, _ in actual)
    if expected_paths is not None:
        expected = tuple(sorted((safe_relative(value, "task output path").as_posix() for value in expected_paths), key=lambda value: value.encode("utf-8")))
        if len(set(expected)) != len(expected) or paths != expected:
            raise ValueError("authoritative Localization JSON path set does not match the registry")
    digest = hashlib.sha256()
    for relative, path in actual:
        digest.update(relative.encode("utf-8"))
        digest.update(b"\0")
        # Include the file bytes in the tree identity directly.  Hashing each
        # file first and then feeding those digests into this digest creates a
        # hash-of-hashes and needlessly reads/allocates an intermediate value.
        # The stable relative path remains part of the stream, so renames and
        # content edits both invalidate the identity without size/mtime gates.
        with path.open("rb") as source:
            for chunk in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(chunk)
        digest.update(b"\0")
    return LocalizationIdentity(root.resolve(), paths, digest.hexdigest())


def localization_identity(
    root: Path, expected_paths: Iterable[str] | None = None
) -> LocalizationIdentity:
    """Hash the exact JSON set below an already selected Localization root."""

    return _localization_identity(root, expected_paths)


def resolve_authoritative_localization(
    anchor: Path,
    *,
    mode: str,
    expected_paths: Iterable[str] | None = None,
) -> LocalizationIdentity:
    """Resolve the one allowed Localization root for a developer or player run."""

    anchor = Path(anchor).resolve(strict=True)
    if mode == "developer":
        if not anchor.is_dir():
            raise ValueError("developer anchor must be the project directory")
        root = developer_workspace_root(anchor) / "Localization"
    elif mode == "player":
        if not anchor.is_file():
            raise ValueError("player anchor must be the installer executable")
        root = anchor.parent / "Localization"
    else:
        raise ValueError("localization mode must be 'developer' or 'player'")
    return _localization_identity(root, expected_paths)


@dataclass(frozen=True)
class TaskResult:
    task: str
    key: str
    path: Path
    hit: bool
    outputs: tuple[dict[str, Any], ...]


class _KeyLock:
    def __init__(self, path: Path, timeout: float) -> None:
        self.path = path
        self.timeout = timeout
        self._stream = None

    def __enter__(self) -> "_KeyLock":
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self._stream = self.path.open("a+b", buffering=0)
        self._stream.seek(0, os.SEEK_END)
        if self._stream.tell() == 0:
            self._stream.write(b"\0")
        deadline = time.monotonic() + self.timeout
        while True:
            try:
                self._lock()
                return self
            except OSError:
                if time.monotonic() >= deadline:
                    self._stream.close()
                    self._stream = None
                    raise TimeoutError(f"timed out waiting for task cache lock: {self.path}")
                time.sleep(0.01)

    def _lock(self) -> None:
        assert self._stream is not None
        self._stream.seek(0)
        if os.name == "nt":
            import msvcrt

            msvcrt.locking(self._stream.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl

            fcntl.flock(self._stream.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)

    def __exit__(self, *_: object) -> None:
        if self._stream is None:
            return
        self._stream.seek(0)
        if os.name == "nt":
            import msvcrt

            msvcrt.locking(self._stream.fileno(), msvcrt.LK_UNLCK, 1)
        else:
            import fcntl

            fcntl.flock(self._stream.fileno(), fcntl.LOCK_UN)
        self._stream.close()
        self._stream = None


class ContentAddressedCache:
    """A cache whose entries become visible only after complete verification."""

    def __init__(self, root: Path, schema: str, *, lock_timeout: float = 30.0) -> None:
        if not isinstance(schema, str) or not _SAFE_SCHEMA.fullmatch(schema):
            raise ValueError("cache schema must be a safe directory name")
        self.root = Path(root).resolve(strict=False)
        self.schema = schema
        self.schema_root = self.root / schema
        self.lock_timeout = lock_timeout

    def key(self, task: str, inputs: Mapping[str, Any]) -> str:
        if not isinstance(task, str) or not task:
            raise ValueError("task name must be a non-empty string")
        return _canonical_digest({"inputs": inputs, "schema": self.schema, "task": task})

    def run(
        self,
        task: str,
        inputs: Mapping[str, Any],
        builder: Callable[[Path], None],
        *,
        no_cache: bool = False,
    ) -> TaskResult:
        key = self.key(task, inputs)
        entry = self.schema_root / key
        lock = self.schema_root / ".locks" / f"{key}.lock"
        with _KeyLock(lock, self.lock_timeout):
            if entry.exists() and not no_cache:
                result = self._load(entry, task, key, inputs)
                if result is not None:
                    return TaskResult(task, key, entry, True, result)
                self._quarantine(entry, ".corrupt")
            elif entry.exists():
                self._quarantine(entry, ".discarded")
            return self._build(entry, task, key, inputs, builder)

    def _build(
        self,
        entry: Path,
        task: str,
        key: str,
        inputs: Mapping[str, Any],
        builder: Callable[[Path], None],
    ) -> TaskResult:
        staging_root = self.schema_root / ".staging"
        staging_root.mkdir(parents=True, exist_ok=True)
        staging = Path(tempfile.mkdtemp(prefix=f"{key}.", dir=staging_root))
        try:
            builder(staging)
            if (staging / "complete.json").exists():
                raise ValueError("task builder must not create complete.json")
            outputs = self._scan_outputs(staging)
            if not outputs:
                raise ValueError(f"task produced no outputs: {task}")
            manifest = {
                "inputs_sha256": _canonical_digest(inputs),
                "key": key,
                "outputs": list(outputs),
                "schema": CACHE_MANIFEST_SCHEMA,
                "task": task,
                "task_schema": self.schema,
            }
            complete = staging / "complete.json"
            complete.write_bytes(canonical_json_bytes(manifest))
            # ``_scan_outputs`` already performed the one content validation
            # needed for this freshly-built entry.  Re-loading the manifest
            # here would hash every output a second time before the entry is
            # published.  The entry is private staging under the per-key
            # lock, so the in-memory verified list is the authoritative result.
            entry.parent.mkdir(parents=True, exist_ok=True)
            os.replace(staging, entry)
            return TaskResult(task, key, entry, False, outputs)
        finally:
            if staging.exists():
                shutil.rmtree(staging, ignore_errors=True)

    def _scan_outputs(self, root: Path) -> tuple[dict[str, Any], ...]:
        outputs: list[dict[str, Any]] = []
        for path in sorted(root.rglob("*"), key=lambda item: item.relative_to(root).as_posix().encode("utf-8")):
            if _is_reparse_point(path):
                raise ValueError(f"task output contains a reparse point: {path}")
            if not path.is_file() or path.name == "complete.json" and path.parent == root:
                continue
            relative = path.relative_to(root).as_posix()
            safe_relative(relative, "task output path")
            # The digest is the content identity.  A cached byte count is
            # redundant (and becomes a needless rejection gate when a
            # producer changes its bookkeeping), so new manifests carry only
            # the path and one content digest.
            outputs.append({"path": relative, "sha256": _sha256_file(path)})
        return tuple(outputs)

    def _load(
        self, entry: Path, task: str, key: str, inputs: Mapping[str, Any]
    ) -> tuple[dict[str, Any], ...] | None:
        try:
            complete = entry / "complete.json"
            raw = complete.read_bytes()
            manifest = json.loads(raw.decode("utf-8"))
            if raw != canonical_json_bytes(manifest):
                return None
            outputs = manifest.get("outputs")
            # v1 manifests written before the size field was removed are
            # still usable.  Treat that field as legacy metadata only; do
            # not parse, compare, or otherwise gate on its value.
            normalized_outputs = self._normalize_outputs(outputs)
            normalized_manifest = dict(manifest)
            normalized_manifest["outputs"] = normalized_outputs
            if normalized_manifest != {
                "inputs_sha256": _canonical_digest(inputs),
                "key": key,
                "outputs": normalized_outputs,
                "schema": CACHE_MANIFEST_SCHEMA,
                "task": task,
                "task_schema": self.schema,
            }:
                return None
            return self._validate_outputs(entry, normalized_outputs)
        except (KeyError, OSError, TypeError, ValueError, UnicodeDecodeError, json.JSONDecodeError):
            return None

    @staticmethod
    def _normalize_outputs(outputs: Any) -> Any:
        if not isinstance(outputs, list):
            return outputs
        normalized: list[Any] = []
        for output in outputs:
            if isinstance(output, dict) and "size" in output:
                normalized.append(
                    {key: value for key, value in output.items() if key != "size"}
                )
            else:
                normalized.append(output)
        return normalized

    def _validate_outputs(
        self, root: Path, outputs: Any
    ) -> tuple[dict[str, Any], ...] | None:
        """Validate an entry's output manifest with one directory/content scan.

        The old path validated each listed file and then called
        ``_scan_outputs`` again to discover the actual set, hashing every
        output twice on cache hits.  Discovering and validating in one pass
        keeps the same path/reparse/content checks while making each output
        hash at most once.
        """
        if not isinstance(outputs, list):
            return None
        expected_paths: list[str] = []
        expected: dict[str, str] = {}
        for output in outputs:
            if not isinstance(output, dict) or set(output) != {"path", "sha256"}:
                return None
            relative = safe_relative(output["path"], "task output path").as_posix()
            digest = output["sha256"]
            if (
                relative == "complete.json"
                or not isinstance(digest, str)
                or not re.fullmatch(r"[0-9a-f]{64}", digest)
            ):
                return None
            if relative in expected:
                return None
            expected_paths.append(relative)
            expected[relative] = digest
        if expected_paths != sorted(expected_paths, key=lambda value: value.encode("utf-8")) or len(set(expected_paths)) != len(expected_paths):
            return None
        actual_paths: list[str] = []
        for path in sorted(
            root.rglob("*"),
            key=lambda item: item.relative_to(root).as_posix().encode("utf-8"),
        ):
            if _is_reparse_point(path):
                raise ValueError(f"cache entry contains a reparse point: {path}")
            if not path.is_file() or path.name == "complete.json" and path.parent == root:
                continue
            relative = safe_relative(path.relative_to(root).as_posix(), "task output path").as_posix()
            expected_output = expected.get(relative)
            if expected_output is None:
                return None
            digest = expected_output
            if _sha256_file(path) != digest:
                return None
            actual_paths.append(relative)
        if actual_paths != expected_paths:
            return None
        return tuple(outputs)

    def _quarantine(self, entry: Path, directory: str) -> None:
        quarantine = self.schema_root / directory
        quarantine.mkdir(parents=True, exist_ok=True)
        os.replace(entry, quarantine / f"{entry.name}.{uuid.uuid4().hex}")


@dataclass(frozen=True)
class _Task:
    inputs: Mapping[str, Any]
    builder: Callable[[Path, dict[str, TaskResult]], None]
    dependencies: tuple[str, ...]


class IncrementalTaskGraph:
    """Small dependency graph whose downstream keys include dependency keys."""

    def __init__(self, cache: ContentAddressedCache, *, no_cache: bool = False) -> None:
        self.cache = cache
        self.no_cache = no_cache
        self._tasks: dict[str, _Task] = {}

    def add(
        self,
        name: str,
        inputs: Mapping[str, Any],
        builder: Callable[[Path, dict[str, TaskResult]], None],
        dependencies: Iterable[str] = (),
    ) -> None:
        if name in self._tasks:
            raise ValueError(f"duplicate incremental task: {name}")
        self._tasks[name] = _Task(inputs, builder, tuple(dependencies))

    def run(self, name: str) -> TaskResult:
        return self._run(name, {}, set())

    def run_all(self) -> dict[str, TaskResult]:
        results: dict[str, TaskResult] = {}
        for name in self._tasks:
            self._run(name, results, set())
        return results

    def _run(
        self, name: str, results: dict[str, TaskResult], active: set[str]
    ) -> TaskResult:
        if name in results:
            return results[name]
        if name in active:
            raise ValueError(f"incremental task dependency cycle at {name}")
        try:
            task = self._tasks[name]
        except KeyError as error:
            raise ValueError(f"unknown incremental task: {name}") from error
        active.add(name)
        dependencies = {
            dependency: self._run(dependency, results, active)
            for dependency in task.dependencies
        }
        active.remove(name)
        key_inputs = {
            "dependencies": {dependency: result.key for dependency, result in dependencies.items()},
            "inputs": task.inputs,
        }

        def build(staging: Path) -> None:
            task.builder(staging, dependencies)

        result = self.cache.run(name, key_inputs, build, no_cache=self.no_cache)
        results[name] = result
        return result


def materialize_task(result: TaskResult, output_root: Path) -> tuple[Path, ...]:
    """Publish verified outputs, leaving byte-identical destination files untouched."""

    # Keep the lexical path.  Resolving first would hide a junction/symlink in
    # ``output_root`` or one of its ancestors and could redirect publication
    # outside the requested root.
    root = _reject_reparse_components(Path(output_root), "task output root")
    root.mkdir(parents=True, exist_ok=True)
    _reject_reparse_components(root, "task output root")
    if not root.is_dir():
        raise ValueError(f"task output root is not a directory: {root}")
    published: list[Path] = []
    for output in result.outputs:
        relative = safe_relative(output["path"], "task output path")
        source = result.path.joinpath(*relative.parts)
        destination = root.joinpath(*relative.parts)

        # Check both the parent chain and the final destination before any
        # reads or writes.  This rejects existing junctions even when they
        # currently resolve to a byte-identical file.
        _reject_reparse_components(destination.parent, "task output destination parent")
        _reject_existing_reparse(destination, "task output destination")
        if destination.is_file() and _sha256_file(destination) == output["sha256"]:
            published.append(destination)
            continue
        destination.parent.mkdir(parents=True, exist_ok=True)
        # Revalidate after mkdir: a pre-existing or concurrently introduced
        # reparse parent must never receive the temporary copy.
        _reject_reparse_components(destination.parent, "task output destination parent")
        if not destination.parent.is_dir():
            raise ValueError(
                f"task output destination parent is not a directory: {destination.parent}"
            )
        descriptor, temporary_name = tempfile.mkstemp(
            prefix=f".{destination.name}.", suffix=".tmp", dir=destination.parent
        )
        os.close(descriptor)
        try:
            _reject_reparse_components(destination.parent, "task output destination parent")
            _reject_existing_reparse(destination, "task output destination")
            shutil.copy2(source, temporary_name)
            _reject_reparse_components(destination.parent, "task output destination parent")
            _reject_existing_reparse(destination, "task output destination")
            os.replace(temporary_name, destination)
        except BaseException:
            try:
                os.unlink(temporary_name)
            except FileNotFoundError:
                pass
            raise
        published.append(destination)
    return tuple(published)
