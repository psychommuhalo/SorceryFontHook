"""End-to-end adaptive font profile conversion orchestration."""

from __future__ import annotations

import hashlib
import io
import json
import os
import platform
from concurrent.futures import ProcessPoolExecutor
from contextlib import ExitStack
from dataclasses import dataclass
from functools import partial
from pathlib import Path
from types import MappingProxyType
from typing import Callable, Iterable, Mapping

import PIL
import fontTools
from PIL import Image

from .density import build_density_plan
from .format_profiles import GeneratedFont, detect_profile
from .model import ProfileConfig
from .packer import pack_glyphs
from .preview import build_preview
from .plan import build_font_plan
from .profile_config import INI_NAME, STANDARD_CJK_PUNCTUATION, profile_input_name, profile_with_inputs
from .publication import PublicationArtifact, publish_artifacts
from .raster import AUTO_SYNTHETIC_OBLIQUE_SHEAR, rasterize
from .relationships import extract_relationships
from .source_font import SourceFont
from .calibration import adaptive_line_metrics


ProgressCallback = Callable[[str, int, int], None]
PACKING_GUTTER = 4


@dataclass(frozen=True)
class ConversionResult:
    profile: str
    font_path: Path
    atlas_path: Path
    manifest_path: Path
    preview_path: Path
    glyph_count: int
    atlas_width: int
    atlas_height: int
    hashes: Mapping[str, str]

    def __post_init__(self) -> None:
        for field in ("font_path", "atlas_path", "manifest_path", "preview_path"):
            object.__setattr__(self, field, Path(getattr(self, field)))
        object.__setattr__(self, "hashes", MappingProxyType(dict(self.hashes)))


@dataclass(frozen=True)
class _Input:
    path: Path
    relative: str
    data: bytes | None
    sha256: str


@dataclass(frozen=True)
class _Prepared:
    result: ConversionResult
    inputs: tuple[_Input, ...]
    generated_artifacts: tuple[PublicationArtifact, ...]
    deployment_artifacts: tuple[PublicationArtifact, ...]


def _checkpoint(phase: str) -> None:
    """Fault-injection boundary for input mutation tests."""


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_path(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _relative(directory: Path, path: Path) -> str:
    return profile_input_name(directory, path)


def _input_paths(config: ProfileConfig) -> tuple[Path, ...]:
    ordered = [config.directory / INI_NAME, config.template_font, config.source_font]
    ordered.extend(config.fallback_source_fonts)
    ordered.extend(Path(source.value) for source in config.sources if source.kind == "file")
    result = []
    seen = set()
    for path in ordered:
        resolved = path.resolve()
        if resolved in seen:
            continue
        seen.add(resolved)
        result.append(resolved)
    return tuple(result)


def _read_inputs(config: ProfileConfig) -> tuple[_Input, ...]:
    inputs = []
    template_path = config.template_font.resolve()
    for path in _input_paths(config):
        if not path.is_file():
            raise ValueError(f"input is not a file: {path.name}")
        data = path.read_bytes() if path == template_path else None
        sha256 = _sha256(data) if data is not None else _sha256_path(path)
        inputs.append(_Input(path, _relative(config.directory, path), data, sha256))
    return tuple(inputs)


def _rehash_inputs(prepared: tuple[_Prepared, ...]) -> None:
    for conversion in prepared:
        for original in conversion.inputs:
            try:
                current = _sha256_path(original.path)
            except OSError as error:
                raise ValueError(
                    f"input changed before publication: {conversion.result.profile}/{original.relative}"
                ) from error
            if current != original.sha256:
                raise ValueError(
                    f"input changed before publication: {conversion.result.profile}/{original.relative}"
                )


def _validate_png(data: bytes, size: tuple[int, int] | None = None) -> None:
    try:
        with Image.open(io.BytesIO(data)) as image:
            image.load()
            if image.format != "PNG" or image.mode != "L":
                raise ValueError("output image must be an 8-bit grayscale PNG")
            if size is not None and image.size != size:
                raise ValueError("output PNG dimensions disagree with atlas")
            if image.info:
                raise ValueError("output PNG must not contain metadata")
    except (OSError, SyntaxError) as error:
        raise ValueError(f"invalid output PNG: {error}") from error


def _manifest_bytes(document: dict) -> bytes:
    return (
        json.dumps(document, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
        + "\n"
    ).encode("utf-8")


def _manifest_validator(data: bytes) -> None:
    if not data.endswith(b"\n"):
        raise ValueError("manifest must end with a newline")
    document = json.loads(data.decode("utf-8", errors="strict"))
    if _manifest_bytes(document) != data:
        raise ValueError("manifest JSON is not canonical")


def _effective_sources(config: ProfileConfig) -> list[dict[str, str]]:
    values = []
    for source in config.sources:
        value = (
            _relative(config.directory, Path(source.value))
            if source.kind == "file"
            else source.value
        )
        values.append({"kind": source.kind, "value": value})
    return values


def _calibration_document(calibration) -> dict:
    return {
        "method": calibration.method,
        "pixel_size": calibration.pixel_size,
        "pixels_per_unit": calibration.pixels_per_unit,
        "baseline_shift_px": calibration.baseline_shift_px,
        "fallback_used": calibration.fallback_used,
        "reference_codepoints": [
            f"U+{codepoint:04X}" for codepoint in calibration.reference_codepoints
        ],
        "rejected_codepoints": [
            f"U+{codepoint:04X}" for codepoint in calibration.rejected_codepoints
        ],
        "ratios": [
            {
                "codepoint": f"U+{ratio.codepoint:04X}",
                "advance": ratio.advance_ratio,
                "height": ratio.height_ratio,
            }
            for ratio in calibration.ratios
        ],
    }


def _open_cached_source(path, sha256, source_cache, source_stack):
    cached_source = source_cache.get(sha256)
    if cached_source is not None:
        return cached_source
    source = source_stack.enter_context(SourceFont.open(path))
    source_cache[sha256] = source
    return source


def _prepare_profile(
    config: ProfileConfig,
    generated_root: Path,
    deploy_dir: Path | None,
    progress: ProgressCallback | None,
    source_cache: dict[str, SourceFont],
    source_stack: ExitStack,
) -> _Prepared:
    if not isinstance(config, ProfileConfig):
        raise ValueError("config must be ProfileConfig")
    inputs = _read_inputs(config)
    input_by_path = {item.path: item for item in inputs}
    ini_input = input_by_path[(config.directory / INI_NAME).resolve()]
    if config.ini_sha256 is not None and ini_input.sha256 != config.ini_sha256:
        raise ValueError(f"profile INI changed after discovery: {config.name}")
    discovery_ini_sha256 = config.ini_sha256 or ini_input.sha256
    template_bytes = input_by_path[config.template_font.resolve()].data
    if template_bytes is None:
        raise RuntimeError("template input bytes were not retained")
    def open_source(path):
        return _open_cached_source(path, input_by_path[path.resolve()].sha256, source_cache, source_stack)

    plan = build_font_plan(config, open_source, template_bytes=template_bytes)
    format_profile, template, target = plan.format_profile, plan.template, plan.target
    codepoints = plan.codepoints
    source = plan.sources[0]
    calibration = plan.calibrations[0]
    density_plans = tuple(
        build_density_plan(target, item, config.atlas_density)
        for item in plan.calibrations
    )
    primary_plan = density_plans[0]
    if len({plan.target.uv_bits for plan in density_plans}) != 1:
        raise ValueError("density plans must produce the same output UV bits")
    output_target = primary_plan.target

    source_codepoints = plan.source_codepoints
    offset = 0
    glyph_by_codepoint = {}
    for face, density, selected in zip(plan.sources, density_plans, source_codepoints):
        raster_progress = None
        if progress is not None:
            def raster_progress(completed, _total, start=offset):
                progress(config.name, start + completed, len(codepoints))

        glyph_by_codepoint.update(
            (glyph.codepoint, glyph) for glyph in rasterize(
                selected, face, output_target, density.calibration, raster_progress,
                synthetic_oblique=config.synthetic_oblique, synthetic_bold=config.synthetic_bold,
            )
        )
        offset += len(selected)
    glyphs = tuple(glyph_by_codepoint[codepoint] for codepoint in codepoints)
    ligatures, kernings = extract_relationships(
        source,
        source_codepoints[0],
        primary_plan.calibration,
        output_target.uv_scale,
    )

    packed = pack_glyphs(
        glyphs,
        start_side=min(target.atlas_size, config.max_atlas_size),
        uv_scale=output_target.uv_scale,
        padding=PACKING_GUTTER,
        max_size=config.max_atlas_size,
    )
    line_height = baseline = None
    if config.line_height_mode == "auto":
        line_height, baseline = adaptive_line_metrics(
            output_target, source, primary_plan.calibration
        )
    generated = GeneratedFont(
        glyphs=packed.glyphs,
        ligatures=ligatures,
        kernings=kernings,
        atlas_width=packed.width,
        atlas_height=packed.height,
        line_height=line_height,
        baseline=baseline,
        uv_scale=output_target.uv_scale,
    )
    font_bytes = format_profile.build_font(template, generated)
    preview_bytes = build_preview(
        config.preview_text, packed.glyphs, kernings, output_target.uv_scale
    )

    output_hashes = {
        "font": _sha256(font_bytes),
        "atlas": _sha256(packed.png_bytes),
        "preview": _sha256(preview_bytes),
    }
    punctuation_set = frozenset(map(ord, STANDARD_CJK_PUNCTUATION))
    calibration_document = _calibration_document(calibration)
    manifest = {
        "schema_version": 1,
        "profile": config.name,
        "format": format_profile.name,
        "inputs": [
            {"path": item.relative, "sha256": item.sha256} for item in inputs
        ],
        "config": {
            "atlas_density": config.atlas_density,
            "format": config.format_name,
            "ini_sha256": discovery_ini_sha256,
            "template_font": _relative(config.directory, config.template_font),
            "source_font": _relative(config.directory, config.source_font),
            "output_name": config.output_name,
            "size": "auto" if config.pixel_size is None else config.pixel_size,
            "line_height": config.line_height_mode,
            "max_atlas_size": config.max_atlas_size,
            "synthetic_oblique": config.synthetic_oblique,
            "synthetic_bold": config.synthetic_bold,
            "synthetic_oblique_shear": (
                AUTO_SYNTHETIC_OBLIQUE_SHEAR
                if config.synthetic_oblique == "auto"
                else 0.0
            ),
            "fallback": f"U+{config.fallback:04X}",
            "preview_text": config.preview_text,
            "punctuation": (
                "standard-cjk"
                if any(
                    source.kind == "text"
                    and source.value == STANDARD_CJK_PUNCTUATION
                    for source in config.sources
                )
                else ""
            ),
            "sources": _effective_sources(config),
        },
        "dependencies": {
            "python": platform.python_version(),
            "Pillow": PIL.__version__,
            "fontTools": fontTools.__version__,
        },
        "calibration": calibration_document,
        "codepoints": [
            {
                "index": index,
                "codepoint": f"U+{glyph.codepoint:04X}",
                "advance": glyph.x_advance,
                "box": [glyph.offset_x, glyph.offset_y, glyph.box_right, glyph.box_bottom],
                "texture": [glyph.texture_x, glyph.texture_y],
            }
            for index, glyph in enumerate(packed.glyphs)
        ],
        "punctuation": [
            f"U+{codepoint:04X}" for codepoint in codepoints if codepoint in punctuation_set
        ],
        "relationships": {
            "ligature_count": len(ligatures),
            "kerning_count": len(kernings),
            "ligatures": [
                [f"U+{item.left:04X}", f"U+{item.right:04X}", f"U+{item.result_codepoint:04X}"]
                for item in ligatures
            ],
            "kernings": [
                [f"U+{item.left:04X}", f"U+{item.right:04X}", item.amount]
                for item in kernings
            ],
        },
        "atlas": {
            "width": packed.width,
            "height": packed.height,
            "mode": packed.mode,
            "template_units_per_em": target.units_per_em,
            "template_atlas_size": target.atlas_size,
            "template_field18": target.padding,
            "packing_gutter": PACKING_GUTTER,
            "uv_scale": output_target.uv_scale,
            "uv_bits": output_target.uv_bits,
            "template_uv_scale": target.uv_scale,
            "template_uv_bits": target.uv_bits,
            "output_uv_scale": output_target.uv_scale,
            "output_uv_bits": output_target.uv_bits,
            "requested_density": primary_plan.requested_density,
            "effective_density": primary_plan.effective_density,
        },
        "outputs": {
            "font": {"path": f"{config.output_name}.font", "sha256": output_hashes["font"]},
            "atlas": {"path": f"{config.output_name}.ktx", "sha256": output_hashes["atlas"]},
            "preview": {"path": f"{config.output_name}.preview.png", "sha256": output_hashes["preview"]},
        },
    }
    if config.fallback_source_fonts:
        manifest["config"]["fallback_source_fonts"] = [
            _relative(config.directory, path)
            for path in config.fallback_source_fonts
        ]
    source_paths = (config.source_font, *config.fallback_source_fonts)
    source_sha256s = tuple(input_by_path[path.resolve()].sha256 for path in source_paths)
    source_calibrations = plan.calibrations
    manifest["font_sources"] = [
        {
            "role": "primary" if index == 0 else f"fallback-{index}",
            "path": _relative(config.directory, path),
            "sha256": sha256,
            "codepoints": [
                f"U+{codepoint:04X}"
                for codepoint in source_codepoints[index]
            ],
            "calibration": _calibration_document(source_calibration),
            "raster_pixel_size": density_plans[index].calibration.pixel_size,
        }
        for index, (path, sha256, source_calibration) in enumerate(
            zip(source_paths, source_sha256s, source_calibrations)
        )
    ]
    manifest_data = _manifest_bytes(manifest)
    _manifest_validator(manifest_data)
    output_hashes["manifest"] = _sha256(manifest_data)

    generated_root = Path(generated_root)
    font_path = generated_root / f"{config.output_name}.font"
    atlas_path = generated_root / f"{config.output_name}.ktx"
    manifest_path = generated_root / f"{config.output_name}.manifest.json"
    preview_path = generated_root / f"{config.output_name}.preview.png"
    atlas_width = packed.width
    atlas_height = packed.height

    def font_validator(
        data, profile=format_profile, width=atlas_width, height=atlas_height
    ):
        return profile.validate_font(data, width, height)

    def atlas_validator(data, size=(atlas_width, atlas_height)):
        return _validate_png(data, size)

    def preview_validator(data):
        return _validate_png(data)

    generated_artifacts = (
        PublicationArtifact(font_path, font_bytes, font_validator),
        PublicationArtifact(atlas_path, packed.png_bytes, atlas_validator),
        PublicationArtifact(manifest_path, manifest_data, _manifest_validator),
        PublicationArtifact(preview_path, preview_bytes, preview_validator),
    )
    deployment_artifacts = ()
    if deploy_dir is not None:
        deploy_dir = Path(deploy_dir)
        deployment_artifacts = (
            PublicationArtifact(deploy_dir / font_path.name, font_bytes, font_validator),
            PublicationArtifact(deploy_dir / atlas_path.name, packed.png_bytes, atlas_validator),
        )
    result = ConversionResult(
        config.name,
        font_path,
        atlas_path,
        manifest_path,
        preview_path,
        len(packed.glyphs),
        packed.width,
        packed.height,
        output_hashes,
    )
    return _Prepared(result, inputs, generated_artifacts, deployment_artifacts)


def convert_profiles(
    configs: Iterable[ProfileConfig],
    generated_root: Path,
    deploy_dir: Path | None = None,
    progress: ProgressCallback | None = None,
    *,
    character_source_override: Path | None = None,
    generated_fallback_dir: Path | None = None,
) -> tuple[ConversionResult, ...]:
    """Convert a complete batch before publishing it as one transaction."""

    configs = tuple(configs)
    if not configs:
        raise ValueError("no profiles selected")
    if progress is not None and not callable(progress):
        raise ValueError("progress must be callable")
    with ExitStack() as source_stack:
        source_cache: dict[str, SourceFont] = {}
        prepared = tuple(
            _prepare_profile(
                profile_with_inputs(config, character_source_override, generated_fallback_dir),
                Path(generated_root),
                deploy_dir,
                progress,
                source_cache,
                source_stack,
            )
            for config in configs
        )
    _checkpoint("before_rehash")
    _rehash_inputs(prepared)
    publish_artifacts(
        artifact for conversion in prepared for artifact in conversion.generated_artifacts
    )
    if deploy_dir is not None:
        publish_artifacts(
            artifact for conversion in prepared for artifact in conversion.deployment_artifacts
        )
    return tuple(conversion.result for conversion in prepared)


def _prepare_bitmap_pair(config: ProfileConfig):
    with ExitStack() as sources:
        prepared = _prepare_profile(config, config.directory, None, None, {}, sources)
    _rehash_inputs((prepared,))
    font, atlas = prepared.generated_artifacts[:2]
    return (font.data, atlas.data, prepared.result.atlas_width, prepared.result.atlas_height)


def build_bitmap_artifacts(configs, destination: Path, progress):
    workers = min(len(configs), os.cpu_count() or 1, 4)
    artifacts = []
    with ExitStack() as stack:
        if workers == 1:
            results = map(_prepare_bitmap_pair, configs)
        else:
            pool = stack.enter_context(ProcessPoolExecutor(max_workers=workers))
            results = pool.map(_prepare_bitmap_pair, configs)
        for index, config in enumerate(configs):
            progress(index)
            font, atlas, width, height = next(results)
            encoding = detect_profile(font, config.format_name)
            artifacts.extend((
                PublicationArtifact(destination / f"{config.output_name}.font", font,
                                    partial(encoding.validate_font, atlas_width=width, atlas_height=height)),
                PublicationArtifact(destination / f"{config.output_name}.ktx", atlas,
                                    partial(_validate_png, size=(width, height))),
            ))
    return artifacts


def convert_profile(
    config: ProfileConfig,
    generated_root: Path,
    progress: ProgressCallback | None = None,
    *,
    character_source_override: Path | None = None,
    generated_fallback_dir: Path | None = None,
) -> ConversionResult:
    """Convert and atomically publish one profile."""

    return convert_profiles(
        (config,), generated_root, progress=progress,
        character_source_override=character_source_override,
        generated_fallback_dir=generated_fallback_dir,
    )[0]


__all__ = ("ConversionResult", "PACKING_GUTTER", "convert_profile", "convert_profiles")
