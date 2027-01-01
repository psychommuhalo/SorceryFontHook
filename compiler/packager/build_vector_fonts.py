"""Build the bundled DirectWrite fonts from a release character list."""

import argparse
from collections import defaultdict
from io import BytesIO
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

from fontTools import subset
from fontTools.ttLib import TTFont

from compiler.packager.build_contracts import load_font_build_config
from compiler.packager.font_calibration import _source_font, calibrate, load_profile, read_template_font
from compiler.packager.io_utils import atomic_publish_dir, read_obb_index, read_obb_member


def _write_subset(source: TTFont, output: Path, codepoints: set[int]) -> None:
    options = subset.Options()
    options.hinting = False
    options.legacy_kern = True
    options.drop_tables.extend(("vmtx", "vhea", "GPOS", "GSUB"))
    options.name_IDs = ["*"]
    options.name_languages = ["*"]
    # Subsetter mutates tables. Open a private view of the calibration snapshot.
    with TTFont(BytesIO(source.reader.file.getvalue()), recalcBBoxes=False, recalcTimestamp=False) as font:
        worker = subset.Subsetter(options=options)
        worker.populate(unicodes=codepoints)
        worker.subset(font)
        font.save(output)


def _version(path):
    stat = path.stat()
    return path.resolve(), stat.st_ino, stat.st_mtime_ns, stat.st_size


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
        ("fallback-ofl.otf", (fallback_font or shared / config.fallback_font).resolve()),
        ("SorceryFallbackSymbols.ttf", (shared / config.symbol_font).resolve()),
    )
    primary = tuple((path.name, path) for path in dict.fromkeys(p.source_font for p in profiles.values()))
    if len({name.casefold() for name, _ in (*primary, *fallbacks)}) != len(primary) + len(fallbacks):
        raise ValueError("vector font inputs have conflicting basenames")
    template_characters = shared / "template-characters.txt"
    character_files = [authoritative_characters, shared / "7000+symbols.txt"]
    if template_characters.is_file():
        character_files.append(template_characters)
    all_characters = {ord(char) for path in character_files for char in path.read_text("utf-8-sig")} - {9, 10, 13}
    destination = Path(font_output).resolve() / "vector"
    versions = {path: _version(path) for _, path in primary + fallbacks}
    characters = "".join(map(chr, sorted(all_characters)))
    inputs = (versions, fallbacks, profiles, _version(obb_path), characters)
    # The first line covers the complete build. Each following line describes one subset.
    marker = destination / ".inputs"
    previous = marker.read_bytes().splitlines() if marker.is_file() else []
    names = ["font-profiles.tsv", *(name for name, _ in primary + fallbacks)]
    assets = {f"mods/fonts/vector/{name}": destination / name for name in names}
    existing = {name: path for name, path in assets.items() if path.is_file()}
    if previous and previous[0] == repr((inputs, list(existing))).encode():
        return existing

    fonts = {path: _source_font(path) for path in versions}
    # Keep the in-memory snapshot and expand only the glyphs calibration reads.
    for font, _ in fonts.values():
        font.lazy = True
    wanted: dict[str, set[int]] = defaultdict(set)
    rows = []
    entries = {entry.name: entry for entry in read_obb_index(obb_path)}

    with obb_path.open("rb") as obb:
        for name, profile in profiles.items():
            if (entry := entries.get(f"{name}.font")) is None:
                raise ValueError(f"common.obb is missing {name}.font")
            template = read_template_font(read_obb_member(obb, entry))
            size = calibrate(template, profile.source_font, profile.pixel_size, oblique=profile.italic)
            if not 0 < size.pixel_size <= 128:
                raise ValueError(f"{name}: vector pixel_size outside (0, 128]")
            remaining = all_characters.copy()
            for filename, path in ((profile.source_font.name, profile.source_font), *fallbacks):
                cmap = fonts[path][1]
                wanted[filename].update(remaining & cmap.keys())
                remaining.difference_update(cmap)
            remaining.difference_update(template.codepoint_to_index)
            if remaining:
                missing = ", ".join(f"U+{cp:04X}" for cp in sorted(remaining))
                raise ValueError(f"{name}: vector fonts lack {missing}")
            rows.append(
                f"{name}\tfile:{profile.source_font.name}\t{int(profile.bold)}\t{int(profile.italic)}"
                f"\t{size.pixel_size}\t{size.baseline_shift_px}\n"
            )

    published = dict(primary)
    for name, path in fallbacks:
        if wanted[name]:
            published[name] = path
            rows.append(f"fallback\tfile:{name}\n")
        else:
            del assets[f"mods/fonts/vector/{name}"]
    stamps = [repr((inputs, list(assets))).encode()]
    destination.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".vector-stage-", dir=destination.parent) as temporary:
        staged = Path(temporary) / "vector"
        staged.mkdir()
        for name, path in published.items():
            styles = {key: profile for key, profile in profiles.items() if profile.source_font == path}
            chars = "".join(map(chr, sorted(wanted[name])))
            stamp = repr((name, versions[path], styles, chars)).encode()
            cached = destination / name
            if stamp in previous and cached.is_file():
                shutil.copyfile(cached, staged / name)
            else:
                _write_subset(fonts[path][0], staged / name, wanted[name])
            stamps.append(stamp)
        (staged / marker.name).write_bytes(b"\n".join(stamps))
        (staged / "font-profiles.tsv").write_bytes("".join(rows).encode("utf-8"))
        atomic_publish_dir(staged, destination)
    return assets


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
