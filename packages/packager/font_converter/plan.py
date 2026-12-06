"""Collect, calibrate, and assign glyphs before choosing an atlas backend."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from .calibration import calibrate
from .charset import collect_codepoints
from .format_profiles import FormatProfile, detect_profile
from .model import Calibration, CalibrationTarget, ProfileConfig
from .source_font import SourceFont


@dataclass(frozen=True)
class FontPlan:
    format_profile: FormatProfile
    template: object
    target: CalibrationTarget
    codepoints: tuple[int, ...]
    sources: tuple[SourceFont, ...]
    calibrations: tuple[Calibration, ...]
    source_codepoints: tuple[tuple[int, ...], ...]


def build_font_plan(
    profile: ProfileConfig,
    open_source: Callable[[Path], SourceFont],
    *,
    template_bytes: bytes | None = None,
) -> FontPlan:
    if template_bytes is None:
        template_bytes = profile.template_font.read_bytes()
    format_profile = detect_profile(template_bytes, profile.format_name)
    template = format_profile.parse_template(template_bytes)
    target = template.calibration_target()
    codepoints = collect_codepoints(profile.sources, profile.fallback)
    requested = frozenset(codepoints)
    missing_preview = tuple(dict.fromkeys(
        ord(character) for character in profile.preview_text
        if character not in "\t\r\n" and ord(character) not in requested
    ))
    if missing_preview:
        formatted = ", ".join(f"U+{codepoint:04X}" for codepoint in missing_preview)
        raise ValueError(f"preview codepoints are absent from generated set: {formatted}")

    sources = tuple(open_source(path) for path in (profile.source_font, *profile.fallback_source_fonts))
    align_cjk = any(0x3400 <= codepoint <= 0x9FFF for codepoint in codepoints)
    oblique = profile.synthetic_oblique == "auto"
    calibrations = tuple(
        calibrate(target, source, profile.pixel_size, align_cjk=align_cjk, oblique=oblique)
        for source in sources
    )
    if len(sources) == 1:
        sources[0].require_codepoints(codepoints)
        return FontPlan(format_profile, template, target, codepoints, sources, calibrations, (codepoints,))

    ownership: list[list[int]] = [[] for source in sources]
    missing = []
    for codepoint in codepoints:
        for source, selected in zip(sources, ownership):
            if source.has_codepoint(codepoint):
                selected.append(codepoint)
                break
        else:
            missing.append(codepoint)
    if missing:
        formatted = ", ".join(f"U+{codepoint:04X}" for codepoint in missing)
        raise ValueError(f"fonts are missing codepoints: {formatted}")
    return FontPlan(
        format_profile, template, target, codepoints, sources, calibrations,
        tuple(tuple(selected) for selected in ownership),
    )
