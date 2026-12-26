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

from compiler.packager.apply import read_obb_index
from compiler.packager.build_contracts import load_font_build_config
from compiler.packager.font_converter.calibration import calibrate
from compiler.packager.font_converter.model import read_template_font
from compiler.packager.font_converter.profile_config import load_profile
from compiler.packager.font_converter.source_font import read_font_codepoints


def _write_subset(source: Path, output: Path, codepoints: set[int]) -> None:
    options = subset.Options()
    options.hinting = False
    options.legacy_kern = True
    options.drop_tables.extend(("vmtx", "vhea", "GPOS", "GSUB"))
    options.name_IDs = ["*"]
    options.name_languages = ["*"]
    with TTFont(source, recalcBBoxes=False, recalcTimestamp=False) as font:
        worker = subset.Subsetter(options=options)
        worker.populate(unicodes=codepoints)
        worker.subset(font)
        font.save(output)


def _publish_vector_directory(staged: Path, destination: Path) -> None:
    if not destination.exists():
        staged.rename(destination)
        return
    if not destination.is_dir():
        raise ValueError(f"vector font output is not a directory: {destination}")
    previous = destination.with_name(f".{destination.name}.{uuid4().hex}.previous")
    destination.rename(previous)
    try:
        staged.rename(destination)
    except BaseException:
        previous.rename(destination)
        raise
    shutil.rmtree(previous)


def build_vector_fonts(
    config_path: Path,
    profile_root: Path,
    font_output: Path,
    obb_path: Path,
    authoritative_characters: Path,
    *,
    fallback_font: Path | None = None,
) -> dict[str, Path]:
    config = load_font_build_config(config_path)
    profiles = {
        name: load_profile(profile_root / name, config.profiles.get(name))
        for name in config.release_profiles
    }
    shared = profile_root.parent / "font-shared"
    fallbacks = (
        ("fallback-ofl.otf", (fallback_font or shared / "ChillDuanHeiSongPro_Regular.otf").resolve()),
        ("SorceryFallbackSymbols.ttf", (shared / "SorceryFallbackSymbols.ttf").resolve()),
    )
    primary = tuple((path.name, path) for path in dict.fromkeys(p.source_font for p in profiles.values()))
    if len({name.casefold() for name, _ in (*primary, *fallbacks)}) != len(primary) + len(fallbacks):
        raise ValueError("vector font inputs have conflicting basenames")
    template_characters = shared / "template-characters.txt"
    character_files = [authoritative_characters, shared / "7000+symbols.txt"]
    if template_characters.is_file():
        character_files.append(template_characters)
    all_characters = {ord(char) for path in character_files for char in path.read_text("utf-8-sig")} - {9, 10, 13}
    sources = {path for _, path in (*primary, *fallbacks)}
    coverage = {path: read_font_codepoints(path) for path in sources}
    wanted: dict[str, set[int]] = defaultdict(set)
    rows = []
    entries = {entry.name: entry for entry in read_obb_index(obb_path)}

    with obb_path.open("rb") as obb:
        for name, profile in profiles.items():
            if (entry := entries.get(f"{name}.font")) is None:
                raise ValueError(f"common.obb is missing {name}.font")
            obb.seek(entry.data_offset)
            data = obb.read(entry.packed_size)
            template = read_template_font(zlib.decompress(data) if entry.compressed else data)
            size = calibrate(template, profile.source_font, profile.pixel_size, oblique=profile.italic)
            if not 0 < size.pixel_size <= 128:
                raise ValueError(f"{name}: vector pixel_size outside (0, 128]")
            remaining = all_characters.copy()
            for filename, path in ((profile.source_font.name, profile.source_font), *fallbacks):
                wanted[filename].update(remaining & coverage[path])
                remaining.difference_update(coverage[path])
            remaining.difference_update(template.codepoint_to_index)
            if remaining:
                missing = ", ".join(f"U+{cp:04X}" for cp in sorted(remaining))
                raise ValueError(f"{name}: vector fonts lack {missing}")
            rows.append(
                f"{name}\tfile:{profile.source_font.name}\t{int(profile.bold)}\t{int(profile.italic)}"
                f"\t{size.pixel_size}\t{size.baseline_shift_px}\n"
            )

    active_fallbacks = tuple((name, path) for name, path in fallbacks if wanted[name])
    published = (*primary, *active_fallbacks)
    rows.extend(f"fallback\tfile:{name}\n" for name, _ in active_fallbacks)
    destination = Path(font_output).resolve() / "vector"
    destination.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".vector-stage-", dir=destination.parent) as temporary:
        staged = Path(temporary) / "vector"
        staged.mkdir()
        for name, path in published:
            _write_subset(path, staged / name, wanted[name])
        (staged / "font-profiles.tsv").write_bytes("".join(rows).encode("utf-8"))
        _publish_vector_directory(staged, destination)
    return {
        f"mods/fonts/vector/{name}": destination / name
        for name in ("font-profiles.tsv", *(name for name, _ in published))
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
