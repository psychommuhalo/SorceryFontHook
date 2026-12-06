"""Build the deterministic fallback font for Sorcery! puzzle symbols."""

from __future__ import annotations

import argparse
from pathlib import Path

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen


def _empty_glyph():
    return TTGlyphPen(None).glyph()


def _right_tack_glyph():
    pen = TTGlyphPen(None)
    pen.moveTo((180, 100))
    pen.lineTo((260, 100))
    pen.lineTo((260, 900))
    pen.lineTo((180, 900))
    pen.closePath()
    pen.moveTo((180, 460))
    pen.lineTo((820, 460))
    pen.lineTo((820, 540))
    pen.lineTo((180, 540))
    pen.closePath()
    return pen.glyph()


def build_symbol_font(output_path: Path) -> None:
    output = Path(output_path)
    output.parent.mkdir(parents=True, exist_ok=True)
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder([".notdef", "uni22A2"])
    builder.setupCharacterMap({0x22A2: "uni22A2"})
    builder.setupGlyf({".notdef": _empty_glyph(), "uni22A2": _right_tack_glyph()})
    builder.setupHorizontalMetrics({".notdef": (1000, 0), "uni22A2": (1000, 0)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupOS2(
        sTypoAscender=800,
        sTypoDescender=-200,
        sTypoLineGap=0,
        usWinAscent=900,
        usWinDescent=200,
    )
    builder.setupNameTable(
        {
            "familyName": "Sorcery Fallback Symbols",
            "styleName": "Regular",
            "uniqueFontIdentifier": "SorceryFallbackSymbols-Regular",
            "fullName": "Sorcery Fallback Symbols Regular",
            "psName": "SorceryFallbackSymbols-Regular",
            "version": "Version 1.000",
        }
    )
    builder.setupPost()
    builder.setupMaxp()
    builder.font.recalcTimestamp = False
    builder.font["head"].created = 2082844800
    builder.font["head"].modified = 2082844800
    builder.save(output)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Build the Sorcery! U+22A2 fallback TTF"
    )
    parser.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()
    build_symbol_font(options.output)
    print(f"wrote symbol fallback font to {options.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
