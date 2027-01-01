"""Package the compiled player files, localization, and vector fonts."""

import json
from pathlib import Path
from tempfile import TemporaryDirectory

from .build_contracts import load_font_build_config
from .build_vector_fonts import build_vector_fonts
from .io_utils import atomic_publish_dir, safe_relative
from .locale_compiler import compile_locale
from .locale_update_package import (
    archive_limit, check_volume_sizes, localization_files, update_manifest, volume_config, write_locale_zip,
)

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


def package(project_root: Path, output_dir: Path, *, fast: bool = False) -> dict:
    root = project_root.resolve()
    output = output_dir.resolve()
    native = root / "out/Win32/Release"
    proxy = (native / "version.dll").read_bytes()
    files = {
        "version.dll": proxy,
        "SorceryFontHook/defaults/version.dll": proxy,
        "SorceryFontHook Settings.exe": (native / "SorceryFontHook Settings.exe").read_bytes(),
        "SorceryFontHook/SorceryFontHook.dll": (native / "SorceryFontHook.dll").read_bytes(),
        "SorceryFontHook/defaults/mods/SorceryFontHook.ini": (
            root / "config/SorceryFontHook.release.ini"
        ).read_bytes(),
    }
    config = volume_config(root)
    compiled = compile_locale(root, root / "localization/source", root / "utf8")
    locale = localization_files(compiled, split_books=config.get("split_books", ()))
    files.update({f"SorceryFontHook/{path}": data for path, data in locale.items()})
    for path in (root / "mods/textures/zh").glob("*"):
        if path.is_file() and path.suffix in {".png", ".ktx"}:
            files[f"SorceryFontHook/mods/textures/zh/{path.name}"] = path.read_bytes()
    files["SorceryFontHook/localization/update.manifest.json"] = json.dumps(update_manifest(locale)).encode()

    font_config = root / "config/font-build.toml"
    fonts = load_font_build_config(font_config)
    cache = root / fonts.output_dir
    cache.mkdir(parents=True, exist_ok=True)
    output.mkdir(parents=True, exist_ok=True)
    archive = output / PLAYER_ARCHIVE
    with TemporaryDirectory(dir=cache) as temporary:
        work = Path(temporary)
        font_output = cache if (cache / "vector").is_dir() else work / "fonts"
        characters = work / "characters.txt"
        characters.write_bytes(compiled.font_coverage_txt)
        vector_fonts = build_vector_fonts(
            font_config, root / fonts.profile_root, font_output, root.parent / "common.obb", characters,
        )
        _validate_vector_font_members(vector_fonts)
        files.update({f"SorceryFontHook/{name}": path.read_bytes() for name, path in vector_fonts.items()})
        if font_output != cache and (font_output / "vector").is_dir():
            atomic_publish_dir(font_output / "vector", cache / "vector")
    with TemporaryDirectory(dir=output) as temporary:
        staged = Path(temporary) / PLAYER_ARCHIVE
        write_locale_zip(files, staged, fast=fast)
        check_volume_sizes(staged, config)
        size = staged.stat().st_size
        limit = archive_limit(MAX_PLAYER_ARCHIVE_BYTES, config)
        if size > limit:
            raise ValueError(f"{PLAYER_ARCHIVE} is {size:,} bytes; limit is {limit:,}")
        staged.replace(archive)
    return {"status": "ok", "archive": str(archive), "size": size, "localization": compiled.summary}
