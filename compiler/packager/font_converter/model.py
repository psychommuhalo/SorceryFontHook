"""The original font metrics needed for vector calibration."""

import math
from dataclasses import dataclass
from struct import Struct


_HEADER = Struct("<8sHHHhhHHHfhh")
_GLYPH = Struct("<IhhhhhHHH")
_RELATIONSHIP_SIZE = 12


@dataclass(frozen=True)
class PixelBox:
    left: float
    top: float
    right: float
    bottom: float

    @property
    def height(self) -> float:
        return self.bottom - self.top


@dataclass(frozen=True)
class ReferenceMetric:
    advance_px: float
    box_px: PixelBox


@dataclass(frozen=True)
class TemplateFont:
    line_height: float
    baseline: float
    codepoint_to_index: dict[int, int]
    references: dict[int, ReferenceMetric]


@dataclass(frozen=True)
class Calibration:
    pixel_size: int
    baseline_shift_px: float


def read_template_font(data: bytes) -> TemplateFont:
    if len(data) < _HEADER.size:
        raise ValueError("truncated fontex02 header")
    magic, count, ligatures, kernings, line_height, baseline, _, _, _, scale, _, _ = (
        _HEADER.unpack_from(data)
    )
    glyph_end = _HEADER.size + count * _GLYPH.size
    if magic != b"fontex02" or len(data) != glyph_end + (ligatures + kernings) * _RELATIONSHIP_SIZE:
        raise ValueError("invalid fontex02 header or record counts")
    if count == 0 or line_height <= 0 or not math.isfinite(scale) or scale <= 0:
        raise ValueError("invalid fontex02 font metrics")

    codepoint_to_index = {}
    references = {}
    for index, (cp, advance, left, top, right, bottom, _, _, _) in enumerate(
        _GLYPH.iter_unpack(data[_HEADER.size:glyph_end])
    ):
        if cp in codepoint_to_index or not 0 < cp <= 0x10FFFF or 0xD800 <= cp <= 0xDFFF:
            raise ValueError(f"invalid or duplicate fontex02 codepoint U+{cp:04X}")
        codepoint_to_index[cp] = index
        if right > left and bottom > top:
            references[cp] = ReferenceMetric(
                advance * scale, PixelBox(left * scale, top * scale, right * scale, bottom * scale),
            )
    return TemplateFont(line_height * scale, baseline * scale, codepoint_to_index, references)
