"""FontTools access to source glyphs and metrics."""

from pathlib import Path

from fontTools.pens.boundsPen import BoundsPen
from fontTools.ttLib import TTFont

from .model import PixelBox


def source_cmap(font: TTFont) -> dict[int, str]:
    cmap = font.getBestCmap()
    if cmap is None:
        raise ValueError("source font has no Unicode cmap")
    return {codepoint: glyph for codepoint, glyph in cmap.items() if font.getGlyphID(glyph)}


def read_font_codepoints(path: Path) -> set[int]:
    with TTFont(path, lazy=True) as font:
        return set(source_cmap(font))


def glyph_bounds(glyph_set, glyph_name: str) -> PixelBox | None:
    pen = BoundsPen(glyph_set)
    glyph_set[glyph_name].draw(pen)
    return PixelBox(*pen.bounds) if pen.bounds is not None else None


def source_line_metrics(font: TTFont) -> tuple[int, int]:
    os2 = font["OS/2"]
    if os2.fsSelection & (1 << 7) and os2.sTypoAscender > 0 >= os2.sTypoDescender:
        return os2.sTypoAscender, os2.sTypoDescender
    hhea = font["hhea"]
    return hhea.ascent, hhea.descent
