"""Shared serializer boundary for binary font format profiles."""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Any, Protocol

from ..model import GeneratedGlyph


def _integer(value: object, name: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"{name} must be an integer")
    return value


def _range(value: object, name: str, low: int, high: int) -> int:
    value = _integer(value, name)
    if not low <= value <= high:
        raise ValueError(f"{name} outside [{low}, {high}]")
    return value


def _codepoint(value: object, name: str) -> int:
    value = _range(value, name, 1, 0xFFFF)
    if 0xD800 <= value <= 0xDFFF:
        raise ValueError(f"{name} is a surrogate")
    return value


@dataclass(frozen=True)
class GeneratedLigature:
    left: int
    right: int
    result_codepoint: int
    tail: int = 0

    def __post_init__(self) -> None:
        object.__setattr__(self, "left", _codepoint(self.left, "left"))
        object.__setattr__(self, "right", _codepoint(self.right, "right"))
        object.__setattr__(self, "result_codepoint", _codepoint(self.result_codepoint, "result_codepoint"))
        object.__setattr__(self, "tail", _range(self.tail, "tail", 0, 0xFFFF))


@dataclass(frozen=True)
class GeneratedKerning:
    left: int
    right: int
    amount: int
    tail: int = 0

    def __post_init__(self) -> None:
        object.__setattr__(self, "left", _codepoint(self.left, "left"))
        object.__setattr__(self, "right", _codepoint(self.right, "right"))
        object.__setattr__(self, "amount", _range(self.amount, "amount", -0x8000, 0x7FFF))
        object.__setattr__(self, "tail", _range(self.tail, "tail", 0, 0xFFFF))


@dataclass(frozen=True)
class GeneratedFont:
    glyphs: tuple[GeneratedGlyph, ...]
    ligatures: tuple[GeneratedLigature, ...]
    kernings: tuple[GeneratedKerning, ...]
    atlas_width: int
    atlas_height: int
    line_height: int | None = None
    baseline: int | None = None
    uv_scale: float | None = None

    def __post_init__(self) -> None:
        glyphs = tuple(self.glyphs)
        ligatures = tuple(self.ligatures)
        kernings = tuple(self.kernings)
        if any(not isinstance(glyph, GeneratedGlyph) for glyph in glyphs):
            raise ValueError("glyphs must contain GeneratedGlyph values")
        if any(not isinstance(ligature, GeneratedLigature) for ligature in ligatures):
            raise ValueError("ligatures must contain GeneratedLigature values")
        if any(not isinstance(kerning, GeneratedKerning) for kerning in kernings):
            raise ValueError("kernings must contain GeneratedKerning values")
        for records, name in ((glyphs, "glyphs"), (ligatures, "ligatures"), (kernings, "kernings")):
            if len(records) > 0xFFFF:
                raise ValueError(f"too many {name}")
        object.__setattr__(self, "glyphs", glyphs)
        object.__setattr__(self, "ligatures", ligatures)
        object.__setattr__(self, "kernings", kernings)
        object.__setattr__(self, "atlas_width", _range(self.atlas_width, "atlas_width", 1, 0xFFFF))
        object.__setattr__(self, "atlas_height", _range(self.atlas_height, "atlas_height", 1, 0xFFFF))
        if self.atlas_width != self.atlas_height:
            raise ValueError("generated atlas dimensions must be square")
        if (self.line_height is None) != (self.baseline is None):
            raise ValueError("generated line height and baseline must be provided together")
        if self.line_height is not None:
            object.__setattr__(
                self, "line_height", _range(self.line_height, "line_height", 1, 0x7FFF)
            )
            object.__setattr__(
                self, "baseline", _range(self.baseline, "baseline", -0x8000, 0x7FFF)
            )
        if self.uv_scale is not None:
            if isinstance(self.uv_scale, bool) or not isinstance(self.uv_scale, (int, float)):
                raise ValueError("uv_scale must be numeric")
            uv_scale = float(self.uv_scale)
            if not math.isfinite(uv_scale) or uv_scale <= 0.0:
                raise ValueError("uv_scale must be positive and finite")
            object.__setattr__(self, "uv_scale", uv_scale)

    @property
    def atlas_size(self) -> int:
        return self.atlas_width


class FormatProfile(Protocol):
    name: str

    def detect(self, template_bytes: bytes) -> bool: ...

    def parse_template(self, template_bytes: bytes) -> Any: ...

    def build_font(self, template: Any, generated: GeneratedFont) -> bytes: ...

    def validate_font(self, font_bytes: bytes, atlas_width: int, atlas_height: int) -> None: ...
