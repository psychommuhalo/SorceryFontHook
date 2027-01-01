"""Calibrate vector fonts against Sorcery's fontex02 metrics."""

import math
from collections import namedtuple
from collections.abc import Mapping
from configparser import ConfigParser
from pathlib import Path, PureWindowsPath
from statistics import median
from string import ascii_lowercase, ascii_uppercase, digits
from struct import Struct

from fontTools.pens.boundsPen import BoundsPen
from fontTools.ttLib import TTFont

_HEADER = Struct("<8sHHHhh6xf4x")
_GLYPH = Struct("<Ihhhhh6x")
_RELATIONSHIP_SIZE = 12
REFERENCE_TEXT = digits + ascii_uppercase + ascii_lowercase + ".,:;!?()[]'\"-+/"
REFERENCE_CODEPOINTS = tuple(map(ord, REFERENCE_TEXT))
_CATEGORIES = [set(map(ord, group)) for group in (digits, ascii_uppercase, ascii_lowercase)]
_CJK_REFERENCES = tuple(map(ord, "国田目中永明林相城语冠能量发现身时清风海命运"))
_FONT_CACHE: dict[Path, tuple[tuple[int, int, int], TTFont, dict[int, str]]] = {}

ProfileConfig = namedtuple("ProfileConfig", "source_font pixel_size bold italic")


def parse_profile(profile: Mapping[str, object], name: str) -> ProfileConfig:
    raw_source = profile["source_font"]
    if not isinstance(raw_source, str) or PureWindowsPath(raw_source).anchor:
        raise ValueError(f"{name}: invalid source_font path")
    source = Path(raw_source.replace("\\", "/"))
    shared = source.parts[:3] == ("..", "..", "font-shared") and len(source.parts) == 4
    if not source.parts or (".." in source.parts and not shared):
        raise ValueError(f"{name}: invalid source_font path")
    if source.suffix.lower() not in (".ttf", ".otf") or any(ord(char) < 32 for char in raw_source):
        raise ValueError(f"{name}: invalid source font {source}")

    size = profile["size"]
    if size != "auto" and type(size) not in (str, int):
        raise ValueError(f"{name}: expected integer size or 'auto'")
    pixel_size = None if size == "auto" else int(size)
    if pixel_size is not None and not 0 < pixel_size <= 128:
        raise ValueError(f"{name}: size outside (0, 128]")
    bold = profile.get("synthetic_bold", "none")
    italic = profile.get("synthetic_oblique", "none")
    if bold not in ("none", "auto") or italic not in ("none", "auto"):
        raise ValueError(f"{name}: expected 'auto' or 'none' for synthetic styles")
    return ProfileConfig(source, pixel_size, bold == "auto", italic == "auto")


def load_profile(directory: Path, defaults: ProfileConfig | None = None) -> ProfileConfig:
    ini_path = directory / "font-converter.ini"
    profile = defaults
    if ini_path.exists() or defaults is None:
        parser = ConfigParser(interpolation=None)
        parser.read_string(ini_path.read_text("utf-8"), source=str(ini_path))
        values = dict(parser["profile"])
        if defaults is not None:
            values.setdefault("source_font", defaults.source_font.as_posix())
            values.setdefault("size", "auto" if defaults.pixel_size is None else defaults.pixel_size)
            values.setdefault("synthetic_bold", "auto" if defaults.bold else "none")
            values.setdefault("synthetic_oblique", "auto" if defaults.italic else "none")
        profile = parse_profile(values, directory.name)

    source = directory / profile.source_font
    if ".." in profile.source_font.parts or not source.is_file():
        source = directory.parent.parent / "font-shared" / source.name
    if not source.is_file():
        raise ValueError(f"{directory.name}: invalid source font {source}")
    return profile._replace(source_font=source.resolve())


class PixelBox(namedtuple("PixelBox", "left top right bottom")):
    __slots__ = ()

    @property
    def height(self) -> float:
        return self.bottom - self.top


ReferenceMetric = namedtuple("ReferenceMetric", "advance_px box_px")
TemplateFont = namedtuple("TemplateFont", "line_height baseline codepoint_to_index references")
Calibration = namedtuple("Calibration", "pixel_size baseline_shift_px")


def read_template_font(data: bytes) -> TemplateFont:
    if len(data) < _HEADER.size:
        raise ValueError("truncated fontex02 header")
    magic, count, ligatures, kernings, line_height, baseline, scale = _HEADER.unpack_from(data)
    glyph_end = _HEADER.size + count * _GLYPH.size
    if magic != b"fontex02" or len(data) != glyph_end + (ligatures + kernings) * _RELATIONSHIP_SIZE:
        raise ValueError("invalid fontex02 header or record counts")
    if count == 0 or line_height <= 0 or not math.isfinite(scale) or scale <= 0:
        raise ValueError("invalid fontex02 font metrics")

    codepoint_to_index = {}
    references = {}
    glyphs = _GLYPH.iter_unpack(data[_HEADER.size:glyph_end])
    for index, (cp, advance, left, top, right, bottom) in enumerate(glyphs):
        if cp in codepoint_to_index or not 0 < cp <= 0x10FFFF or 0xD800 <= cp <= 0xDFFF:
            raise ValueError(f"invalid or duplicate fontex02 codepoint U+{cp:04X}")
        codepoint_to_index[cp] = index
        if right > left and bottom > top:
            box = PixelBox(left * scale, top * scale, right * scale, bottom * scale)
            references[cp] = ReferenceMetric(advance * scale, box)
    return TemplateFont(line_height * scale, baseline * scale, codepoint_to_index, references)


def _source_font(path: Path) -> tuple[TTFont, dict[int, str]]:
    path = Path(path).resolve()
    stat = path.stat()
    version = stat.st_ino, stat.st_size, stat.st_mtime_ns
    cached = _FONT_CACHE.get(path)
    if cached is None or cached[0] != version:
        # Keep a read-only snapshot so the source can be replaced on Windows.
        font = TTFont(path, lazy=False)
        cached = version, font, source_cmap(font)
        _FONT_CACHE[path] = cached
    return cached[1], cached[2]


def source_cmap(font: TTFont) -> dict[int, str]:
    cmap = font.getBestCmap()
    if cmap is None:
        raise ValueError("source font has no Unicode cmap")
    return {cp: glyph for cp, glyph in cmap.items() if font.getGlyphID(glyph)}


def read_font_codepoints(path: Path) -> set[int]:
    _, cmap = _source_font(path)
    return set(cmap)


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


def calibrate(
    template: TemplateFont, source: Path, override_size: int | None, *, oblique: bool,
) -> Calibration:
    font, cmap = _source_font(source)
    glyph_set = font.getGlyphSet()
    upem = font["head"].unitsPerEm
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
    tops = {}
    advances = font["hmtx"].metrics
    for cp in REFERENCE_CODEPOINTS:
        target = template.references.get(cp)
        glyph = cmap.get(cp)
        if target is None or target.advance_px <= 0 or glyph is None or advances[glyph][0] <= 0:
            continue
        bounds = glyph_bounds(glyph_set, glyph)
        if bounds is not None and bounds.height > 0:
            # BoundsPen returns yMax last because font coordinates grow upwards.
            tops[cp] = bounds.bottom
            ratios[cp] = (target.advance_px / advances[glyph][0], target.box_px.height / bounds.height)

    if ratios:
        values = [ratio for pair in ratios.values() for ratio in pair]
        middle = median(values)
        limit = 2.5 * median(abs(ratio - middle) for ratio in values)
        ratios = {cp: pair for cp, pair in ratios.items() if all(abs(r - middle) <= limit for r in pair)}

    ascender, descender = source_line_metrics(font)
    if override_size is not None:
        size = override_size
    elif len(ratios) >= 16 and sum(bool(group & ratios.keys()) for group in _CATEGORIES) >= 2:
        size = max(1, int(median(r for pair in ratios.values() for r in pair) * upem + 0.5))
    else:
        size = max(1, int(template.line_height * upem / (ascender - descender) + 0.5))
        ratios.clear()

    shifts = [template.references[cp].box_px.top + math.ceil(tops[cp] * size / upem) for cp in ratios]
    baseline = median(shifts) if shifts else template.baseline - ascender * size / upem
    return Calibration(size, baseline)
