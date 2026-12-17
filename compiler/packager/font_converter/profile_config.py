"""Read the vector font settings from a profile INI."""

from configparser import ConfigParser
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class ProfileConfig:
    source_font: Path
    pixel_size: int | None
    bold: bool
    italic: bool


def _load_profile(directory: Path) -> ProfileConfig:
    parser = ConfigParser(interpolation=None)
    with (directory / "font-converter.ini").open(encoding="utf-8") as stream:
        parser.read_file(stream)
    profile = parser["profile"]
    source = Path(profile["source_font"])
    shared = directory.parent.parent / "font-shared"
    if source.parts[:3] == ("..", "..", "font-shared") and len(source.parts) == 4:
        source = shared / source.name
    elif source.anchor or ".." in source.parts:
        raise ValueError(f"{directory.name}: invalid source_font path")
    else:
        source = directory / source
        if not source.is_file():
            source = shared / source.name
    if not source.is_file() or source.suffix.lower() not in (".ttf", ".otf"):
        raise ValueError(f"{directory.name}: invalid source font {source}")

    size = profile["size"]
    pixel_size = None if size == "auto" else int(size)
    if pixel_size is not None and not 0 < pixel_size <= 128:
        raise ValueError(f"{directory.name}: size outside (0, 128]")
    bold = profile.get("synthetic_bold", "none")
    italic = profile.get("synthetic_oblique", "none")
    if bold not in ("none", "auto") or italic not in ("none", "auto"):
        raise ValueError(f"{directory.name}: expected 'auto' or 'none' for synthetic styles")
    return ProfileConfig(source.resolve(), pixel_size, bold == "auto", italic == "auto")
