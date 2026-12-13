"""Canonical release locks, reproducible ZIP files, and optional CI evidence."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile
from collections.abc import Mapping
from pathlib import Path, PurePosixPath
from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    from packages.packager.incremental_tasks import LocalizationIdentity

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from packages.packager.build_contracts import _sha256_file, canonical_json_bytes, safe_relative
from packages.packager.incremental_tasks import LocalizationIdentity, localization_identity
from packages.packager.release_inputs import TEMPLATE_DIRECTORY


LOCK_SCHEMA = "sorceryfont-hook-release-lock/v1"
ATTESTATION_SCHEMA = "sorceryfont-hook-release-attestation/v1"
LOCK_FILE_NAME = "release.lock.json"
ZIP_TIMESTAMP = (1980, 1, 1, 0, 0, 0)
ZIP_FILE_MODE = 0o100644


def write_canonical_json(path: str | Path, value: Any) -> None:
    """Atomically write deterministic UTF-8 JSON."""

    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    data = canonical_json_bytes(value)
    descriptor, temporary_name = tempfile.mkstemp(
        prefix=f".{destination.name}.", suffix=".tmp", dir=destination.parent
    )
    try:
        with os.fdopen(descriptor, "wb") as temporary:
            temporary.write(data)
            temporary.flush()
            os.fsync(temporary.fileno())
        os.replace(temporary_name, destination)
    except BaseException:
        try:
            os.unlink(temporary_name)
        except FileNotFoundError:
            pass
        raise


def _relative_files(root: Path, *, excluded: set[Path] | None = None) -> list[Path]:
    if not root.is_dir():
        raise ValueError(f"release root is not a directory: {root}")
    excluded = {path.resolve() for path in (excluded or set())}
    files: list[Path] = []
    names: set[str] = set()
    for path in root.rglob("*"):
        if path.resolve() in excluded:
            continue
        if path.is_symlink():
            raise ValueError(f"release root contains a symlink: {path}")
        if not path.is_file():
            continue
        relative = path.relative_to(root).as_posix()
        if relative in names:
            raise ValueError(f"duplicate package path: {relative}")
        names.add(relative)
        files.append(path)
    return sorted(files, key=lambda path: path.relative_to(root).as_posix())


def _file_entries(root: Path, *, exclude_lock: bool) -> list[dict[str, Any]]:
    entries: list[dict[str, Any]] = []
    for path in _relative_files(root):
        relative = path.relative_to(root).as_posix()
        if exclude_lock and relative == LOCK_FILE_NAME:
            continue
        entries.append(
            {"path": relative, "sha256": _sha256_file(path), "size": path.stat().st_size}
        )
    return entries


def _validate_authoritative_localization(identity: Any) -> None:
    if identity is None:
        raise ValueError("invalid authoritative Localization identity")
    if not isinstance(identity, dict):
        raise ValueError("invalid authoritative Localization identity")
    digest = identity.get("digest")
    paths = identity.get("paths")
    if (
        set(identity) != {"digest", "paths"}
        or not isinstance(digest, str)
        or len(digest) != 64
        or any(character not in "0123456789abcdef" for character in digest)
        or not isinstance(paths, list)
        or any(
            not isinstance(relative, str)
            or not relative
            or PurePosixPath(relative).is_absolute()
            or PurePosixPath(relative).as_posix() != relative
            or ".." in PurePosixPath(relative).parts
            for relative in paths
        )
        or paths != sorted(paths, key=lambda value: value.encode("utf-8"))
        or len(set(paths)) != len(paths)
    ):
        raise ValueError("invalid authoritative Localization identity")


def build_release_lock(
    staging_root: str | Path,
    metadata: dict[str, Any],
    *,
    authoritative_localization: LocalizationIdentity,
) -> dict[str, Any]:
    """Build a lock for all package files except ``release.lock.json`` itself.

    ``metadata`` is caller-provided, logical input evidence (game/OBB/fonts/locale/
    payload/tools).  It must not contain machine-local output paths when reproducible
    archives are required.
    """

    if not isinstance(metadata, dict):
        raise TypeError("release lock metadata must be an object")
    metadata = dict(metadata)
    metadata["authoritative_localization"] = authoritative_localization.manifest()
    _validate_authoritative_localization(metadata.get("authoritative_localization"))
    root = Path(staging_root)
    return {
        "metadata": metadata,
        "package": {"files": _file_entries(root, exclude_lock=True)},
        "schema": LOCK_SCHEMA,
    }


def verify_release_lock(lock_path: str | Path, root: str | Path) -> dict[str, Any]:
    """Verify a canonical lock and the exact non-lock package file set."""

    path = Path(lock_path)
    package_root = Path(root)
    expected_lock_path = package_root / LOCK_FILE_NAME
    if os.path.normcase(os.path.abspath(path)) != os.path.normcase(
        os.path.abspath(expected_lock_path)
    ):
        raise ValueError(
            "release lock path must be the package root lock: "
            f"{expected_lock_path}"
        )
    raw = path.read_bytes()
    try:
        lock = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError(f"invalid release lock JSON: {path}") from error
    if raw != canonical_json_bytes(lock):
        raise ValueError(f"release lock is not canonical UTF-8 JSON: {path}")
    if not isinstance(lock, dict) or lock.get("schema") != LOCK_SCHEMA:
        raise ValueError(f"unsupported release lock schema: {path}")
    metadata = lock.get("metadata")
    if not isinstance(metadata, dict):
        raise ValueError(f"release lock metadata is not an object: {path}")
    _validate_authoritative_localization(metadata.get("authoritative_localization"))
    package = lock.get("package")
    if not isinstance(package, dict) or not isinstance(package.get("files"), list):
        raise ValueError(f"release lock has no package file list: {path}")

    expected_entries = package["files"]
    expected_paths: list[str] = []
    for entry in expected_entries:
        if not isinstance(entry, dict):
            raise ValueError("release lock file entry is not an object")
        relative = entry.get("path")
        digest = entry.get("sha256")
        size = entry.get("size")
        if (
            not isinstance(relative, str)
            or not relative
            or relative == LOCK_FILE_NAME
            or Path(relative).as_posix() != relative
            or relative.startswith("/")
            or ".." in Path(relative).parts
            or not isinstance(digest, str)
            or len(digest) != 64
            or any(character not in "0123456789abcdef" for character in digest)
            or not isinstance(size, int)
            or size < 0
        ):
            raise ValueError(f"invalid release lock file entry: {entry!r}")
        expected_paths.append(relative)
    if expected_paths != sorted(expected_paths) or len(set(expected_paths)) != len(expected_paths):
        raise ValueError("release lock file paths are not unique ordinal order")

    actual_entries = _file_entries(package_root, exclude_lock=True)
    actual_paths = [entry["path"] for entry in actual_entries]
    if actual_paths != expected_paths:
        raise ValueError("release lock package file set differs from the package")
    for expected, actual in zip(expected_entries, actual_entries, strict=True):
        if expected["size"] != actual["size"]:
            raise ValueError(f"release lock size mismatch: {expected['path']}")
        if expected["sha256"] != actual["sha256"]:
            raise ValueError(f"release lock hash mismatch: {expected['path']}")
    return lock


def release_localization_identity(root: Path, registry_path: Path) -> LocalizationIdentity:
    if (root / TEMPLATE_DIRECTORY).is_dir():
        from packages.packager.validate_release_localization import validate_release_localization

        snapshot = validate_release_localization(root, registry_path)
        if snapshot is not None:
            return LocalizationIdentity(root.resolve(), snapshot.relative_paths, snapshot.canonical_sha256)
    registry = _read_json(registry_path)
    return localization_identity(root, expected_paths=tuple(registry['translation_paths']))


def verify_authoritative_localization(
    lock: dict[str, Any], localization_root: str | Path, localization_registry: str | Path
) -> None:
    """Require one copied Localization tree to equal the identity recorded in ``lock``."""

    metadata = lock.get("metadata")
    if not isinstance(metadata, dict):
        raise ValueError("release lock metadata is not an object")
    expected = metadata.get("authoritative_localization")
    _validate_authoritative_localization(expected)
    registry = _read_json(localization_registry)
    translation_paths = registry.get("translation_paths")
    if not isinstance(translation_paths, list) or not all(
        isinstance(item, str) for item in translation_paths
    ):
        raise ValueError("localization registry has no translation_paths")
    actual = release_localization_identity(Path(localization_root), Path(localization_registry)).manifest()
    if actual != expected:
        raise ValueError("authoritative Localization identity differs from release lock")


def write_deterministic_zip(root: str | Path, output: str | Path) -> None:
    """Create a ZIP with fixed entry order, timestamp, attributes and compression."""

    source_root = Path(root)
    destination = Path(output)
    destination.parent.mkdir(parents=True, exist_ok=True)
    files = _relative_files(source_root, excluded={destination})
    descriptor, temporary_name = tempfile.mkstemp(
        prefix=f".{destination.name}.", suffix=".tmp", dir=destination.parent
    )
    os.close(descriptor)
    try:
        with zipfile.ZipFile(
            temporary_name,
            mode="w",
            compression=zipfile.ZIP_DEFLATED,
            compresslevel=9,
            allowZip64=False,
            strict_timestamps=True,
        ) as archive:
            for path in files:
                relative = path.relative_to(source_root).as_posix()
                info = zipfile.ZipInfo(relative, date_time=ZIP_TIMESTAMP)
                info.create_system = 3
                info.external_attr = ZIP_FILE_MODE << 16
                info.internal_attr = 0
                method = zipfile.ZIP_STORED if path.suffix.lower() in {".zlib", ".png"} else zipfile.ZIP_DEFLATED
                info.compress_type = method
                with path.open("rb") as source:
                    archive.writestr(
                        info,
                        source.read(),
                        compress_type=method,
                        compresslevel=9,
                    )
        os.replace(temporary_name, destination)
    except BaseException:
        try:
            os.unlink(temporary_name)
        except FileNotFoundError:
            pass
        raise


def write_locale_zip(members: Mapping[str, bytes], output: Path) -> None:
    """Write in-memory update members using methods supported by the manager."""
    if "localization/locale.sfhpak" in members:
        encoder = shutil.which("7z") or shutil.which("7zz")
        if not encoder and os.name == "nt":
            installed = Path(os.environ["ProgramFiles"]) / "7-Zip/7z.exe"
            if installed.is_file():
                encoder = str(installed)
        if encoder:
            # The manager reads standard Deflate. Fix DOS timestamps before encoding.
            stamp = time.mktime((*ZIP_TIMESTAMP, 0, 0, -1))
            with tempfile.TemporaryDirectory(dir=output.parent) as directory:
                work = Path(directory).resolve()
                for name, data in members.items():
                    path = work / safe_relative(name, "update ZIP member")
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(data)
                    os.utime(path, (stamp, stamp))
                archive = work / "locale.zip"
                subprocess.run([encoder, "a", "-tzip", "-mm=Deflate", "-mx=9", "-mmt=1",
                                "-mtc=off", str(archive), "--", *sorted(members)], cwd=work,
                               stdout=subprocess.DEVNULL, check=True)
                os.replace(archive, output)
            return
    with zipfile.ZipFile(output, "w", allowZip64=False) as archive:
        for name, data in sorted(members.items()):
            info = zipfile.ZipInfo(name, date_time=ZIP_TIMESTAMP)
            info.create_system = 3
            info.external_attr = ZIP_FILE_MODE << 16
            method = zipfile.ZIP_STORED if name.endswith((".zlib", ".png")) else zipfile.ZIP_DEFLATED
            archive.writestr(info, data, compress_type=method, compresslevel=9)


def build_external_attestation(
    zip_path: str | Path, lock_path: str | Path, output: str | Path
) -> dict[str, Any]:
    """Write unsigned CI evidence outside the ZIP, avoiding a hash cycle."""

    archive = Path(zip_path)
    lock = Path(lock_path)
    if not archive.is_file() or not lock.is_file():
        raise ValueError("attestation requires an existing ZIP and release lock")
    attestation = {
        "release_lock": {"sha256": _sha256_file(lock)},
        "schema": ATTESTATION_SCHEMA,
        "zip": {"sha256": _sha256_file(archive), "size": archive.stat().st_size},
    }
    write_canonical_json(output, attestation)
    return attestation


def verify_external_attestation(
    zip_path: str | Path, lock_path: str | Path, attestation_path: str | Path
) -> dict[str, Any]:
    """Verify unsigned CI evidence for one exact ZIP and package lock."""

    archive = Path(zip_path)
    lock = Path(lock_path)
    attestation_file = Path(attestation_path)
    if not archive.is_file() or not lock.is_file() or not attestation_file.is_file():
        raise ValueError("attestation verification requires ZIP, lock, and attestation files")
    raw = attestation_file.read_bytes()
    try:
        attestation = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError(f"invalid external attestation JSON: {attestation_file}") from error
    if raw != canonical_json_bytes(attestation):
        raise ValueError(f"external attestation is not canonical UTF-8 JSON: {attestation_file}")
    expected = {
        "release_lock": {"sha256": _sha256_file(lock)},
        "schema": ATTESTATION_SCHEMA,
        "zip": {"sha256": _sha256_file(archive), "size": archive.stat().st_size},
    }
    if attestation != expected:
        raise ValueError("external attestation does not match the ZIP and release lock")
    return attestation


def _read_json(path: str | Path) -> dict[str, Any]:
    value = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(value, dict):
        raise ValueError(f"JSON object required: {path}")
    return value


def _main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)
    lock_parser = subparsers.add_parser("lock")
    # Kept as an optional compatibility marker for existing callers.  It has no
    # effect on lock creation and must not become a publication gate.
    lock_parser.add_argument("--ci-evidence", action="store_true")
    lock_parser.add_argument("--staging-root", required=True)
    lock_parser.add_argument("--metadata", required=True)
    lock_parser.add_argument("--localization-root", required=True)
    lock_parser.add_argument("--localization-registry", required=True)
    lock_parser.add_argument("--output", required=True)
    verify_parser = subparsers.add_parser("verify")
    verify_parser.add_argument("--lock", required=True)
    verify_parser.add_argument("--root", required=True)
    verify_parser.add_argument("--localization-root")
    verify_parser.add_argument("--localization-registry")
    zip_parser = subparsers.add_parser("zip")
    zip_parser.add_argument("--root", required=True)
    zip_parser.add_argument("--output", required=True)
    attestation_parser = subparsers.add_parser("attestation")
    # Kept as an optional compatibility marker for existing callers.  It has no
    # effect on attestation creation and must not become a publication gate.
    attestation_parser.add_argument("--ci-evidence", action="store_true")
    attestation_parser.add_argument("--zip", required=True)
    attestation_parser.add_argument("--lock", required=True)
    attestation_parser.add_argument("--output", required=True)
    verify_attestation_parser = subparsers.add_parser("verify-attestation")
    # Kept as an optional compatibility marker for existing callers.  It has no
    # effect on attestation verification and must not become a publication gate.
    verify_attestation_parser.add_argument("--ci-evidence", action="store_true")
    verify_attestation_parser.add_argument("--zip", required=True)
    verify_attestation_parser.add_argument("--lock", required=True)
    verify_attestation_parser.add_argument("--attestation", required=True)
    arguments = parser.parse_args()
    if arguments.command == "lock":
        registry = _read_json(arguments.localization_registry)
        translation_paths = registry.get("translation_paths")
        if not isinstance(translation_paths, list) or not all(
            isinstance(item, str) for item in translation_paths
        ):
            raise ValueError("localization registry has no translation_paths")
        lock = build_release_lock(
            arguments.staging_root,
            _read_json(arguments.metadata),
            authoritative_localization=release_localization_identity(
                Path(arguments.localization_root), Path(arguments.localization_registry)),
        )
        write_canonical_json(arguments.output, lock)
        print(json.dumps(lock, ensure_ascii=False, sort_keys=True, separators=(",", ":")))
    elif arguments.command == "verify":
        lock = verify_release_lock(arguments.lock, arguments.root)
        has_localization_root = arguments.localization_root is not None
        has_localization_registry = arguments.localization_registry is not None
        if has_localization_root != has_localization_registry:
            raise ValueError(
                "verify requires --localization-root and --localization-registry together"
            )
        if has_localization_root:
            verify_authoritative_localization(
                lock, arguments.localization_root, arguments.localization_registry
            )
        print("verified")
    elif arguments.command == "zip":
        write_deterministic_zip(arguments.root, arguments.output)
        print("created")
    elif arguments.command == "attestation":
        attestation = build_external_attestation(
            arguments.zip, arguments.lock, arguments.output
        )
        print(json.dumps(attestation, sort_keys=True, separators=(",", ":")))
    else:
        verify_external_attestation(
            arguments.zip, arguments.lock, arguments.attestation
        )
        print("verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(_main())
