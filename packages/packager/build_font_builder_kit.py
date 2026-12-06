"""Assemble the portable Windows font builder and its release feed."""

from __future__ import annotations

import argparse
import shutil
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

if __name__ == "__main__" and __package__ is None:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from packages.packager.build_contracts import _sha256_file, load_font_build_config
from packages.packager.font_builder_cli import CHARACTER_FILES, DEFAULT_FALLBACK, SYMBOL_FONT, read_profile
from packages.packager.font_converter.profile_config import resolve_profile_input
from packages.packager.release_lock import write_canonical_json, write_deterministic_zip


ARCHIVE_NAME = "SorceryFontHook-FontBuilder.zip"
FEED_NAME = "font-builder.json"
RELEASE_URL = "https://github.com/psychommuhalo/SorceryFontHook/releases/download/font-builder-latest"
APP_MODULES = (
    "__init__.py", "font_builder_cli.py", "build_distance_fonts.py",
    "build_profile_fallbacks.py", "apply.py", "core.py", "primitives.py", "story_io.py",
)


def _stage_profiles(root: Path, target: Path, private_inputs: Path | None) -> None:
    config = load_font_build_config(root / "config/font-build.toml")
    profiles = root / config.profile_root
    shared = target / "font-shared"
    shared.mkdir(parents=True)
    for name in (*CHARACTER_FILES, DEFAULT_FALLBACK, SYMBOL_FONT):
        source = profiles.parent / "font-shared" / name
        if not source.is_file() and private_inputs is not None:
            source = private_inputs / "font-shared" / name
        shutil.copyfile(source, shared / name)

    for name in config.release_profiles:
        source = profiles / name
        private = private_inputs / "font-profiles" / name if private_inputs is not None else source
        ini_name = "font-converter.ini"
        ini = next((path for path in (source / ini_name, private / ini_name) if path.is_file()),
                   source / "font-converter.example.ini")
        profile = read_profile(ini)
        section = profile["profile"]
        target_dir = target / "font-profiles" / name
        target_dir.mkdir(parents=True)
        template = resolve_profile_input(source, section["template_font"], "template_font", required=False)
        if not template.is_file():
            template = resolve_profile_input(private, section["template_font"], "template_font")
        shutil.copyfile(template, target_dir / template.name)
        section["template_font"] = template.name
        section["source_font"] = f"../../font-shared/{DEFAULT_FALLBACK}"
        section["fallback_source_fonts"] = f"../../font-shared/{DEFAULT_FALLBACK},../../font-shared/{SYMBOL_FONT}"
        section["characters"] = ",".join(CHARACTER_FILES)
        with (target_dir / ini_name).open("w", encoding="utf-8", newline="\n") as stream:
            profile.write(stream)


def build_font_builder_kit(
    root: Path, embed_python_dir: Path, msdf_atlas_gen: Path, output_dir: Path,
    version: str, *, private_inputs: Path | None = None,
) -> dict:
    for required in ("python.exe", "python311.dll", "python311.zip", "python311._pth"):
        if not (embed_python_dir / required).is_file():
            raise ValueError(f"Python 3.11 embedded runtime missing {required}: {embed_python_dir}")
    site_packages = Path("Lib/site-packages")
    dependencies = embed_python_dir / site_packages
    for module in ("PIL", "fontTools"):
        if not (dependencies / module / "__init__.py").is_file():
            raise ValueError(f"embedded Python missing {module} in {dependencies}")
    if not msdf_atlas_gen.is_file():
        raise ValueError(f"msdf-atlas-gen executable missing: {msdf_atlas_gen}")
    if not version.strip():
        raise ValueError("version must be nonempty")

    with tempfile.TemporaryDirectory(prefix="sfh-font-builder-") as temporary:
        kit = Path(temporary)
        python = kit / "python"
        shutil.copytree(embed_python_dir, python, ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
        search_path = python / "python311._pth"
        lines = search_path.read_text(encoding="utf-8").splitlines()
        if site_packages.as_posix() not in {line.strip().replace("\\", "/") for line in lines}:
            lines.append(site_packages.as_posix())
        search_path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")

        tools = kit / "tools"
        tools.mkdir()
        shutil.copyfile(msdf_atlas_gen, tools / "msdf-atlas-gen.exe")
        source_code = root / "packages/packager"
        app = kit / "app/packages/packager"
        app.mkdir(parents=True)
        for module in APP_MODULES:
            shutil.copyfile(source_code / module, app / module)
        for module in (source_code / "font_converter").rglob("*.py"):
            destination = app / module.relative_to(source_code)
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(module, destination)

        _stage_profiles(root, kit / "profiles", private_inputs)
        (kit / "run-font-builder.cmd").write_bytes(
            b'@"%~dp0python\\python.exe" -I "%~dp0app\\packages\\packager\\font_builder_cli.py" %*\r\n'
        )
        archive = output_dir / ARCHIVE_NAME
        write_deterministic_zip(kit, archive)

    feed = {
        "schema": "sorcery-font-builder-feed/v1",
        "version": version,
        "published_at": datetime.now(timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z"),
        "archive": {
            "filename": archive.name,
            "url": f"{RELEASE_URL}/{archive.name}",
            "size": archive.stat().st_size,
            "sha256": _sha256_file(archive).upper(),
        },
    }
    write_canonical_json(output_dir / FEED_NAME, feed)
    return feed


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project-root", type=Path, required=True)
    parser.add_argument("--embed-python-dir", type=Path, required=True)
    parser.add_argument("--msdf-atlas-gen", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--font-inputs", type=Path, help="private release input directory for profile templates")
    args = parser.parse_args()
    try:
        feed = build_font_builder_kit(args.project_root, args.embed_python_dir, args.msdf_atlas_gen,
                                      args.output_dir, args.version, private_inputs=args.font_inputs)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    print(f'{args.output_dir / ARCHIVE_NAME} ({feed["archive"]["size"]} bytes)')
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
