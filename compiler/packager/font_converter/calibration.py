"""Align vector glyphs to the original font metrics."""

from pathlib import Path
from statistics import median

from fontTools.ttLib import TTFont
from PIL import ImageFont

from .model import Calibration, TemplateFont
from .source_font import glyph_bounds, source_cmap, source_line_metrics


REFERENCE_TEXT = (
    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
    ".,:;!?()[]'\"-+/"
)
REFERENCE_CODEPOINTS = tuple(map(ord, REFERENCE_TEXT))
_CATEGORIES = tuple(frozenset(map(ord, group)) for group in (
    "0123456789", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz",
))
_CJK_REFERENCES = tuple(map(ord, "国田目中永明林相城语冠能量发现身时清风海命运"))


def calibrate(
    template: TemplateFont, source: Path, override_size: int | None, *, oblique: bool,
) -> Calibration:
    with TTFont(source, lazy=True) as font:
        cmap = source_cmap(font)
        glyph_set = font.getGlyphSet()
        upem = font["head"].unitsPerEm
        ascender, descender = source_line_metrics(font)
        if override_size is None:
            capitals = [metric.box_px for cp, metric in template.references.items() if cp in _CATEGORIES[1]]
            cjk = [glyph_bounds(glyph_set, cmap[cp]) for cp in _CJK_REFERENCES if cp in cmap]
            cjk = [box for box in cjk if box is not None and box.height > 0]
            if len(capitals) >= 8 and len(cjk) >= 8:
                height = median(box.height for box in capitals)
                source_height = median(box.height for box in cjk)
                optical_scale = 1.05 * (1.04 if oblique else 1.0)
                size = max(1, int(height * optical_scale * upem / source_height + 0.5))
                target_center = median((box.top + box.bottom) / 2 for box in capitals)
                source_center = median((box.top + box.bottom) / 2 for box in cjk)
                return Calibration(size, target_center + source_center * size / upem)

        ratios = {}
        advances = font["hmtx"].metrics
        for cp in REFERENCE_CODEPOINTS:
            target = template.references.get(cp)
            glyph = cmap.get(cp)
            if target is None or target.advance_px <= 0 or glyph is None or advances[glyph][0] <= 0:
                continue
            bounds = glyph_bounds(glyph_set, glyph)
            if bounds is not None and bounds.height > 0:
                ratios[cp] = (target.advance_px / advances[glyph][0], target.box_px.height / bounds.height)

    if ratios:
        values = [ratio for pair in ratios.values() for ratio in pair]
        middle = median(values)
        limit = 2.5 * median(abs(ratio - middle) for ratio in values)
        ratios = {cp: pair for cp, pair in ratios.items() if all(abs(r - middle) <= limit for r in pair)}

    if override_size is not None:
        size = override_size
    elif len(ratios) >= 16 and sum(bool(group & ratios.keys()) for group in _CATEGORIES) >= 2:
        size = max(1, int(median(r for pair in ratios.values() for r in pair) * upem + 0.5))
    else:
        size = max(1, int(template.line_height * upem / (ascender - descender) + 0.5))
        ratios.clear()

    shifts = []
    if ratios:
        raster = ImageFont.truetype(str(source), size, layout_engine=ImageFont.Layout.BASIC)
        for cp in ratios:
            _, top, _, bottom = raster.getbbox(chr(cp), anchor="ls")
            if bottom > top:
                shifts.append(template.references[cp].box_px.top - top)
    baseline = median(shifts) if shifts else template.baseline - ascender * size / upem
    return Calibration(size, baseline)
