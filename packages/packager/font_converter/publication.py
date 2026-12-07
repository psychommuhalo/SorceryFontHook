"""Rollback-capable same-volume publication for generated artifacts."""

from __future__ import annotations

import os
import stat
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Iterable


_RESERVED = {
    "CON", "PRN", "AUX", "NUL", "CLOCK$",
    *(f"COM{index}" for index in range(1, 10)),
    *(f"LPT{index}" for index in range(1, 10)),
}


@dataclass(frozen=True)
class PublicationArtifact:
    path: Path
    data: bytes
    validator: Callable[[bytes], None]

    def __post_init__(self) -> None:
        object.__setattr__(self, "path", Path(self.path))
        if not isinstance(self.data, bytes):
            raise ValueError("artifact data must be bytes")
        if not callable(self.validator):
            raise ValueError("artifact validator must be callable")


@dataclass
class _State:
    artifact: PublicationArtifact
    temporary: Path
    backup: Path
    had_final: bool
    backup_moved: bool = False
    published: bool = False


def _checkpoint(phase: str, path: Path) -> None:
    """Fault-injection boundary used by transaction tests."""


def _is_reparse(path: Path) -> bool:
    if path.is_symlink():
        return True
    try:
        attributes = os.lstat(path).st_file_attributes
    except (AttributeError, FileNotFoundError):
        return False
    return bool(attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def _validate_final_path(path: Path) -> None:
    basename = path.name.split(".", 1)[0].upper()
    if basename in _RESERVED:
        raise ValueError(f"reserved Windows output basename: {basename}")
    if path.exists() and path.is_dir():
        raise ValueError(f"final output path is a directory: {path.name}")
    if _is_reparse(path):
        raise ValueError(f"final output path is a reparse point: {path.name}")


def _remove_exact(path: Path) -> None:
    try:
        path.unlink()
    except FileNotFoundError:
        pass


def _check_artifact_bytes(state: _State, path: Path) -> bytes:
    data = path.read_bytes()
    if data != state.artifact.data:
        raise ValueError(f"published bytes changed for {state.artifact.path.name}")
    return data


def _rollback(states: tuple[_State, ...], original: BaseException) -> None:
    errors: list[BaseException] = []
    for state in reversed(states):
        try:
            if state.backup_moved and state.backup.exists():
                os.replace(state.backup, state.artifact.path)
            elif state.published:
                _remove_exact(state.artifact.path)
        except BaseException as error:
            errors.append(error)
        try:
            _remove_exact(state.temporary)
        except BaseException as error:
            errors.append(error)

    # Retry only the exact transaction-owned paths after all independent cleanup ran.
    for state in reversed(states):
        try:
            if state.backup_moved and state.backup.exists():
                os.replace(state.backup, state.artifact.path)
            elif state.published and not state.had_final:
                _remove_exact(state.artifact.path)
            _remove_exact(state.temporary)
            if not state.had_final:
                _remove_exact(state.backup)
        except BaseException as error:
            errors.append(error)
    for error in errors:
        try:
            original.add_note(f"rollback cleanup error: {error}")
        except AttributeError:
            break


def publish_artifacts(artifacts: Iterable[PublicationArtifact]) -> None:
    """Publish all artifacts as one rollback transaction."""

    artifacts = tuple(artifacts)
    if not artifacts:
        raise ValueError("publication requires at least one artifact")
    if any(not isinstance(artifact, PublicationArtifact) for artifact in artifacts):
        raise ValueError("artifacts must contain PublicationArtifact values")
    folded: set[str] = set()
    transaction_id = uuid.uuid4().hex
    states = []
    for artifact in artifacts:
        artifact.path.parent.mkdir(parents=True, exist_ok=True)
        _validate_final_path(artifact.path)
        key = str(artifact.path.resolve()).casefold()
        if key in folded:
            raise ValueError(f"duplicate final output path: {artifact.path}")
        folded.add(key)
        temporary = artifact.path.with_name(f".{artifact.path.name}.{transaction_id}.tmp")
        backup = artifact.path.with_name(f".{artifact.path.name}.{transaction_id}.bak")
        if temporary.exists() or backup.exists():
            raise ValueError("transaction-owned staging path already exists")
        states.append(_State(artifact, temporary, backup, artifact.path.exists()))
    states = tuple(states)

    committed = False
    try:
        for state in states:
            _checkpoint("before_stage", state.artifact.path)
            with state.temporary.open("xb") as stream:
                stream.write(state.artifact.data)
                stream.flush()
                os.fsync(stream.fileno())
            _checkpoint("after_stage", state.artifact.path)
            _checkpoint("before_stage_validate", state.artifact.path)
            state.artifact.validator(_check_artifact_bytes(state, state.temporary))
            _checkpoint("after_stage_validate", state.artifact.path)

        for state in states:
            _checkpoint("before_backup", state.artifact.path)
            if state.had_final:
                state.backup_moved = True
                os.replace(state.artifact.path, state.backup)
            _checkpoint("after_backup", state.artifact.path)

        for state in states:
            _checkpoint("before_publish", state.artifact.path)
            state.published = True
            os.replace(state.temporary, state.artifact.path)
            _checkpoint("after_publish", state.artifact.path)

        for state in states:
            _checkpoint("before_published_validate", state.artifact.path)
            _check_artifact_bytes(state, state.artifact.path)
            _checkpoint("after_published_validate", state.artifact.path)
        committed = True
    except BaseException as error:
        _rollback(states, error)
        raise

    if committed:
        cleanup_errors = []
        for state in states:
            try:
                _remove_exact(state.backup)
            except OSError as error:
                cleanup_errors.append(error)
        if cleanup_errors:
            for state in states:
                try:
                    _remove_exact(state.backup)
                except OSError:
                    pass
            if any(state.backup.exists() for state in states):
                raise OSError("outputs committed but backup cleanup failed")


__all__ = ("PublicationArtifact", "publish_artifacts")
