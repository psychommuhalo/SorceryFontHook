"""Strict fontTools-backed source font metrics."""

from __future__ import annotations

import math
from pathlib import Path
from typing import Iterable

from fontTools.pens.boundsPen import BoundsPen
from fontTools.ttLib import TTFont, TTLibError
from PIL import Image, ImageFont

from .model import PixelBox, SourceGlyphMetric


_REQUIRED_TABLES = {"head", "hhea", "OS/2", "hmtx", "maxp", "cmap"}
_VARIABLE_TABLES = {"fvar", "avar", "cvar", "gvar", "HVAR", "MVAR", "VVAR", "VARC"}


def read_font_codepoints(path: Path) -> frozenset[int]:
    try:
        with TTFont(path, lazy=True, checkChecksums=0) as font:
            cmap = font.getBestCmap()
            if cmap is None:
                raise ValueError("source font has no Unicode cmap subtable")
            return frozenset(codepoint for codepoint, glyph in cmap.items() if font.getGlyphID(glyph))
    except (OSError, TTLibError, KeyError, AttributeError) as error:
        raise ValueError(f"invalid source font: {error}") from error


def _is_unicode_cmap(table: object) -> bool:
    platform_id = table.platformID
    encoding_id = table.platEncID
    return platform_id == 0 or (platform_id == 3 and encoding_id in (1, 10))


def _merge_cmap(font: TTFont) -> dict[int, str]:
    unicode_tables = [table for table in font["cmap"].tables if _is_unicode_cmap(table)]
    if not unicode_tables:
        raise ValueError("source font has no Unicode cmap subtable")
    supported = [table for table in unicode_tables if table.format in (4, 12)]
    if not supported:
        raise ValueError("source font has only unsupported Unicode cmap formats")

    merged: dict[int, str] = {}
    for table in supported:
        for codepoint, glyph_name in table.cmap.items():
            if font.getGlyphID(glyph_name) == 0:
                continue
            previous = merged.get(codepoint)
            if previous is not None and previous != glyph_name:
                raise ValueError(f"source cmap disagrees for U+{codepoint:04X}")
            merged[codepoint] = glyph_name
    return merged


def _valid_line_metrics(ascender: object, descender: object) -> bool:
    return (
        isinstance(ascender, int)
        and isinstance(descender, int)
        and ascender > 0
        and descender <= 0
        and ascender > descender
    )


class SourceFont:
    """A validated static SFNT source with deterministic glyph lookup."""

    def __init__(
        self,
        path: Path,
        font: TTFont,
        cmap: dict[int, str],
        advances: dict[int, float],
        ascender: int,
        descender: int,
    ) -> None:
        self._path = path
        self._font = font
        self._cmap = cmap
        self._advances = advances
        self._glyph_set = font.getGlyphSet()
        self._metrics: dict[int, SourceGlyphMetric] = {}
        self._pillow_fonts: dict[int, ImageFont.FreeTypeFont] = {}
        self._units_per_em = int(font["head"].unitsPerEm)
        self._ascender = ascender
        self._descender = descender
        self._closed = False

    @classmethod
    def open(cls, path: Path) -> "SourceFont":
        path = Path(path)
        font = None
        try:
            font = TTFont(path, lazy=True, checkChecksums=0)
            tables = set(font.keys())
            missing = sorted(_REQUIRED_TABLES - tables)
            if missing:
                raise ValueError(f"source font is missing required table: {missing[0]}")
            variable = sorted(_VARIABLE_TABLES & tables)
            if variable:
                raise ValueError(f"variable source fonts are unsupported: {variable[0]}")
            if "CFF2" in tables:
                raise ValueError("CFF2 source fonts are unsupported")

            has_glyf = "glyf" in tables
            has_loca = "loca" in tables
            has_cff = "CFF " in tables
            if has_glyf != has_loca:
                raise ValueError("source font has incomplete TrueType outline tables")
            if has_cff and has_glyf:
                raise ValueError("source font has mixed outline tables")
            if not has_cff and not has_glyf:
                raise ValueError("source font has no supported outline tables")

            units_per_em = font["head"].unitsPerEm
            if not isinstance(units_per_em, int) or not 16 <= units_per_em <= 16384:
                raise ValueError("source font has invalid unitsPerEm")

            hhea = font["hhea"]
            os2 = font["OS/2"]
            use_typo_metrics = bool(os2.fsSelection & (1 << 7))
            if use_typo_metrics and _valid_line_metrics(os2.sTypoAscender, os2.sTypoDescender):
                ascender = int(os2.sTypoAscender)
                descender = int(os2.sTypoDescender)
            elif _valid_line_metrics(hhea.ascent, hhea.descent):
                ascender = int(hhea.ascent)
                descender = int(hhea.descent)
            else:
                raise ValueError("source font has no valid line metrics")

            cmap = _merge_cmap(font)
            hmtx = font["hmtx"].metrics
            advances = {}
            for codepoint, glyph_name in cmap.items():
                try:
                    advance = hmtx[glyph_name][0]
                except (KeyError, TypeError) as error:
                    raise ValueError(
                        f"source hmtx is missing U+{codepoint:04X} glyph {glyph_name!r}"
                    ) from error
                if (
                    isinstance(advance, bool)
                    or not isinstance(advance, (int, float))
                    or not math.isfinite(advance)
                    or advance < 0
                ):
                    raise ValueError(
                        f"source hmtx has invalid advance for U+{codepoint:04X}"
                    )
                advances[codepoint] = advance
            return cls(
                path.resolve(), font, cmap, advances, ascender, descender
            )
        except ValueError:
            if font is not None:
                font.close()
            raise
        except (OSError, TTLibError, KeyError, AttributeError) as error:
            if font is not None:
                font.close()
            raise ValueError(f"invalid source font: {error}") from error

    def __enter__(self) -> "SourceFont":
        self._require_open()
        return self

    def __exit__(self, exception_type, exception, traceback) -> None:
        self.close()

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        self._pillow_fonts.clear()
        self._font.close()

    def _require_open(self) -> None:
        if self._closed:
            raise RuntimeError("source font is closed")

    @property
    def units_per_em(self) -> int:
        return self._units_per_em

    @property
    def ascender(self) -> int:
        return self._ascender

    @property
    def descender(self) -> int:
        return self._descender

    @property
    def layout_font(self) -> TTFont:
        """Return the validated live TTFont for internal layout extraction."""

        self._require_open()
        return self._font

    def has_codepoint(self, codepoint: int) -> bool:
        self._require_open()
        return codepoint in self._cmap

    def advance_units(self, codepoint: int) -> float:
        self._require_open()
        try:
            return self._advances[codepoint]
        except KeyError as error:
            raise ValueError(f"font is missing codepoints: U+{codepoint:04X}") from error

    def require_codepoints(self, codepoints: Iterable[int]) -> None:
        self._require_open()
        missing = dict.fromkeys(codepoint for codepoint in codepoints if codepoint not in self._cmap)
        if missing:
            formatted = ", ".join(f"U+{codepoint:04X}" for codepoint in missing)
            raise ValueError(f"font is missing codepoints: {formatted}")

    def glyph_name(self, codepoint: int) -> str:
        self._require_open()
        try:
            return self._cmap[codepoint]
        except KeyError as error:
            raise ValueError(f"font is missing codepoints: U+{codepoint:04X}") from error

    def glyph_metric(self, codepoint: int) -> SourceGlyphMetric:
        cached = self._metrics.get(codepoint)
        if cached is not None:
            return cached
        glyph_name = self.glyph_name(codepoint)
        try:
            pen = BoundsPen(self._glyph_set)
            self._glyph_set[glyph_name].draw(pen)
        except (KeyError, TypeError, ValueError) as error:
            raise ValueError(f"invalid source glyph U+{codepoint:04X}: {error}") from error
        bounds = None if pen.bounds is None else PixelBox(*pen.bounds)
        metric = SourceGlyphMetric(
            codepoint, glyph_name, self.advance_units(codepoint), bounds
        )
        self._metrics[codepoint] = metric
        return metric

    def render_bounds(self, codepoint: int, pixel_size: int) -> PixelBox:
        self.glyph_name(codepoint)
        font = self._pillow_font(pixel_size)
        return PixelBox(*font.getbbox(chr(codepoint), anchor="ls"))

    def render_mask(
        self, codepoint: int, pixel_size: int
    ) -> tuple[int, int, int, int, bytes]:
        self.glyph_name(codepoint)
        font = self._pillow_font(pixel_size)
        mask, offset = font.getmask2(chr(codepoint), mode="L", anchor="ls")
        width, height = mask.size
        if width == 0 or height == 0:
            return 0, 0, 0, 0, b""
        ink_box = mask.getbbox()
        if ink_box is None:
            return 0, 0, 0, 0, b""
        mask_bytes = bytes(mask)
        if ink_box == (0, 0, width, height):
            return offset[0], offset[1], width, height, mask_bytes
        image = Image.frombytes("L", (width, height), mask_bytes)
        cropped = image.crop(ink_box)
        return (
            offset[0] + ink_box[0],
            offset[1] + ink_box[1],
            cropped.width,
            cropped.height,
            cropped.tobytes(),
        )

    def _pillow_font(self, pixel_size: int) -> ImageFont.FreeTypeFont:
        font = self._pillow_fonts.get(pixel_size)
        if font is None:
            font = ImageFont.truetype(
                str(self._path),
                size=pixel_size,
                layout_engine=ImageFont.Layout.BASIC,
            )
            self._pillow_fonts[pixel_size] = font
        return font
