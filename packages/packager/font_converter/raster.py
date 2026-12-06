"""Deterministic grayscale source glyph rasterization."""

from __future__ import annotations

import math
from collections.abc import Iterable
from typing import Callable

from PIL import Image, ImageFilter, ImageOps

from .model import Calibration, CalibrationTarget, GeneratedGlyph, round_away


AUTO_SYNTHETIC_OBLIQUE_SHEAR = 0.20
_SYNTHETIC_OBLIQUE_MARGIN = 1


def _oblique_mask(left, top, width, height, mask_bytes):
    right = left + width
    bottom = top + height
    shear = AUTO_SYNTHETIC_OBLIQUE_SHEAR
    transformed_left = (
        math.floor(min(left - shear * top, left - shear * bottom))
        - _SYNTHETIC_OBLIQUE_MARGIN
    )
    transformed_right = (
        math.ceil(max(right - shear * top, right - shear * bottom))
        + _SYNTHETIC_OBLIQUE_MARGIN
    )
    image = Image.frombytes("L", (width, height), mask_bytes)
    transformed = image.transform(
        (transformed_right - transformed_left, height),
        Image.Transform.AFFINE,
        (
            1.0,
            shear,
            transformed_left + shear * top - left,
            0.0,
            1.0,
            0.0,
        ),
        resample=Image.Resampling.BILINEAR,
        fillcolor=0,
    )
    ink_box = transformed.getbbox()
    if ink_box is None:
        return 0, 0, 0, 0, b""
    cropped = transformed.crop((ink_box[0], 0, ink_box[2], height))
    return (
        transformed_left + ink_box[0],
        top,
        cropped.width,
        height,
        cropped.tobytes(),
    )


def rasterize(
    codepoints: Iterable[int],
    source,
    target: CalibrationTarget,
    calibration: Calibration,
    progress: Callable[[int, int], None] | None = None,
    *,
    synthetic_oblique: str = "none",
    synthetic_bold: str = "none",
) -> tuple[GeneratedGlyph, ...]:
    """Render requested BMP codepoints with source-derived logical metrics."""

    ordered = tuple(codepoints)
    if progress is not None and not callable(progress):
        raise ValueError("progress must be callable")
    if synthetic_oblique not in ("none", "auto"):
        raise ValueError("synthetic_oblique must be 'none' or 'auto'")
    if synthetic_bold not in ("none", "auto"):
        raise ValueError("synthetic_bold must be 'none' or 'auto'")
    source.require_codepoints(ordered)
    glyphs = []
    total = len(ordered)
    for completed, codepoint in enumerate(ordered, start=1):
        advance_units = source.advance_units(codepoint)
        x_advance = round_away(
            advance_units * calibration.pixels_per_unit / target.uv_scale
        )
        left, top, width, height, mask_bytes = source.render_mask(
            codepoint, calibration.pixel_size
        )
        if synthetic_bold == "auto" and width and height:
            image = Image.frombytes("L", (width, height), mask_bytes)
            image = ImageOps.expand(image, border=1).filter(ImageFilter.MaxFilter(3))
            left, top = left - 1, top - 1
            width, height, mask_bytes = image.width, image.height, image.tobytes()
        if synthetic_oblique == "auto" and width and height:
            left, top, width, height, mask_bytes = _oblique_mask(
                left, top, width, height, mask_bytes
            )
        if width == 0 or height == 0:
            offset_x = offset_y = box_right = box_bottom = 0
        else:
            shifted_top = top + calibration.baseline_shift_px
            offset_x = round_away(left / target.uv_scale)
            offset_y = round_away(shifted_top / target.uv_scale)
            box_right = round_away((left + width) / target.uv_scale)
            box_bottom = round_away((shifted_top + height) / target.uv_scale)
            if synthetic_oblique == "auto" or synthetic_bold == "auto":
                while math.ceil((box_right - offset_x) * target.uv_scale) < width:
                    box_right += 1
                while math.ceil((box_bottom - offset_y) * target.uv_scale) < height:
                    box_bottom += 1
        glyphs.append(
            GeneratedGlyph(
                codepoint,
                x_advance,
                offset_x,
                offset_y,
                box_right,
                box_bottom,
                0,
                0,
                target.regular_tail,
                width,
                height,
                mask_bytes,
            )
        )
        if progress is not None and (completed % 250 == 0 or completed == total):
            progress(completed, total)
    return tuple(glyphs)


def rasterize_with_fallbacks(
    codepoints: Iterable[int],
    sources,
    target: CalibrationTarget,
    calibrations,
    progress: Callable[[int, int], None] | None = None,
    *,
    synthetic_oblique: str = "none",
    synthetic_bold: str = "none",
) -> tuple[tuple[GeneratedGlyph, ...], tuple[tuple[int, ...], ...]]:
    """Render with ordered source selection and restore request order."""

    ordered = tuple(codepoints)
    sources = tuple(sources)
    calibrations = tuple(calibrations)
    if not sources or len(sources) != len(calibrations):
        raise ValueError("sources and calibrations must be non-empty and have equal length")
    source_codepoints = [[] for _ in sources]
    source_indices = []
    missing = []
    for codepoint in ordered:
        source_index = next(
            (
                index
                for index, source in enumerate(sources)
                if source.has_codepoint(codepoint)
            ),
            None,
        )
        if source_index is None:
            missing.append(codepoint)
            continue
        source_codepoints[source_index].append(codepoint)
        source_indices.append(source_index)
    if missing:
        formatted = ", ".join(
            f"U+{codepoint:04X}" for codepoint in dict.fromkeys(missing)
        )
        raise ValueError(f"fonts are missing codepoints: {formatted}")

    total = len(ordered)

    def source_progress(offset):
        if progress is None:
            return None

        def report(completed, _source_total):
            progress(offset + completed, total)

        return report

    offsets = []
    offset = 0
    for selected in source_codepoints:
        offsets.append(offset)
        offset += len(selected)
    glyph_groups = tuple(
        rasterize(
            selected,
            source,
            target,
            calibration,
            source_progress(offset),
            synthetic_oblique=synthetic_oblique,
            synthetic_bold=synthetic_bold,
        )
        for source, calibration, selected, offset in zip(
            sources, calibrations, source_codepoints, offsets
        )
    )
    iterators = tuple(iter(glyphs) for glyphs in glyph_groups)
    merged = tuple(
        next(iterators[source_index]) for source_index in source_indices
    )
    return (
        merged,
        tuple(tuple(dict.fromkeys(selected)) for selected in source_codepoints),
    )


__all__ = (
    "AUTO_SYNTHETIC_OBLIQUE_SHEAR",
    "rasterize",
    "rasterize_with_fallbacks",
)
