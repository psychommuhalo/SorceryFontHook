"""Strict, deterministic contracts shared by build-toolchain commands."""

from __future__ import annotations

import dataclasses
from pathlib import Path, PurePosixPath
import tomllib
from typing import Any

from .font_converter.profile_config import ProfileConfig, parse_profile


@dataclasses.dataclass(frozen=True)
class FontBuildConfig:
    schema_version: int
    profile_root: Path
    release_profiles: tuple[str, ...]
    character_sources: tuple[Path, ...]
    output_dir: Path
    profiles: dict[str, ProfileConfig]


def safe_relative(value: str, label: str) -> PurePosixPath:
    path = PurePosixPath(value)
    if (
        not value or "\\" in value or "\0" in value or path.is_absolute()
        or not path.parts or ".." in path.parts or ":" in path.parts[0]
    ):
        raise ValueError(f"unsafe {label}: {value!r}")
    return path


def load_font_build_config(path: Path) -> FontBuildConfig:
    try:
        with Path(path).open("rb") as stream:
            data = tomllib.load(stream)
    except (OSError, tomllib.TOMLDecodeError) as error:
        raise ValueError(f"invalid TOML config {path}: {error}") from error
    _require_exact_keys(data, {"schema_version", "font_build"}, "font build config")
    schema_version = data["schema_version"]
    if type(schema_version) is not int or schema_version != 1:
        raise ValueError("schema_version must be integer 1")
    section = _required_table(data, "font_build")
    fields = {"profile_root", "release_profiles", "character_sources", "output_dir"}
    if "profiles" in section:
        fields.add("profiles")
    _require_exact_keys(section, fields, "font_build")
    names = _profile_names(section["release_profiles"])
    profiles = {}
    if "profiles" in section:
        defaults = _required_table(section, "profiles")
        _require_exact_keys(defaults, set(names), "font_build.profiles")
        profile_fields = {"source_font", "size", "synthetic_bold", "synthetic_oblique"}
        for name in names:
            profile = _required_table(defaults, name)
            _require_exact_keys(profile, profile_fields, f"font_build.profiles.{name}")
            profiles[name] = parse_profile(profile, name)
    return FontBuildConfig(
        schema_version=schema_version,
        profile_root=_config_path(section["profile_root"], "profile_root"),
        release_profiles=names,
        character_sources=_path_list(section["character_sources"], "character_sources"),
        output_dir=_config_path(section["output_dir"], "output_dir"),
        profiles=profiles,
    )


def _require_exact_keys(value: dict[str, Any], expected: set[str], context: str) -> None:
    missing = expected - value.keys()
    if missing:
        raise ValueError(f"{context}: missing required field {sorted(missing)[0]}")
    unknown = value.keys() - expected
    if unknown:
        raise ValueError(f"{context}: unknown field {sorted(unknown)[0]}")


def _required_table(data: dict[str, Any], name: str) -> dict[str, Any]:
    value = data[name]
    if not isinstance(value, dict):
        raise ValueError(f"{name} must be a table")
    return value


def _config_path(value: Any, field: str) -> Path:
    if not isinstance(value, str) or not value:
        raise ValueError(f"{field} must be a non-empty string")
    if _has_windows_invalid_path_character(value):
        raise ValueError(f"{field} must be a safe relative path")
    return Path(*safe_relative(value.replace("\\", "/"), field).parts)


def _path_list(value: Any, field: str) -> tuple[Path, ...]:
    if not isinstance(value, list) or not value:
        raise ValueError(f"{field} must be a non-empty array")
    return tuple(_config_path(entry, field) for entry in value)


def _profile_names(value: Any) -> tuple[str, ...]:
    if not isinstance(value, list) or not value:
        raise ValueError("release_profiles must be a non-empty array")
    profiles: list[str] = []
    seen: set[str] = set()
    for profile in value:
        if not isinstance(profile, str) or not profile or profile.strip() != profile:
            raise ValueError("release_profiles entries must be non-empty strings")
        if (
            "/" in profile or "\\" in profile or profile in {".", ".."}
            or _has_windows_invalid_path_character(profile)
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
