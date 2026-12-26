"""Validate vector font settings and apply local INI overrides."""

from collections.abc import Mapping
from configparser import ConfigParser
from dataclasses import dataclass, replace
from pathlib import Path, PureWindowsPath


@dataclass(frozen=True)
class ProfileConfig:
    source_font: Path
    pixel_size: int | None
    bold: bool
    italic: bool


def parse_profile(profile: Mapping[str, object], name: str) -> ProfileConfig:
    raw_source = profile["source_font"]
    if not isinstance(raw_source, str) or not raw_source or PureWindowsPath(raw_source).anchor:
        raise ValueError(f"{name}: invalid source_font path")
    source = Path(raw_source.replace("\\", "/"))
    shared = source.parts[:3] == ("..", "..", "font-shared") and len(source.parts) == 4
    if not source.parts or (".." in source.parts and not shared):
        raise ValueError(f"{name}: invalid source_font path")
    if source.suffix.lower() not in (".ttf", ".otf") or any(ord(char) < 32 for char in raw_source):
        raise ValueError(f"{name}: invalid source font {source}")

    size = profile["size"]
    if size != "auto" and type(size) not in (str, int):
        raise ValueError(f"{name}: expected integer size or 'auto'")
    pixel_size = None if size == "auto" else int(size)
    if pixel_size is not None and not 0 < pixel_size <= 128:
        raise ValueError(f"{name}: size outside (0, 128]")
    bold = profile.get("synthetic_bold", "none")
    italic = profile.get("synthetic_oblique", "none")
    if bold not in ("none", "auto") or italic not in ("none", "auto"):
        raise ValueError(f"{name}: expected 'auto' or 'none' for synthetic styles")
    return ProfileConfig(source, pixel_size, bold == "auto", italic == "auto")


def load_profile(directory: Path, defaults: ProfileConfig | None = None) -> ProfileConfig:
    ini_path = directory / "font-converter.ini"
    profile = defaults
    if ini_path.exists() or defaults is None:
        parser = ConfigParser(interpolation=None)
        with ini_path.open(encoding="utf-8") as stream:
            parser.read_file(stream)
        values = {}
        if defaults is not None:
            values = {
                "source_font": defaults.source_font.as_posix(),
                "size": "auto" if defaults.pixel_size is None else defaults.pixel_size,
                "synthetic_bold": "auto" if defaults.bold else "none",
                "synthetic_oblique": "auto" if defaults.italic else "none",
            }
        values.update(parser["profile"])
        profile = parse_profile(values, directory.name)

    source = directory / profile.source_font
    if ".." in profile.source_font.parts or not source.is_file():
        source = directory.parent.parent / "font-shared" / source.name
    if not source.is_file():
        raise ValueError(f"{directory.name}: invalid source font {source}")
    return replace(profile, source_font=source.resolve())
