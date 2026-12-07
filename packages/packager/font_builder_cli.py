"""Build and deploy custom Sorcery! fonts from a portable font builder kit."""

from __future__ import annotations

import argparse
import configparser
import json
import shutil
import sys
import tempfile
from dataclasses import replace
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
    from packages.packager.build_distance_fonts import build_distance_artifacts
    from packages.packager.build_profile_fallbacks import build_profile_fallbacks
    from packages.packager.font_converter.converter import build_bitmap_artifacts
    from packages.packager.font_converter.profile_config import discover_profiles, resolve_profile_input
    from packages.packager.font_converter.publication import publish_artifacts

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
        for name in names:
            template = kit_templates / name
            config = read_profile(template / "font-converter.ini")
            section = config["profile"]
            profile = profiles / name
            profile.mkdir(parents=True)
            template_font = resolve_profile_input(template, section["template_font"], "template_font")
            section["template_font"] = template_font.name
            shutil.copyfile(template_font, profile / template_font.name)
            section["source_font"] = f"../../font-shared/{SYMBOL_FONT}"
            section["fallback_source_fonts"] = f"{FALLBACK_SUBSET},../../font-shared/{SYMBOL_FONT}"
            with (profile / "font-converter.ini").open("w", encoding="utf-8") as stream:
                config.write(stream)

        progress("fallback", "", 0, total, 5, "Building fallback subsets")
        build_profile_fallbacks(profiles, fallback_font, FALLBACK_SUBSET, profile_names=names,
                                source_fonts=sources)
        configs_by_name = {config.name: replace(config, source_font=sources[config.name])
                           for config in discover_profiles(profiles, profile_names=names)}
        configs = [configs_by_name[name] for name in names]

        def build_progress(done):
            progress("build", names[done], done, total, 10 + 85 * done // total, "Building font")

        if args.mode == "sdf":
            build_progress(0)

            def built(report, done):
                if done < total:
                    build_progress(done)

            artifacts, _ = build_distance_artifacts(
                configs, destination, obb, tool,
                compress_level=2, progress=built,
            )
        else:
            artifacts = build_bitmap_artifacts(configs, destination, build_progress)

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
