"""Package the compiled player files, localization, and vector fonts."""

import json
from pathlib import Path
from tempfile import TemporaryDirectory

from compiler.packager.build_contracts import load_font_build_config
from compiler.packager.build_vector_fonts import build_vector_fonts
from compiler.packager.locale_compiler import compile_locale
from compiler.packager.locale_update_package import localization_files, update_manifest
from compiler.packager.release_lock import write_locale_zip
from compiler.packager.release_verify import (
    MAX_PLAYER_ARCHIVE_BYTES,
    PLAYER_ARCHIVE,
    _validate_vector_font_members,
    archive_limit,
    check_volume_sizes,
    volume_config,
)


def package(project_root: Path, output_dir: Path) -> dict:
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
    profiles = root / load_font_build_config(font_config).profile_root
    output.mkdir(parents=True, exist_ok=True)
    archive = output / PLAYER_ARCHIVE
    with TemporaryDirectory(dir=output) as temporary:
        work = Path(temporary)
        characters = work / "characters.txt"
        characters.write_bytes(compiled.font_coverage_txt)
        vector_fonts = build_vector_fonts(
            font_config, profiles, work / "fonts", root.parent / "common.obb", characters,
        )
        _validate_vector_font_members(vector_fonts)
        files.update({f"SorceryFontHook/{name}": path.read_bytes() for name, path in vector_fonts.items()})
        staged = work / PLAYER_ARCHIVE
        write_locale_zip(files, staged)
        check_volume_sizes(staged, config)
        size = staged.stat().st_size
        limit = archive_limit(MAX_PLAYER_ARCHIVE_BYTES, config)
        if size > limit:
            raise ValueError(f"{PLAYER_ARCHIVE} is {size:,} bytes; limit is {limit:,}")
        staged.replace(archive)
    return {"status": "ok", "archive": str(archive), "size": size, "localization": compiled.summary}
