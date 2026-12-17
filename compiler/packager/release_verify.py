"""Check the player archive size and vector font members."""

from pathlib import Path

from compiler.packager.build_contracts import safe_relative


PLAYER_ARCHIVE = "SorceryFontHook.zip"
MAX_PLAYER_ARCHIVE_BYTES = 18_000_000
_VECTOR_FONT_ROOT = "mods/fonts/vector/"
_VECTOR_FONT_INDEX = _VECTOR_FONT_ROOT + "font-profiles.tsv"
_FONT_EXTENSIONS = {".ttf", ".otf", ".ttc", ".otc"}


def _validate_vector_font_members(files: dict[str, Path]) -> None:
    if _VECTOR_FONT_INDEX not in files or len(files) < 2:
        raise ValueError("vector font build did not produce a profile index and fonts")
    for name in files:
        path = safe_relative(name, "vector font member")
        if (name != _VECTOR_FONT_ROOT + path.name or ":" in path.name
                or (name != _VECTOR_FONT_INDEX and path.suffix.lower() not in _FONT_EXTENSIONS)):
            raise ValueError(f"invalid vector font member: {name}")
