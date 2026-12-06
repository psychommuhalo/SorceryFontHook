"""Deterministic generated-metric preview rendering."""

from __future__ import annotations

import io
import math
from collections.abc import Iterable

from PIL import Image, ImageDraw, ImageFont

from .format_profiles.base import GeneratedKerning
from .model import GeneratedGlyph, round_away


PREVIEW_LABEL = "preview - not in-game evidence"
_PADDING = 8
_GAP = 8


def build_preview(
    text: str,
    glyphs: Iterable[GeneratedGlyph],
    kernings: Iterable[GeneratedKerning],
    uv_scale: float,
) -> bytes:
    """Render text with generated advances/kerning using a two-pass ink bound."""

    if not isinstance(text, str) or not text:
        raise ValueError("preview text must be non-empty")
    if isinstance(uv_scale, bool) or not isinstance(uv_scale, (int, float)):
        raise ValueError("preview UV scale must be numeric")
    uv_scale = float(uv_scale)
    if not math.isfinite(uv_scale) or uv_scale <= 0:
        raise ValueError("preview UV scale must be positive and finite")
    glyph_map = {}
    for glyph in glyphs:
        if not isinstance(glyph, GeneratedGlyph):
            raise ValueError("preview glyphs must contain GeneratedGlyph values")
        if glyph.codepoint in glyph_map:
            raise ValueError(f"duplicate preview glyph U+{glyph.codepoint:04X}")
        glyph_map[glyph.codepoint] = glyph
    kerning_map = {}
    for kerning in kernings:
        if not isinstance(kerning, GeneratedKerning):
            raise ValueError("preview kernings must contain GeneratedKerning values")
        kerning_map[(kerning.left, kerning.right)] = kerning.amount

    codepoints = tuple(ord(character) for character in text if character not in "\t\r\n")
    missing = tuple(codepoint for codepoint in codepoints if codepoint not in glyph_map)
    if missing:
        formatted = ", ".join(f"U+{codepoint:04X}" for codepoint in dict.fromkeys(missing))
        raise ValueError(f"preview codepoints are absent from generated glyphs: {formatted}")

    placements = []
    pen = 0
    previous = None
    for codepoint in codepoints:
        if previous is not None:
            pen += kerning_map.get((previous, codepoint), 0)
        glyph = glyph_map[codepoint]
        left = round_away((pen + glyph.offset_x) * uv_scale)
        top = round_away(glyph.offset_y * uv_scale)
        placements.append((glyph, left, top))
        pen += glyph.x_advance
        previous = codepoint

    ink = tuple(
        (left, top, left + glyph.mask_width, top + glyph.mask_height)
        for glyph, left, top in placements
        if glyph.mask_width and glyph.mask_height
    )
    final_x = round_away(pen * uv_scale)
    min_x = min((0, final_x, *(box[0] for box in ink)))
    max_x = max((1, final_x, *(box[2] for box in ink)))
    min_y = min((0, *(box[1] for box in ink)))
    max_y = max((1, *(box[3] for box in ink)))

    label_font = ImageFont.load_default(size=14)
    label_box = label_font.getbbox(PREVIEW_LABEL)
    label_width = label_box[2] - label_box[0]
    label_height = label_box[3] - label_box[1]
    content_width = max_x - min_x
    content_height = max_y - min_y
    width = max(label_width, content_width) + _PADDING * 2
    height = _PADDING + label_height + _GAP + content_height + _PADDING
    image = Image.new("L", (width, height), 0)
    draw = ImageDraw.Draw(image)
    draw.text((_PADDING - label_box[0], _PADDING - label_box[1]), PREVIEW_LABEL, fill=255, font=label_font)
    origin_x = _PADDING - min_x
    origin_y = _PADDING + label_height + _GAP - min_y
    for glyph, left, top in placements:
        if not glyph.mask_width:
            continue
        mask = Image.frombytes("L", (glyph.mask_width, glyph.mask_height), glyph.mask_bytes)
        image.paste(mask, (origin_x + left, origin_y + top))

    output = io.BytesIO()
    image.save(output, format="PNG", optimize=False, compress_level=9)
    return output.getvalue()


__all__ = ("PREVIEW_LABEL", "build_preview")
