"""Build the bundled DirectWrite fonts from a release character list."""

from __future__ import annotations

import argparse
from collections import defaultdict
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
from uuid import uuid4
import zlib

from fontTools import subset
from fontTools.ttLib import TTFont

from packages.packager.apply import read_obb_index
from packages.packager.build_contracts import canonical_json_bytes, load_font_build_config
from packages.packager.font_converter.calibration import calibrate
from packages.packager.font_converter.charset import collect_codepoints
from packages.packager.font_converter.format_profiles import detect_profile
from packages.packager.font_converter.profile_config import discover_profiles, profile_with_inputs
from packages.packager.font_converter.source_font import SourceFont, read_font_codepoints


def _write_subset(source: Path, output: Path, codepoints: set[int]) -> None:
    options = subset.Options()
    options.hinting = False
    options.layout_features = ["kern"]
    options.legacy_kern = True
    options.drop_tables.append("GSUB")
    options.name_IDs = ["*"]
    options.name_languages = ["*"]
    with TTFont(source, recalcBBoxes=False, recalcTimestamp=False) as font:
        selector = subset.Subsetter(options=options)
        selector.populate(unicodes=sorted(codepoints))
        selector.subset(font)
        font.save(output)


def _publish_vector_directory(staged: Path, destination: Path) -> None:
    if not destination.exists():
        staged.rename(destination)
        return
    if not destination.is_dir():
        raise ValueError(f"vector font output is not a directory: {destination}")

    backup = destination.with_name(f".{destination.name}.{uuid4().hex}.previous")
    destination.rename(backup)
    try:
        staged.rename(destination)
    except BaseException:
        backup.rename(destination)
        raise
    shutil.rmtree(backup)


def build_vector_fonts(
    config_path: Path,
    profile_root: Path,
    font_output: Path,
    obb_path: Path,
    authoritative_characters: Path,
    *,
    fallback_font: Path | None = None,
) -> dict[str, Path]:
    """Publish ``font_output/vector`` and return its exact player package assets."""
    names = load_font_build_config(config_path).release_profiles
    profiles = {
        profile.name: profile_with_inputs(profile, authoritative_characters)
        for profile in discover_profiles(
            profile_root, profile_names=names, character_source_override=authoritative_characters,
        )
    }
    if missing := [name for name in names if name not in profiles]:
        raise ValueError(f"missing vector font profiles: {', '.join(missing)}")

    configured_fallbacks = profiles[names[0]].fallback_source_fonts
    if any(p.fallback_source_fonts != configured_fallbacks for p in profiles.values()):
        raise ValueError("vector profiles must share the same ordered fallback fonts")
    fallbacks = configured_fallbacks
    if fallback_font is not None:
        fallbacks = (Path(fallback_font).resolve(), *configured_fallbacks[1:])
    primary_sources = tuple(dict.fromkeys(p.source_font for p in profiles.values()))
    sources = tuple(dict.fromkeys((*primary_sources, *fallbacks)))
    output_names = {path: path.name for path in sources}
    output_names.update(zip(fallbacks, ("fallback-ofl.otf", "SorceryFallbackSymbols.ttf")))
    if len({name.casefold() for name in output_names.values()}) != len(sources):
        raise ValueError("vector font inputs have conflicting basenames")
    coverage = {path: read_font_codepoints(path) for path in sources}
    wanted: dict[Path, set[int]] = defaultdict(set)
    records = {}
    entries = {entry.name: entry for entry in read_obb_index(obb_path)}
    character_set = {
        cp for profile in profiles.values()
        for cp in collect_codepoints(profile.sources, profile.fallback)
    }

    with Path(obb_path).open("rb") as obb:
        for name in names:
            profile = profiles[name]
            member = f"{name}.font"
            entry = entries.get(member)
            if entry is None:
                raise ValueError(f"common.obb is missing {member}")
            obb.seek(entry.data_offset)
            data = obb.read(entry.packed_size)
            if entry.compressed:
                data = zlib.decompress(data)
            template = detect_profile(data, profile.format_name).parse_template(data)
            italic = profile.synthetic_oblique == "auto"
            with SourceFont.open(profile.source_font) as source:
                size = calibrate(template.calibration_target(), source, profile.pixel_size,
                                 align_cjk=True, oblique=italic)
            if not 0 < size.pixel_size <= 128:
                raise ValueError(f"{name}: vector pixel_size outside (0, 128]: {size.pixel_size}")

            remaining = character_set.copy()
            for path in (profile.source_font, *fallbacks):
                wanted[path].update(remaining & coverage[path])
                remaining.difference_update(coverage[path])
            remaining.difference_update(template.codepoint_to_index)
            if remaining:
                codepoints = ", ".join(f"U+{cp:04X}" for cp in sorted(remaining))
                raise ValueError(f"{name}: vector fonts lack {codepoints}")

            records[name] = {
                "source": f"file:{output_names[profile.source_font]}",
                "bold": profile.synthetic_bold == "auto",
                "italic": italic,
                "pixel_size": size.pixel_size,
                "baseline_shift_px": size.baseline_shift_px,
            }

    active_fallbacks = [path for path in fallbacks if wanted[path]]
    published_sources = tuple(dict.fromkeys((*primary_sources, *active_fallbacks)))
    manifest = {
        "profiles": records,
        "fallbacks": [f"file:{output_names[path]}" for path in active_fallbacks],
    }
    filename = "font-profiles.json"
    destination = Path(font_output).resolve() / "vector"
    destination.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".vector-stage-", dir=destination.parent) as temporary:
        staged = Path(temporary) / "vector"
        staged.mkdir()
        for path in published_sources:
            _write_subset(path, staged / output_names[path], wanted[path])
        (staged / filename).write_bytes(canonical_json_bytes(manifest))
        _publish_vector_directory(staged, destination)
    return {
        f"mods/fonts/vector/{name}": destination / name
        for name in (filename, *(output_names[path] for path in published_sources))
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=Path("config/font-build.toml"))
    parser.add_argument("--profiles", type=Path)
    parser.add_argument("--fonts", type=Path)
    parser.add_argument("--obb", type=Path, required=True)
    parser.add_argument("--characters", type=Path, required=True)
    parser.add_argument("--fallback-font", type=Path)
    options = parser.parse_args()
    config = load_font_build_config(options.config)
    assets = build_vector_fonts(
        options.config, options.profiles or config.profile_root, options.fonts or config.output_dir,
        options.obb, options.characters, fallback_font=options.fallback_font,
    )
    for member, path in assets.items():
        print(f"{member}\t{path.stat().st_size}")


if __name__ == "__main__":
    main()
