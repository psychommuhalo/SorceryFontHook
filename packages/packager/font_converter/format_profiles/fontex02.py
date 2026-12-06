"""Strict parser and serializer for the shipped ``fontex02`` format."""

from __future__ import annotations

import math
from collections import Counter
from dataclasses import astuple, dataclass
from struct import Struct, pack_into, unpack_from
from types import MappingProxyType
from typing import Mapping

from ..model import CalibrationTarget, PixelBox, ReferenceMetric
from .base import GeneratedFont


_HEADER = Struct("<8s HHH hh HHH f hh")
_GLYPH = Struct("<I hhhhh HHH")
_LIGATURE = Struct("<II HH")
_KERNING = Struct("<II hH")
_MAGIC = b"fontex02"
_UV_OFFSET = 24


@dataclass(frozen=True)
class _HeaderRecord:
    magic: bytes
    glyph_count: int
    ligature_count: int
    kerning_count: int
    line_height: int
    baseline: int
    padding: int
    units_per_em: int
    atlas_size: int
    uv_scale: float
    uv_bits: int
    missing_0: int
    missing_1: int

    @property
    def missing(self) -> tuple[int, int]:
        return (self.missing_0, self.missing_1)


@dataclass(frozen=True)
class _GlyphRecord:
    codepoint: int
    x_advance: int
    offset_x: int
    offset_y: int
    box_right: int
    box_bottom: int
    texture_x: int
    texture_y: int
    tail: int


@dataclass(frozen=True)
class _LigatureRecord:
    left: int
    right: int
    result: int
    tail: int


@dataclass(frozen=True)
class _KerningRecord:
    left: int
    right: int
    amount: int
    tail: int


@dataclass(frozen=True)
class _TemplateModel:
    header: _HeaderRecord
    glyphs: tuple[_GlyphRecord, ...]
    ligatures: tuple[_LigatureRecord, ...]
    kernings: tuple[_KerningRecord, ...]
    codepoint_to_index: Mapping[int, int]
    index_to_codepoint: Mapping[int, int]
    regular_tail: int
    _raw_header: bytes

    def calibration_target(self) -> CalibrationTarget:
        scale = self.header.uv_scale
        references = {
            glyph.codepoint: ReferenceMetric(
                advance_px=glyph.x_advance * scale,
                box_px=PixelBox(
                    glyph.offset_x * scale,
                    glyph.offset_y * scale,
                    glyph.box_right * scale,
                    glyph.box_bottom * scale,
                ),
            )
            for glyph in self.glyphs
            if glyph.codepoint <= 0xFFFF
            and not 0xD800 <= glyph.codepoint <= 0xDFFF
            and glyph.box_right > glyph.offset_x
            and glyph.box_bottom > glyph.offset_y
        }
        return CalibrationTarget(
            line_height=self.header.line_height,
            baseline=self.header.baseline,
            padding=self.header.padding,
            uv_scale=scale,
            uv_bits=self.header.uv_bits,
            units_per_em=self.header.units_per_em,
            atlas_size=self.header.atlas_size,
            regular_tail=self.regular_tail,
            references=references,
        )


def _valid_template_codepoint(codepoint: int) -> bool:
    return 1 <= codepoint <= 0x10FFFF and not 0xD800 <= codepoint <= 0xDFFF


def _runtime_extent(logical_extent: int) -> int:
    return (logical_extent + 63) // 64


def _validate_glyph(glyph: _GlyphRecord, atlas_width: int | None, atlas_height: int | None) -> None:
    if not _valid_template_codepoint(glyph.codepoint):
        raise ValueError(f"invalid glyph codepoint U+{glyph.codepoint:08X}")
    width = glyph.box_right - glyph.offset_x
    height = glyph.box_bottom - glyph.offset_y
    if width < 0 or height < 0:
        raise ValueError(f"negative glyph rectangle for U+{glyph.codepoint:04X}")
    runtime_width = _runtime_extent(width)
    runtime_height = _runtime_extent(height)
    if atlas_width is not None and (
        glyph.texture_x + runtime_width > atlas_width or glyph.texture_y + runtime_height > atlas_height
    ):
        raise ValueError(f"glyph U+{glyph.codepoint:04X} rectangle outside atlas")


def _validate_relationships(
    glyph_codepoints: set[int],
    ligatures: tuple[_LigatureRecord, ...],
    kernings: tuple[_KerningRecord, ...],
) -> None:
    ligature_pairs: set[tuple[int, int]] = set()
    for ligature in ligatures:
        pair = (ligature.left, ligature.right)
        if pair in ligature_pairs:
            raise ValueError("duplicate ligature relationship pair")
        ligature_pairs.add(pair)
        if ligature.left not in glyph_codepoints or ligature.right not in glyph_codepoints:
            raise ValueError("ligature relationship references missing input codepoint")
        if ligature.result not in glyph_codepoints:
            raise ValueError("ligature relationship references missing result codepoint")

    kerning_pairs: set[tuple[int, int]] = set()
    for kerning in kernings:
        pair = (kerning.left, kerning.right)
        if pair in kerning_pairs:
            raise ValueError("duplicate kerning relationship pair")
        kerning_pairs.add(pair)
        if kerning.left not in glyph_codepoints or kerning.right not in glyph_codepoints:
            raise ValueError("kerning relationship references missing codepoint")


def _parse(font_bytes: bytes, atlas_dimensions: tuple[int, int] | None) -> _TemplateModel:
    if not isinstance(font_bytes, bytes):
        raise ValueError("font bytes must be bytes")
    if len(font_bytes) < _HEADER.size:
        raise ValueError("truncated header")

    unpacked = _HEADER.unpack_from(font_bytes)
    magic, glyph_count, ligature_count, kerning_count = unpacked[:4]
    if magic != _MAGIC:
        raise ValueError("bad fontex02 magic")
    expected_length = (
        _HEADER.size
        + glyph_count * _GLYPH.size
        + ligature_count * _LIGATURE.size
        + kerning_count * _KERNING.size
    )
    if len(font_bytes) != expected_length:
        raise ValueError("font length does not match record counts")
    if glyph_count == 0:
        raise ValueError("glyph count must be positive")

    line_height, baseline, padding, units_per_em, atlas_size, uv_scale, missing_0, missing_1 = unpacked[4:]
    if line_height <= 0:
        raise ValueError("line height must be positive")
    if units_per_em == 0:
        raise ValueError("units per em must be positive")
    if atlas_size == 0:
        raise ValueError("atlas size must be positive")
    if not math.isfinite(uv_scale) or uv_scale <= 0:
        raise ValueError("UV scale must be positive and finite")
    uv_bits = unpack_from("<I", font_bytes, _UV_OFFSET)[0]

    if atlas_dimensions is None:
        atlas_width = atlas_height = None
    else:
        atlas_width, atlas_height = atlas_dimensions
        if atlas_width <= 0 or atlas_height <= 0 or atlas_width != atlas_height:
            raise ValueError("atlas dimensions must be square")
        if atlas_width != atlas_size:
            raise ValueError("atlas size disagrees with font header")

    glyphs = tuple(
        _GlyphRecord(*_GLYPH.unpack_from(font_bytes, _HEADER.size + index * _GLYPH.size))
        for index in range(glyph_count)
    )
    codepoint_to_index: dict[int, int] = {}
    for index, glyph in enumerate(glyphs):
        _validate_glyph(glyph, atlas_width, atlas_height)
        if glyph.codepoint in codepoint_to_index:
            raise ValueError(f"duplicate glyph codepoint U+{glyph.codepoint:04X}")
        codepoint_to_index[glyph.codepoint] = index

    ligature_offset = _HEADER.size + glyph_count * _GLYPH.size
    ligatures = tuple(
        _LigatureRecord(*_LIGATURE.unpack_from(font_bytes, ligature_offset + index * _LIGATURE.size))
        for index in range(ligature_count)
    )
    kerning_offset = ligature_offset + ligature_count * _LIGATURE.size
    kernings = tuple(
        _KerningRecord(*_KERNING.unpack_from(font_bytes, kerning_offset + index * _KERNING.size))
        for index in range(kerning_count)
    )
    glyph_codepoints = set(codepoint_to_index)
    _validate_relationships(glyph_codepoints, ligatures, kernings)

    ligature_results = {ligature.result for ligature in ligatures}
    ordinary_tails = Counter(glyph.tail for glyph in glyphs if glyph.codepoint not in ligature_results)
    if not ordinary_tails:
        raise ValueError("font has no ordinary glyphs for regular tail")
    highest_frequency = max(ordinary_tails.values())
    regular_tail = min(tail for tail, frequency in ordinary_tails.items() if frequency == highest_frequency)
    header = _HeaderRecord(
        magic=magic,
        glyph_count=glyph_count,
        ligature_count=ligature_count,
        kerning_count=kerning_count,
        line_height=line_height,
        baseline=baseline,
        padding=padding,
        units_per_em=units_per_em,
        atlas_size=atlas_size,
        uv_scale=uv_scale,
        uv_bits=uv_bits,
        missing_0=missing_0,
        missing_1=missing_1,
    )
    return _TemplateModel(
        header=header,
        glyphs=glyphs,
        ligatures=ligatures,
        kernings=kernings,
        codepoint_to_index=MappingProxyType(codepoint_to_index),
        index_to_codepoint=MappingProxyType({index: glyph.codepoint for index, glyph in enumerate(glyphs)}),
        regular_tail=regular_tail,
        _raw_header=font_bytes[:_HEADER.size],
    )


class Fontex02Profile:
    name = "fontex02"

    def detect(self, template_bytes: bytes) -> bool:
        return isinstance(template_bytes, bytes) and template_bytes[:8] == _MAGIC

    def parse_template(self, template_bytes: bytes) -> _TemplateModel:
        return _parse(template_bytes, None)

    def build_font(self, template: _TemplateModel, generated: GeneratedFont) -> bytes:
        if not isinstance(template, _TemplateModel):
            raise ValueError("template must be a parsed fontex02 model")
        if not isinstance(generated, GeneratedFont):
            raise ValueError("generated must be GeneratedFont")
        if not generated.glyphs:
            raise ValueError("glyph count must be positive")
        if generated.atlas_width != generated.atlas_height:
            raise ValueError("generated atlas dimensions must be square")

        glyphs = tuple(
            _GlyphRecord(
                glyph.codepoint,
                glyph.x_advance,
                glyph.offset_x,
                glyph.offset_y,
                glyph.box_right,
                glyph.box_bottom,
                glyph.texture_x,
                glyph.texture_y,
                glyph.tail,
            )
            for glyph in generated.glyphs
        )
        glyph_codepoints: set[int] = set()
        for glyph in glyphs:
            _validate_glyph(glyph, generated.atlas_width, generated.atlas_height)
            if glyph.codepoint in glyph_codepoints:
                raise ValueError(f"duplicate glyph codepoint U+{glyph.codepoint:04X}")
            glyph_codepoints.add(glyph.codepoint)

        ligatures = tuple(
            _LigatureRecord(record.left, record.right, record.result_codepoint, record.tail)
            for record in generated.ligatures
        )
        kernings = tuple(
            _KerningRecord(record.left, record.right, record.amount, record.tail)
            for record in generated.kernings
        )
        _validate_relationships(glyph_codepoints, ligatures, kernings)

        header = bytearray(template._raw_header)
        pack_into("<HHH", header, 8, len(glyphs), len(ligatures), len(kernings))
        if generated.line_height is not None:
            pack_into("<hh", header, 14, generated.line_height, generated.baseline)
        pack_into("<H", header, 22, generated.atlas_width)
        if generated.uv_scale is not None:
            pack_into("<f", header, _UV_OFFSET, generated.uv_scale)
        output = b"".join(
            (
                bytes(header),
                *(_GLYPH.pack(*astuple(record)) for record in glyphs),
                *(_LIGATURE.pack(*astuple(record)) for record in ligatures),
                *(_KERNING.pack(*astuple(record)) for record in kernings),
            )
        )
        _parse(output, (generated.atlas_width, generated.atlas_height))
        return output

    def validate_font(self, font_bytes: bytes, atlas_width: int, atlas_height: int) -> None:
        for value, name in ((atlas_width, "atlas_width"), (atlas_height, "atlas_height")):
            if isinstance(value, bool) or not isinstance(value, int) or not 1 <= value <= 0xFFFF:
                raise ValueError(f"{name} outside [1, 65535]")
        _parse(font_bytes, (atlas_width, atlas_height))
