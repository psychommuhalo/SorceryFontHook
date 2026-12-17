"""Build the manager body font from the full KingHwaOldSong-GB."""

import argparse
from pathlib import Path

from fontTools import subset
from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont


TOOLS = Path(__file__).resolve().parents[1] / "settings-app"


def manager_characters() -> set[int]:
    characters = set(range(0x20, 0x7F)) | {0xA0, 0x3000}
    for suffix in ("*.cpp", "*.h", "*.rc"):
        for file in TOOLS.glob(suffix):
            characters.update(ord(char) for char in file.read_text(encoding="utf-8-sig") if not char.isascii())
    return characters


def complete_subset(font: TTFont, requested: set[int]) -> None:
    missing = sorted(requested - font.getBestCmap().keys())
    if not missing:
        return
    with TTFont(TOOLS.parent / 'config/font-shared/京華老宋体GB.ttf') as full:
        donor = full.getGlyphSet()
        for point in missing:
            name = f'uni{point:04X}'
            pen = TTGlyphPen(None)
            if original := full.getBestCmap().get(point):
                outline = DecomposingRecordingPen(donor)
                donor[original].draw(outline)
                outline.replay(pen)
                metrics = full['hmtx'][original]
            elif point in (0x27E6, 0x27E7):
                # Add the inner upright to the family's square bracket for ⟦ and ⟧.
                bracket = font.getBestCmap()[ord('[' if point == 0x27E6 else ']')]
                glyph = font['glyf'][bracket]
                glyph.draw(pen, font['glyf'])
                width = glyph.xMax - glyph.xMin
                x = glyph.xMin + width // 2
                stroke = max(1, width // 8)
                pen.moveTo((x, glyph.yMin))
                pen.lineTo((x, glyph.yMax))
                pen.lineTo((x + stroke, glyph.yMax))
                pen.lineTo((x + stroke, glyph.yMin))
                pen.closePath()
                metrics = font['hmtx'][bracket]
            else:
                raise ValueError(f'Missing manager glyph U+{point:04X}')
            font['glyf'][name] = pen.glyph()
            font['hmtx'][name] = metrics
            for table in font['cmap'].tables:
                if table.isUnicode() and (point <= 0xFFFF or table.format == 12):
                    table.cmap[point] = name
        font.setGlyphOrder(font['glyf'].glyphOrder)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Path to the full original body font")
    parser.add_argument("--output", type=Path, default=TOOLS / "manager_assets" / "sfh_ui_body.ttf")
    args = parser.parse_args()
    options = subset.Options()
    options.recalc_timestamp = False
    options.name_IDs = ["*"]
    options.name_languages = ["*"]
    options.layout_features = ["kern", "liga", "ccmp", "locl"]
    options.drop_tables += ["vhea", "vmtx"]
    with TTFont(args.source, recalcTimestamp=False) as font:
        if font["name"].getDebugName(1) != "KingHwaOldSong-GB" or len(font.getBestCmap()) < 1000:
            parser.error("source must be the full KingHwaOldSong-GB font")
        worker = subset.Subsetter(options=options)
        requested = manager_characters()
        worker.populate(unicodes=sorted(requested | {0xFFFD}))
        worker.subset(font)
        complete_subset(font, requested)
        font.save(args.output)
    with TTFont(args.output) as font:
        missing = sorted(requested - font.getBestCmap().keys())
    if missing:
        parser.error("output is missing " + ", ".join(f"U+{point:04X}" for point in missing))
    print(f"{args.output}: {len(requested)} manager code points, 0 missing")


if __name__ == "__main__":
    main()
