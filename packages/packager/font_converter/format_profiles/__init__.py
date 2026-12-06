"""Content-detected binary font format profile registry."""

from __future__ import annotations

from .base import FormatProfile, GeneratedFont, GeneratedKerning, GeneratedLigature
from .fontex02 import Fontex02Profile
from .sfhsdf01 import encode_distance_font


_PROFILES: tuple[FormatProfile, ...] = (Fontex02Profile(),)


def detect_profile(template_bytes: bytes, requested: str) -> FormatProfile:
    matches = tuple(profile for profile in _PROFILES if profile.detect(template_bytes))
    if len(matches) != 1:
        raise ValueError("unknown font format")
    detected = matches[0]
    if requested != "auto" and requested != detected.name:
        raise ValueError(f"requested format {requested!r} does not match detected format {detected.name!r}")
    return detected


__all__ = (
    "FormatProfile",
    "GeneratedFont",
    "GeneratedKerning",
    "GeneratedLigature",
    "detect_profile",
    "encode_distance_font",
)
