"""Check the player archive size and vector font members."""

from pathlib import Path
from zipfile import ZipFile

from compiler.packager.build_contracts import safe_relative
from compiler.packager.locale_compiler import _source_config


PLAYER_ARCHIVE = "SorceryFontHook.zip"
MAX_PLAYER_ARCHIVE_BYTES = 18_000_000
_VECTOR_FONT_ROOT = "mods/fonts/vector/"
_VECTOR_FONT_INDEX = _VECTOR_FONT_ROOT + "font-profiles.tsv"
_FONT_EXTENSIONS = {".ttf", ".otf", ".ttc", ".otc"}


def volume_config(root: Path) -> dict:
    path = root / "config/sources.json"
    return _source_config(root) if path.is_file() else {}


def archive_limit(base: int, config: dict) -> int:
    # The original archive budget covers the base game and its shared assets.
    bundled = set(config.get("containers", ()))
    return base + sum(config["volume_limits"][f"s{part}"] for part in set(config.get("volumes", ()))
                      if f"s{part}" not in bundled)


def check_volume_sizes(archive: Path, config: dict) -> None:
    if not config.get("split_books"):
        return
    with ZipFile(archive) as package:
        for book in config["split_books"]:
            name = f"SorceryFontHook/localization/locale-{book}.sfhpak"
            size = package.getinfo(name).compress_size
            limit = config["volume_limits"][book]
            if size > limit:
                raise ValueError(f"{name} is {size:,} compressed bytes, limit is {limit:,}")


def _validate_vector_font_members(files: dict[str, Path]) -> None:
    if _VECTOR_FONT_INDEX not in files or len(files) < 2:
        raise ValueError("vector font build did not produce a profile index and fonts")
    for name in files:
        path = safe_relative(name, "vector font member")
        if (name != _VECTOR_FONT_ROOT + path.name or ":" in path.name
                or (name != _VECTOR_FONT_INDEX and path.suffix.lower() not in _FONT_EXTENSIONS)):
            raise ValueError(f"invalid vector font member: {name}")
