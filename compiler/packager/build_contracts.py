"""Validate the font build configuration shared by the CLI and player package."""

from dataclasses import dataclass
from pathlib import Path
import re
import tomllib

from .font_calibration import ProfileConfig, parse_profile
from .io_utils import safe_relative

_INVALID_PATH = re.compile(r'[<>:"|?*\x00-\x1f]')
_PROFILE_FIELDS = {"source_font", "size", "synthetic_bold", "synthetic_oblique"}


@dataclass(frozen=True)
class FontBuildConfig:
    schema_version: int
    profile_root: Path
    release_profiles: tuple[str, ...]
    output_dir: Path
    profiles: dict[str, ProfileConfig]
    fallback_font: Path = Path("ChillDuanHeiSongPro_Regular.otf")
    symbol_font: Path = Path("SorceryFallbackSymbols.ttf")


def _table(value, fields, name, optional=()):
    if not isinstance(value, dict):
        raise ValueError(f"{name} must be a table")
    if missing := fields - value.keys():
        raise ValueError(f"{name}: missing required field {min(missing)}")
    if unknown := value.keys() - fields - set(optional):
        raise ValueError(f"{name}: unknown field {min(unknown)}")
    return value


def _config_path(value, field):
    if not isinstance(value, str) or not value or _INVALID_PATH.search(value):
        raise ValueError(f"{field} must be a safe relative path")
    return Path(safe_relative(value.replace("\\", "/"), field))


def load_font_build_config(path: Path) -> FontBuildConfig:
    path = Path(path)
    try:
        with path.open("rb") as stream:
            data = tomllib.load(stream)
    except (OSError, tomllib.TOMLDecodeError) as error:
        raise ValueError(f"invalid TOML config {path}: {error}") from error
    _table(data, {"schema_version", "font_build"}, "font build config")
    if type(data["schema_version"]) is not int or data["schema_version"] != 1:
        raise ValueError("schema_version must be integer 1")
    fields = {"profile_root", "release_profiles", "output_dir"}
    fallbacks = ("fallback_font", "symbol_font")
    section = _table(data["font_build"], fields, "font_build", ("profiles", *fallbacks))
    names = section["release_profiles"]
    if not isinstance(names, list) or not names:
        raise ValueError("release_profiles must be a non-empty array")
    for name in names:
        if (not isinstance(name, str) or not name or name.strip() != name or name in {".", ".."}
                or "/" in name or "\\" in name or _INVALID_PATH.search(name)):
            raise ValueError("release_profiles entries must be simple names")
    if len(set(map(str.casefold, names))) != len(names):
        raise ValueError("duplicate profile in release_profiles")
    profiles = {}
    if "profiles" in section:
        defaults = _table(section["profiles"], set(names), "font_build.profiles")
        for name in names:
            profile = _table(defaults[name], _PROFILE_FIELDS, f"font_build.profiles.{name}")
            profiles[name] = parse_profile(profile, name)
    return FontBuildConfig(
        data["schema_version"], _config_path(section["profile_root"], "profile_root"),
        tuple(names), _config_path(section["output_dir"], "output_dir"), profiles,
        **{key: path.resolve().parent / _config_path(section[key], key) for key in fallbacks if key in section},
    )
