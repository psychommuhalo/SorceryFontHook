"""Build RGB SDF fonts directly from the calibrated profile inputs."""

from __future__ import annotations

import argparse
import io
import json
import os
import subprocess
import sys
import tempfile
import time
import zlib
from concurrent.futures import ProcessPoolExecutor
from contextlib import ExitStack
from dataclasses import replace
from functools import partial
from pathlib import Path

from PIL import Image

if __name__ == "__main__" and __package__ is None:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from packages.packager.font_converter.density import build_density_plan
from packages.packager.font_converter.distance import glyphs_from_atlas, pack_distance_font, prepare_vector_font
from packages.packager.font_converter.format_profiles.sfhsdf01 import _records
from packages.packager.font_converter.ktx import decode_distance_atlas
from packages.packager.font_converter.model import round_away
from packages.packager.font_converter.plan import build_font_plan
from packages.packager.font_converter.profile_config import discover_profiles, profile_with_inputs
from packages.packager.font_converter.publication import PublicationArtifact, publish_artifacts
from packages.packager.font_converter.source_font import SourceFont
from packages.packager.apply import read_obb_index


def _distance_glyphs(config, plan, native_codepoints, tool, workspace, em_size, threads):
    primary_size = plan.calibrations[0].pixel_size
    paths = (config.source_font, *config.fallback_source_fonts)
    glyphs = {}
    for path, source, calibration, selected in zip(
        paths, plan.sources, plan.calibrations, plan.source_codepoints
    ):
        selected = sorted(set(selected) - native_codepoints)
        if not selected:
            continue
        density = build_density_plan(plan.target, calibration, config.atlas_density)
        advances = {
            cp: round_away(source.advance_units(cp) * density.calibration.pixels_per_unit / density.target.uv_scale)
            for cp in selected
        }
        vector = workspace / f"input{path.suffix}"
        prepare_vector_font(path, vector, selected, oblique=config.synthetic_oblique == "auto")
        charset = workspace / "characters.txt"
        charset.write_text(",".join(f"0x{cp:X}" for cp in selected), "ascii")
        image_path, json_path = workspace / "atlas.png", workspace / "atlas.json"
        size = em_size * calibration.pixel_size / primary_size
        command = [str(tool), "-font", str(vector), "-charset", str(charset),
                   "-type", "sdf", "-size", str(size), "-pxrange", "8", "-yorigin", "top",
                   "-nokerning", "-threads", str(threads), "-imageout", str(image_path), "-json", str(json_path)]
        result = subprocess.run(command, capture_output=True, text=True, errors="replace")
        if result.returncode:
            raise RuntimeError(f"{config.name}: distance generation failed: {result.stdout} {result.stderr}")
        layout = json.loads(json_path.read_text("utf-8"))
        metrics = {"pixel_size": calibration.pixel_size, "baseline_shift_px": calibration.baseline_shift_px}
        with Image.open(image_path) as image:
            generated = glyphs_from_atlas(
                layout, image.convert("L"), metrics, plan.target.uv_scale, advances,
                bold=config.synthetic_bold == "auto",
            )
        if set(generated) != set(selected):
            raise ValueError(f"{config.name}: distance generator omitted glyphs")
        glyphs.update({cp: replace(glyph, tail=plan.target.regular_tail) for cp, glyph in generated.items()})
    return glyphs


def _build_profile(job, *, obb, tool, em_size, threads, compress_level):
    config, atlas_entry = job
    began = time.perf_counter()
    native = config.template_font.read_bytes()
    _, native_rows = _records(native)
    with obb.open("rb") as stream:
        stream.seek(atlas_entry.data_offset)
        png = stream.read(atlas_entry.packed_size)
    if atlas_entry.compressed:
        png = zlib.decompress(png)
    with tempfile.TemporaryDirectory(prefix="sfh-sdf-") as temporary, \
            Image.open(io.BytesIO(png)) as native_image, ExitStack() as sources:
        if native_image.mode != "L":
            raise ValueError(f"{config.name}: native atlas is not monochrome")
        native_image.load()
        plan = build_font_plan(
            config, lambda path: sources.enter_context(SourceFont.open(path)), template_bytes=native
        )
        glyphs = _distance_glyphs(config, plan, {row[0] for row in native_rows}, tool,
                                  Path(temporary), em_size, threads)
        uv = em_size / plan.calibrations[0].pixel_size * plan.target.uv_scale
        output, atlas, report = pack_distance_font(
            plan.codepoints, native, native_image, glyphs, uv, compress_level=compress_level,
        )
    report.update(profile=config.name, output_name=config.output_name, em_size=em_size,
                  seconds=round(time.perf_counter() - began, 2))
    return output, atlas, report


def build_distance_artifacts(configs, destination, obb, tool, *, em_size=60, compress_level=6, progress=None):
    entries = {entry.name: entry for entry in read_obb_index(obb)}
    jobs = [(config, entries[config.template_font.with_suffix(".ktx").name]) for config in configs]
    cpu_count = os.cpu_count() or 1
    workers = min(len(jobs), cpu_count, 4)
    build = partial(_build_profile, obb=obb, tool=tool, em_size=em_size,
                    threads=min(8, cpu_count // workers), compress_level=compress_level)
    reports, artifacts = [], []
    with ExitStack() as stack:
        if workers == 1:
            results = map(build, jobs)
        else:
            pool = stack.enter_context(ProcessPoolExecutor(max_workers=workers))
            results = pool.map(build, jobs)
        for output, atlas, report in results:
            name = report["output_name"]
            artifacts.extend((
                PublicationArtifact(destination / f"{name}.font", output, _records),
                PublicationArtifact(destination / f"{name}.ktx", atlas, decode_distance_atlas),
            ))
            reports.append(report)
            if progress is not None:
                progress(report, len(reports))
    return artifacts, reports


def build_distance_fonts(
    profiles: Path, fonts: Path, obb: Path, tool: Path, names=None, *, em_size=60,
    character_source_override: Path | None = None, generated_fallback_dir: Path | None = None,
):
    """Publish distance font pairs and build-report.json under fonts/distance."""
    # At 60px all profiles fit in three 4096px planes, including the quad border.
    profiles, fonts, obb, tool = (Path(path).resolve() for path in (profiles, fonts, obb, tool))
    if not tool.is_file():
        raise ValueError(f"msdf-atlas-gen executable missing: {tool}")
    selected = tuple(names) if names else None
    available = {config.name: config for config in discover_profiles(
        profiles, profile_names=selected, character_source_override=character_source_override,
    )}
    selected = selected or tuple(available)
    if not selected or any(name not in available for name in selected):
        raise ValueError("requested distance font profiles missing")
    destination = fonts / "distance"
    start = time.perf_counter()
    configs = [profile_with_inputs(available[profile], character_source_override, generated_fallback_dir)
               for profile in selected]

    def progress(report, _count):
        print(f'{report["profile"]}: {report["glyphs"]} glyphs, {report["native_glyphs"]} original, '
              f'{em_size}px SDF, {report["seconds"]}s', flush=True)

    artifacts, reports = build_distance_artifacts(configs, destination, obb, tool, em_size=em_size,
                                                 progress=progress)
    report = {"fonts": reports, "seconds": round(time.perf_counter() - start, 2)}
    artifacts.append(PublicationArtifact(
        destination / "build-report.json", json.dumps(report, ensure_ascii=False, indent=2).encode("utf-8"), json.loads
    ))
    publish_artifacts(artifacts)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profiles", type=Path, default=Path("config/font-profiles"))
    parser.add_argument("--fonts", type=Path, default=Path(".generated/fonts"))
    parser.add_argument("--obb", type=Path, default=Path("../common.obb"))
    parser.add_argument("--tool", type=Path, required=True)
    parser.add_argument("--profile", action="append")
    parser.add_argument("--character-source", type=Path)
    parser.add_argument("--generated-fallback-dir", type=Path)
    options = parser.parse_args()
    build_distance_fonts(
        options.profiles, options.fonts, options.obb, options.tool, options.profile,
        character_source_override=options.character_source, generated_fallback_dir=options.generated_fallback_dir,
    )


if __name__ == "__main__":
    main()
