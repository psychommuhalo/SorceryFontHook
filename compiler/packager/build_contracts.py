"""Strict, deterministic contracts shared by build-toolchain commands."""

from __future__ import annotations

import dataclasses
import hashlib
import json
from pathlib import Path, PurePosixPath, PureWindowsPath
import tomllib
from typing import Any


@dataclasses.dataclass(frozen=True)
class FontBuildConfig:
    schema_version: int
    profile_root: Path
    release_profiles: tuple[str, ...]
    character_sources: tuple[Path, ...]
    output_dir: Path


@dataclasses.dataclass(frozen=True)
class LocalizationBuildConfig:
    schema_version: int
    paratranz_root: Path
    registry_path: Path
    output_dir: Path


def canonical_json_bytes(value: Any) -> bytes:
    """Serialize JSON deterministically as UTF-8 with exactly one trailing newline."""
    return (
        json.dumps(
            value,
            ensure_ascii=False,
            sort_keys=True,
            separators=(",", ":"),
            allow_nan=False,
        ).encode("utf-8")
        + b"\n"
    )


def _sha256_file(path: Path) -> str:
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def safe_relative(value: str, label: str) -> PurePosixPath:
    path = PurePosixPath(value)
    if (
        not value or "\\" in value or "\0" in value or path.is_absolute()
        or not path.parts or ".." in path.parts or ":" in path.parts[0]
    ):
        raise ValueError(f"unsafe {label}: {value!r}")
    return path


def sha256_tree(root: Path) -> str:
    """Hash sorted relative POSIX paths and file bytes in one streaming pass.

    The path and raw bytes are the tree identity.  Feeding per-file digests
    into this digest would add an unnecessary hash-of-hashes pass and make
    this helper needlessly expensive for large localization trees.
    """
    root = Path(root)
    if not root.is_dir():
        raise ValueError(f"tree root is not a directory: {root}")
    files = sorted(
        (path for path in root.rglob("*") if path.is_file()),
        key=lambda path: path.relative_to(root).as_posix(),
    )
    digest = hashlib.sha256()
    for path in files:
        if path.is_symlink():
            raise ValueError(f"tree contains symbolic link: {path}")
        digest.update(path.relative_to(root).as_posix().encode("utf-8"))
        digest.update(b"\0")
        with path.open("rb") as source:
            for chunk in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(chunk)
        digest.update(b"\0")
    return digest.hexdigest()


def load_font_build_config(path: Path) -> FontBuildConfig:
    data = _load_toml(path)
    _require_exact_keys(data, {"schema_version", "font_build"}, "font build config")
    schema_version = _schema_version(data)
    section = _required_table(data, "font_build")
    _require_exact_keys(
        section,
        {
            "profile_root",
            "release_profiles",
            "character_sources",
            "output_dir",
        },
        "font_build",
    )
    profiles = _profile_names(section["release_profiles"])
    return FontBuildConfig(
        schema_version=schema_version,
        profile_root=_safe_relative_path(section["profile_root"], "profile_root"),
        release_profiles=profiles,
        character_sources=_path_list(section["character_sources"], "character_sources"),
        output_dir=_safe_relative_path(section["output_dir"], "output_dir"),
    )


def load_localization_build_config(path: Path) -> LocalizationBuildConfig:
    data = _load_toml(path)
    _require_exact_keys(data, {"schema_version", "localization_build"}, "localization build config")
    schema_version = _schema_version(data)
    section = _required_table(data, "localization_build")
    _require_exact_keys(
        section,
        {"paratranz_root", "registry_path", "output_dir"},
        "localization_build",
    )
    return LocalizationBuildConfig(
        schema_version=schema_version,
        paratranz_root=_safe_relative_path(section["paratranz_root"], "paratranz_root"),
        registry_path=_safe_relative_path(section["registry_path"], "registry_path"),
        output_dir=_safe_relative_path(section["output_dir"], "output_dir"),
    )


def _load_toml(path: Path) -> dict[str, Any]:
    try:
        with Path(path).open("rb") as stream:
            data = tomllib.load(stream)
    except (OSError, tomllib.TOMLDecodeError) as error:
        raise ValueError(f"invalid TOML config {path}: {error}") from error
    if not isinstance(data, dict):
        raise ValueError("TOML root must be a table")
    return data


def _require_exact_keys(value: dict[str, Any], expected: set[str], context: str) -> None:
    missing = expected - value.keys()
    if missing:
        raise ValueError(f"{context}: missing required field {sorted(missing)[0]}")
    unknown = value.keys() - expected
    if unknown:
        raise ValueError(f"{context}: unknown field {sorted(unknown)[0]}")


def _schema_version(data: dict[str, Any]) -> int:
    version = data["schema_version"]
    if type(version) is not int or version != 1:
        raise ValueError("schema_version must be integer 1")
    return version


def _required_table(data: dict[str, Any], name: str) -> dict[str, Any]:
    value = data[name]
    if not isinstance(value, dict):
        raise ValueError(f"{name} must be a table")
    return value


def _safe_relative_path(value: Any, field: str) -> Path:
    if not isinstance(value, str) or not value:
        raise ValueError(f"{field} must be a non-empty string")
    posix = PurePosixPath(value)
    windows = PureWindowsPath(value)
    if (
        posix.is_absolute()
        or windows.is_absolute()
        or windows.root
        or windows.drive
        or ".." in posix.parts
        or ".." in windows.parts
        or _has_windows_invalid_path_character(value)
    ):
        raise ValueError(f"{field} must be a safe relative path")
    if value in {".", ""}:
        raise ValueError(f"{field} must be a safe relative path")
    return Path(value)


def _path_list(value: Any, field: str) -> tuple[Path, ...]:
    if not isinstance(value, list) or not value:
        raise ValueError(f"{field} must be a non-empty array")
    return tuple(_safe_relative_path(entry, field) for entry in value)


def _profile_names(value: Any) -> tuple[str, ...]:
    if not isinstance(value, list) or not value:
        raise ValueError("release_profiles must be a non-empty array")
    profiles: list[str] = []
    seen: set[str] = set()
    for profile in value:
        if not isinstance(profile, str) or not profile or profile.strip() != profile:
            raise ValueError("release_profiles entries must be non-empty strings")
        if (
            "/" in profile
            or "\\" in profile
            or profile in {".", ".."}
            or _has_windows_invalid_name_character(profile)
        ):
            raise ValueError("release_profiles entries must be simple names")
        key = profile.casefold()
        if key in seen:
            raise ValueError(f"duplicate profile {profile}")
        seen.add(key)
        profiles.append(profile)
    return tuple(profiles)


def _has_windows_invalid_path_character(value: str) -> bool:
    return any(character in '<>:"|?*' or ord(character) < 0x20 for character in value)


def _has_windows_invalid_name_character(value: str) -> bool:
    return any(character in '<>:"/\\|?*' or ord(character) < 0x20 for character in value)
