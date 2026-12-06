"""Immutable data models shared by font conversion stages."""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
from types import MappingProxyType

from .charset import TextSource

def _integer(value: object, name: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"{name} must be an integer")
    return value


def _range(value: object, name: str, low: int, high: int) -> int:
    value = _integer(value, name)
    if not low <= value <= high:
        raise ValueError(f"{name} outside [{low}, {high}]")
    return value


def _finite(value: object, name: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{name} must be numeric")
    value = float(value)
    if not math.isfinite(value):
        raise ValueError(f"{name} must be finite")
    return value


def _codepoint(value: object, name: str = "codepoint") -> int:
    value = _range(value, name, 1, 0xFFFF)
    if 0xD800 <= value <= 0xDFFF:
        raise ValueError(f"{name} is a surrogate")
    return value


def round_away(value: float) -> int:
    """Round finite values to nearest integer, breaking ties away from zero."""

    value = _finite(value, "value")
    return math.floor(value + 0.5) if value >= 0 else math.ceil(value - 0.5)


@dataclass(frozen=True)
class PixelBox:
    left: float
    top: float
    right: float
    bottom: float

    def __post_init__(self) -> None:
        values = tuple(_finite(getattr(self, field), field) for field in ("left", "top", "right", "bottom"))
        if values[2] < values[0] or values[3] < values[1]:
            raise ValueError("PixelBox dimensions must not be negative")
        for field, value in zip(("left", "top", "right", "bottom"), values):
            object.__setattr__(self, field, value)


@dataclass(frozen=True)
class ReferenceMetric:
    advance_px: float
    box_px: PixelBox

    def __post_init__(self) -> None:
        advance = _finite(self.advance_px, "advance_px")
        if advance < 0:
            raise ValueError("advance_px must be non-negative")
        if not isinstance(self.box_px, PixelBox):
            raise ValueError("box_px must be PixelBox")
        if self.box_px.right == self.box_px.left or self.box_px.bottom == self.box_px.top:
            raise ValueError("box_px dimensions must be positive")
        object.__setattr__(self, "advance_px", advance)


@dataclass(frozen=True)
class CalibrationTarget:
    line_height: int
    baseline: int
    padding: int
    uv_scale: float
    uv_bits: int
    units_per_em: int
    atlas_size: int
    regular_tail: int
    references: Mapping[int, ReferenceMetric]

    def __post_init__(self) -> None:
        object.__setattr__(self, "line_height", _range(self.line_height, "line_height", 1, 32767))
        object.__setattr__(self, "baseline", _range(self.baseline, "baseline", -32768, 32767))
        object.__setattr__(self, "padding", _range(self.padding, "padding", 0, 65535))
        uv_scale = _finite(self.uv_scale, "uv_scale")
        if uv_scale <= 0:
            raise ValueError("uv_scale must be positive")
        object.__setattr__(self, "uv_scale", uv_scale)
        object.__setattr__(self, "uv_bits", _range(self.uv_bits, "uv_bits", 0, 0xFFFFFFFF))
        object.__setattr__(self, "units_per_em", _range(self.units_per_em, "units_per_em", 1, 65535))
        object.__setattr__(self, "atlas_size", _range(self.atlas_size, "atlas_size", 1, 65535))
        object.__setattr__(self, "regular_tail", _range(self.regular_tail, "regular_tail", 0, 65535))
        if not isinstance(self.references, Mapping):
            raise ValueError("references must be a mapping")
        copied = {}
        for codepoint, reference in self.references.items():
            copied[_codepoint(codepoint)] = reference
            if not isinstance(reference, ReferenceMetric):
                raise ValueError("references must contain ReferenceMetric values")
        object.__setattr__(self, "references", MappingProxyType(copied))


@dataclass(frozen=True)
class SourceGlyphMetric:
    codepoint: int
    glyph_name: str
    advance_units: float
    bounds_units: PixelBox | None

    def __post_init__(self) -> None:
        object.__setattr__(self, "codepoint", _codepoint(self.codepoint))
        if not isinstance(self.glyph_name, str) or not self.glyph_name:
            raise ValueError("glyph_name must be non-empty")
        advance = _finite(self.advance_units, "advance_units")
        if advance < 0:
            raise ValueError("advance_units must be non-negative")
        object.__setattr__(self, "advance_units", advance)
        if self.bounds_units is not None and not isinstance(self.bounds_units, PixelBox):
            raise ValueError("bounds_units must be PixelBox or None")


@dataclass(frozen=True)
class CalibrationRatio:
    codepoint: int
    advance_ratio: float
    height_ratio: float

    def __post_init__(self) -> None:
        object.__setattr__(self, "codepoint", _codepoint(self.codepoint))
        for field in ("advance_ratio", "height_ratio"):
            value = _finite(getattr(self, field), field)
            if value <= 0:
                raise ValueError(f"{field} must be positive")
            object.__setattr__(self, field, value)


@dataclass(frozen=True)
class Calibration:
    pixel_size: int
    pixels_per_unit: float
    baseline_shift_px: float
    reference_codepoints: tuple[int, ...]
    rejected_codepoints: tuple[int, ...]
    fallback_used: bool
    ratios: tuple[CalibrationRatio, ...] = ()
    method: str = "unspecified"

    def __post_init__(self) -> None:
        object.__setattr__(self, "pixel_size", _range(self.pixel_size, "pixel_size", 1, 65535))
        ppu = _finite(self.pixels_per_unit, "pixels_per_unit")
        if ppu <= 0:
            raise ValueError("pixels_per_unit must be positive")
        object.__setattr__(self, "pixels_per_unit", ppu)
        object.__setattr__(self, "baseline_shift_px", _finite(self.baseline_shift_px, "baseline_shift_px"))
        for field in ("reference_codepoints", "rejected_codepoints"):
            values = tuple(_codepoint(cp, field) for cp in getattr(self, field))
            object.__setattr__(self, field, values)
        if not isinstance(self.fallback_used, bool):
            raise ValueError("fallback_used must be bool")
        ratios = tuple(self.ratios)
        if any(not isinstance(ratio, CalibrationRatio) for ratio in ratios):
            raise ValueError("ratios must contain CalibrationRatio values")
        object.__setattr__(self, "ratios", ratios)
        if self.method not in ("unspecified", "references", "line-metrics", "explicit-size", "cjk-ink"):
            raise ValueError("unsupported calibration method")


@dataclass(frozen=True)
class GeneratedGlyph:
    codepoint: int
    x_advance: int
    offset_x: int
    offset_y: int
    box_right: int
    box_bottom: int
    texture_x: int
    texture_y: int
    tail: int
    mask_width: int
    mask_height: int
    mask_bytes: bytes

    def __post_init__(self) -> None:
        object.__setattr__(self, "codepoint", _codepoint(self.codepoint))
        for field in ("x_advance", "offset_x", "offset_y", "box_right", "box_bottom"):
            object.__setattr__(self, field, _range(getattr(self, field), field, -32768, 32767))
        for field in ("texture_x", "texture_y", "tail"):
            object.__setattr__(self, field, _range(getattr(self, field), field, 0, 65535))
        width = _range(self.mask_width, "mask_width", 0, 65535)
        height = _range(self.mask_height, "mask_height", 0, 65535)
        object.__setattr__(self, "mask_width", width)
        object.__setattr__(self, "mask_height", height)
        if not isinstance(self.mask_bytes, bytes) or len(self.mask_bytes) != width * height:
            raise ValueError("mask_bytes length must match mask dimensions")


@dataclass(frozen=True)
class ProfileConfig:
    name: str
    directory: Path
    format_name: str
    template_font: Path
    source_font: Path
    output_name: str
    pixel_size: int | None
    sources: tuple[TextSource, ...]
    fallback: int
    preview_text: str
    fallback_source_fonts: tuple[Path, ...] = ()
    line_height_mode: str = "template"
    synthetic_oblique: str = "none"
    synthetic_bold: str = "none"
    ini_sha256: str | None = None
    atlas_density: float = 1.0
    max_atlas_size: int = 4096
