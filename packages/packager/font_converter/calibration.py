"""Adaptive source-to-template metric calibration."""

from __future__ import annotations

import math
import statistics
from dataclasses import dataclass

from .model import Calibration, CalibrationRatio, CalibrationTarget, round_away


REFERENCE_TEXT = (
    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
    ".,:;!?()[]'\"-+/"
)
REFERENCE_CODEPOINTS = tuple(map(ord, REFERENCE_TEXT))
_DIGITS = frozenset(map(ord, "0123456789"))
_UPPERCASE = frozenset(map(ord, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"))
_LOWERCASE = frozenset(map(ord, "abcdefghijklmnopqrstuvwxyz"))
CJK_REFERENCE_CODEPOINTS = tuple(map(ord, "国田目中永明林相城语冠能量发现身时清风海命运"))


def _cjk_ink_calibration(target: CalibrationTarget, source, *, oblique=False) -> Calibration | None:
    """Align CJK ink to native capitals, independent of the source's Latin face.

    The slightly larger (105%) CJK ink box shares the capital box's center.
    Oblique CJK gets a further 4% optical enlargement about that same center,
    so its thinner strokes read comfortably beside upright body text.
    Font ascenders and SDF padding are not visible ink and must not set this scale.
    """
    capitals = [reference.box_px for cp, reference in target.references.items()
                if cp in _UPPERCASE and reference.box_px.bottom > reference.box_px.top]
    references = []
    for cp in CJK_REFERENCE_CODEPOINTS:
        if source.has_codepoint(cp):
            bounds = source.glyph_metric(cp).bounds_units
            if bounds is not None and bounds.bottom > bounds.top:
                references.append((cp,bounds))
    if len(capitals) < 8 or len(references) < 8:
        return None
    height = statistics.median(box.bottom-box.top for box in capitals)
    source_height = statistics.median(box.bottom-box.top for _,box in references)
    optical_scale = 1.04 if oblique else 1.0
    size = max(1,round_away(height*1.05*optical_scale/source_height*source.units_per_em))
    scale = size/source.units_per_em
    target_center = statistics.median((box.top+box.bottom)/2 for box in capitals)
    # Source outline coordinates grow upwards; raster coordinates grow downwards.
    source_center = statistics.median((box.top+box.bottom)/2 for _,box in references)
    return Calibration(size,scale,target_center+source_center*scale,
                       tuple(cp for cp,_ in references),(),False,(),"cjk-ink")


@dataclass(frozen=True)
class _Reference:
    codepoint: int
    advance_ratio: float
    height_ratio: float


def _category_count(codepoints: tuple[int, ...]) -> int:
    values = frozenset(codepoints)
    return sum(bool(values & category) for category in (_DIGITS, _UPPERCASE, _LOWERCASE))


def _usable_references(target: CalibrationTarget, source) -> tuple[_Reference, ...]:
    usable = []
    for codepoint in REFERENCE_CODEPOINTS:
        target_metric = target.references.get(codepoint)
        if target_metric is None:
            continue
        if not source.has_codepoint(codepoint):
            continue
        source_metric = source.glyph_metric(codepoint)
        bounds = source_metric.bounds_units
        if bounds is None or source_metric.advance_units <= 0:
            continue
        source_height = bounds.bottom - bounds.top
        target_height = target_metric.box_px.bottom - target_metric.box_px.top
        if source_height <= 0 or target_height <= 0 or target_metric.advance_px <= 0:
            continue
        advance_ratio = target_metric.advance_px / source_metric.advance_units
        height_ratio = target_height / source_height
        if not math.isfinite(advance_ratio) or not math.isfinite(height_ratio):
            raise ValueError("calibration ratios must be finite")
        if advance_ratio <= 0 or height_ratio <= 0:
            continue
        usable.append(_Reference(codepoint, advance_ratio, height_ratio))
    return tuple(usable)


def _filter_outliers(
    references: tuple[_Reference, ...],
) -> tuple[tuple[_Reference, ...], tuple[int, ...]]:
    if not references:
        return (), ()
    ratios = tuple(
        ratio
        for reference in references
        for ratio in (reference.advance_ratio, reference.height_ratio)
    )
    median = statistics.median(ratios)
    mad = statistics.median(abs(ratio - median) for ratio in ratios)
    if mad == 0:
        def accepted(ratio: float) -> bool:
            return ratio == median
    else:
        limit = 2.5 * mad

        def accepted(ratio: float) -> bool:
            return abs(ratio - median) <= limit

    kept = []
    rejected = []
    for reference in references:
        if accepted(reference.advance_ratio) and accepted(reference.height_ratio):
            kept.append(reference)
        else:
            rejected.append(reference.codepoint)
    return tuple(kept), tuple(rejected)


def _baseline_shift(
    target: CalibrationTarget,
    source,
    codepoints: tuple[int, ...],
    pixel_size: int,
) -> float:
    shifts = []
    for codepoint in codepoints:
        rendered = source.render_bounds(codepoint, pixel_size)
        if rendered.bottom <= rendered.top:
            continue
        shifts.append(target.references[codepoint].box_px.top - rendered.top)
    if shifts:
        return float(statistics.median(shifts))
    pixels_per_unit = pixel_size / source.units_per_em
    return target.baseline * target.uv_scale - source.ascender * pixels_per_unit


def calibrate(
    target: CalibrationTarget, source, override_size: int | None, *, align_cjk=False,
    oblique=False
) -> Calibration:
    """Calibrate one validated static source font to a template target."""

    if override_size is not None:
        if (
            isinstance(override_size, bool)
            or not isinstance(override_size, int)
            or not 1 <= override_size <= 65535
        ):
            raise ValueError("override_size must be a positive uint16 integer")

    if align_cjk and override_size is None:
        cjk = _cjk_ink_calibration(target,source,oblique=oblique)
        if cjk is not None:
            return cjk

    usable = _usable_references(target, source)
    kept, rejected = _filter_outliers(usable)
    kept_codepoints = tuple(reference.codepoint for reference in kept)
    sufficient = len(kept) >= 16 and _category_count(kept_codepoints) >= 2

    fallback_used = False
    if override_size is not None:
        pixel_size = override_size
        method = "explicit-size"
    elif sufficient:
        scale = statistics.median(
            ratio
            for reference in kept
            for ratio in (reference.advance_ratio, reference.height_ratio)
        )
        pixel_size = max(1, round_away(scale * source.units_per_em))
        method = "references"
    else:
        span = source.ascender - source.descender
        if span <= 0:
            raise ValueError("source line metrics must have a positive span")
        scale = target.line_height * target.uv_scale / span
        pixel_size = max(1, round_away(scale * source.units_per_em))
        fallback_used = True
        kept_codepoints = ()
        method = "line-metrics"

    if not 1 <= pixel_size <= 65535:
        raise ValueError("calibrated pixel size is outside uint16")
    pixels_per_unit = pixel_size / source.units_per_em
    alignment_codepoints = (
        kept_codepoints if sufficient or override_size is not None else ()
    )
    baseline_shift = _baseline_shift(target, source, alignment_codepoints, pixel_size)
    return Calibration(
        pixel_size,
        pixels_per_unit,
        baseline_shift,
        kept_codepoints,
        rejected,
        fallback_used if override_size is None else False,
        tuple(
            CalibrationRatio(
                reference.codepoint,
                reference.advance_ratio,
                reference.height_ratio,
            )
            for reference in usable
        ),
        method,
    )


def adaptive_line_metrics(
    target: CalibrationTarget, source, calibration: Calibration
) -> tuple[int, int]:
    """Scale source ascender and descender into fontex02 design units."""

    scale = calibration.pixels_per_unit / target.uv_scale
    line_height = round_away((source.ascender - source.descender) * scale)
    baseline = round_away(source.descender * scale)
    if not 1 <= line_height <= 32767:
        raise ValueError("adaptive line height is outside positive int16")
    if not -32768 <= baseline <= 32767:
        raise ValueError("adaptive baseline is outside int16")
    return line_height, baseline
