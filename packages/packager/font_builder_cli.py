"""Build and deploy custom Sorcery! fonts from a portable font builder kit."""

from __future__ import annotations

import argparse
import configparser
import json
import shutil
import sys
import tempfile
from contextlib import redirect_stdout
from functools import partial
from pathlib import Path
from zipfile import BadZipFile

if __name__ == "__main__" and __package__ is None:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

DEFAULT_FALLBACK = "ChillDuanHeiSongPro_Regular.otf"
SYMBOL_FONT = "SorceryFallbackSymbols.ttf"
FALLBACK_SUBSET = "FallbackBaskervilleRegular.otf"
CHARACTER_FILES = ("characters.txt", "7000+symbols.txt", "template-characters.txt")
FONT_EXTENSIONS = {".ttf", ".otf"}


def read_profile(path: Path) -> configparser.ConfigParser:
    config = configparser.ConfigParser(interpolation=None)
    with path.open(encoding="utf-8") as stream:
        config.read_file(stream)
    return config


def _static_font(path: Path) -> Path:
    if path.suffix.lower() not in FONT_EXTENSIONS or not path.is_file():
        raise ValueError(f"expected a static .ttf or .otf font file: {path}")
    path = path.resolve()
    from packages.packager.font_converter.source_font import SourceFont

    with SourceFont.open(path):
        pass
    return path


def _distinct_profile_sources(items):
    sources = dict(items)
    if len(sources) != len(items):
        raise ValueError("--profile-sources contains a duplicate profile name")
    return sources


def build_fonts(args: argparse.Namespace, progress) -> None:
    from packages.packager.build_distance_fonts import build_distance_fonts
    from packages.packager.build_profile_fallbacks import build_profile_fallbacks
    from packages.packager.font_converter.converter import _validate_png, convert_profile
    from packages.packager.font_converter.format_profiles import detect_profile
    from packages.packager.font_converter.format_profiles.sfhsdf01 import _records
    from packages.packager.font_converter.ktx import decode_distance_atlas
    from packages.packager.font_converter.profile_config import discover_profiles, resolve_profile_input
    from packages.packager.font_converter.publication import PublicationArtifact, publish_artifacts

    validated_fonts = {}

    def static_font(path: Path) -> Path:
        resolved = path.resolve()
        if resolved not in validated_fonts or path.suffix.lower() not in FONT_EXTENSIONS:
            validated_fonts[resolved] = _static_font(path)
        return validated_fonts[resolved]

    source_font = static_font(args.source_font) if args.source_font else None
    kit_profiles = args.builder_root / "profiles"
    kit_shared = kit_profiles / "font-shared"
    kit_templates = kit_profiles / "font-profiles"
    available = {
        item.name for item in kit_templates.iterdir()
        if (item / "font-converter.ini").is_file()
    }
    if args.profile_sources:
        with args.profile_sources.open(encoding="utf-8") as stream:
            mapping = json.load(stream, object_pairs_hook=_distinct_profile_sources)
        if not isinstance(mapping, dict) or not mapping or mapping.keys() - available or any(
            not isinstance(value, str) or not value.strip() for value in mapping.values()
        ):
            raise ValueError("--profile-sources must map one or more profile names from the kit to font paths")
        sources = {name: static_font(Path(mapping[name])) for name in sorted(mapping)}
    else:
        names = sorted(available) if args.profiles == "all" else [name.strip() for name in args.profiles.split(",")]
        if not names or len(names) != len(set(names)) or set(names) - available:
            raise ValueError("--profiles must be all or a list of distinct profile names from the kit")
        sources = dict.fromkeys(sorted(names), source_font)
    names = list(sources)
    fallback_font = static_font(args.fallback_font or kit_shared / DEFAULT_FALLBACK)
    obb = args.game_root / "backup/common.obb"
    if not obb.is_file():
        obb = args.game_root / "common.obb"
    if not obb.is_file():
        raise ValueError(f"common.obb missing in game directory or backup: {args.game_root}")
    tool = args.builder_root / "tools/msdf-atlas-gen.exe"
    if args.mode == "sdf" and not tool.is_file():
        raise ValueError(f"msdf-atlas-gen executable missing: {tool}")

    total = len(names)
    destination = args.game_root.resolve() / "SorceryFontHook/mods/fonts"
    if args.mode == "sdf":
        destination /= "distance"
    with tempfile.TemporaryDirectory(prefix="sfh-custom-fonts-") as temporary:
        workspace = Path(temporary)
        profiles = workspace / "font-profiles"
        shared = workspace / "font-shared"
        shared.mkdir()
        for name in (*CHARACTER_FILES, SYMBOL_FONT):
            shutil.copyfile(kit_shared / name, shared / name)
        for name, source_font in sources.items():
            template = kit_templates / name
            config = read_profile(template / "font-converter.ini")
            section = config["profile"]
            profile = profiles / name
            profile.mkdir(parents=True)
            template_font = resolve_profile_input(template, section["template_font"], "template_font")
            section["template_font"] = template_font.name
            shutil.copyfile(template_font, profile / template_font.name)
            shutil.copyfile(source_font, profile / f"user-source{source_font.suffix.lower()}")
            section["source_font"] = f"user-source{source_font.suffix.lower()}"
            section["fallback_source_fonts"] = f"{FALLBACK_SUBSET},../../font-shared/{SYMBOL_FONT}"
            with (profile / "font-converter.ini").open("w", encoding="utf-8") as stream:
                config.write(stream)

        progress("fallback", "", 0, total, 5, "Building fallback subsets")
        build_profile_fallbacks(profiles, fallback_font, FALLBACK_SUBSET, profile_names=names)
        configs = {config.name: config for config in discover_profiles(profiles, profile_names=names)}
        artifacts = []
        for done, name in enumerate(names):
            progress("build", name, done, total, 10 + 85 * done // total, "Building font")
            config = configs[name]
            generated = workspace / "generated" / name
            if args.mode == "sdf":
                with redirect_stdout(sys.stderr):
                    build_distance_fonts(profiles, generated, obb, tool, (name,))
                font = generated / "distance" / f"{config.output_name}.font"
                atlas = font.with_suffix(".ktx")
                validate_font, validate_atlas = _records, decode_distance_atlas
            else:
                result = convert_profile(config, generated)
                font, atlas = result.font_path, result.atlas_path
                dimensions = (result.atlas_width, result.atlas_height)
                encoding = detect_profile(font.read_bytes(), config.format_name)
                validate_font = partial(encoding.validate_font, atlas_width=dimensions[0], atlas_height=dimensions[1])
                validate_atlas = partial(_validate_png, size=dimensions)
            artifacts.extend((
                PublicationArtifact(destination / font.name, font.read_bytes(), validate_font),
                PublicationArtifact(destination / atlas.name, atlas.read_bytes(), validate_atlas),
            ))

        progress("deploy", "", total, total, 95, "Publishing font batch")
        publish_artifacts(artifacts)
    progress("done", "", total, total, 100, "Fonts installed")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--builder-root", type=Path, required=True)
    parser.add_argument("--game-root", type=Path, required=True)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--source-font", type=Path)
    source.add_argument("--profile-sources", type=Path, help="UTF-8 JSON file mapping profile names to font paths")
    parser.add_argument("--profiles", help="all or comma-separated profile names for --source-font")
    parser.add_argument("--mode", choices=("sdf", "bitmap"), default="sdf")
    parser.add_argument("--fallback-font", type=Path)
    parser.add_argument("--progress-json", action="store_true")
    args = parser.parse_args(argv)
    if args.source_font and args.profiles is None:
        parser.error("--source-font requires --profiles")

    def progress(phase, profile, done, total, percent, message):
        if args.progress_json:
            print(json.dumps(dict(phase=phase, profile=profile, done=done, total=total,
                                  percent=percent, message=message)), flush=True)
        else:
            print(f"{profile + ': ' if profile else ''}{message}", flush=True)

    try:
        progress("prepare", "", 0, 0, 0, "Preparing font inputs")
        build_fonts(args, progress)
    except KeyboardInterrupt:
        progress("error", "", 0, 0, 0, "Font build cancelled")
        return 130
    except (OSError, ValueError, RuntimeError, KeyError, BadZipFile, configparser.Error) as error:
        progress("error", "", 0, 0, 0, str(error))
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
