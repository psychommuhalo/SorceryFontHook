"""Deterministic shelf packing and grayscale PNG encoding."""

from __future__ import annotations

import io
import math
from dataclasses import dataclass, replace
from typing import Iterable

from PIL import Image

from .model import GeneratedGlyph


@dataclass(frozen=True)
class PackedAtlas:
    glyphs: tuple[GeneratedGlyph, ...]
    width: int
    height: int
    png_bytes: bytes
    mode: str = "L"


@dataclass(frozen=True)
class _Slot:
    glyph: GeneratedGlyph
    width: int
    height: int


def _integer(value: object, name: str, low: int, high: int) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise ValueError(f"{name} outside [{low}, {high}]")
    return value


def _slots(glyphs: tuple[GeneratedGlyph, ...], uv_scale: float, padding: int):
    slots = []
    for glyph in glyphs:
        logical_width = glyph.box_right - glyph.offset_x
        logical_height = glyph.box_bottom - glyph.offset_y
        if logical_width < 0 or logical_height < 0:
            raise ValueError(f"glyph U+{glyph.codepoint:04X} has negative logical extent")
        if (glyph.mask_width == 0) != (glyph.mask_height == 0):
            raise ValueError(f"glyph U+{glyph.codepoint:04X} has inconsistent mask dimensions")
        if glyph.mask_width == 0:
            if logical_width != 0 or logical_height != 0:
                raise ValueError(f"empty glyph U+{glyph.codepoint:04X} has nonempty logical extent")
            slots.append(None)
            continue
        runtime_width = math.ceil(logical_width * uv_scale)
        runtime_height = math.ceil(logical_height * uv_scale)
        content_width = max(glyph.mask_width, runtime_width)
        content_height = max(glyph.mask_height, runtime_height)
        slots.append(
            _Slot(
                glyph,
                content_width + padding * 2,
                content_height + padding * 2,
            )
        )
    return tuple(slots)


def _layout(slots, width, height, padding):
    positions = [(0, 0)] * len(slots)
    cursor_x = 0
    cursor_y = 0
    shelf_height = 0
    ordered = sorted(
        (
            (index, slot)
            for index, slot in enumerate(slots)
            if slot is not None
        ),
        key=lambda item: (-item[1].height, -item[1].width, item[0]),
    )
    for index, slot in ordered:
        if slot.width > width or slot.height > height:
            return None
        if cursor_x + slot.width > width:
            cursor_x = 0
            cursor_y += shelf_height
            shelf_height = 0
        if cursor_y + slot.height > height:
            return None
        texture_x = cursor_x + padding
        texture_y = cursor_y + padding
        if texture_x > 0xFFFF or texture_y > 0xFFFF:
            raise ValueError("texture coordinate outside uint16")
        positions[index] = (texture_x, texture_y)
        cursor_x += slot.width
        shelf_height = max(shelf_height, slot.height)
    return tuple(positions)


def _render(glyphs, positions, width, height):
    image = Image.new("L", (width, height), 0)
    packed = []
    for glyph, (texture_x, texture_y) in zip(glyphs, positions):
        packed.append(replace(glyph, texture_x=texture_x, texture_y=texture_y))
        if glyph.mask_width == 0:
            continue
        mask = Image.frombytes("L", (glyph.mask_width, glyph.mask_height), glyph.mask_bytes)
        image.paste(mask, (texture_x, texture_y))
    output = io.BytesIO()
    image.save(output, format="PNG", optimize=False, compress_level=9)
    return PackedAtlas(tuple(packed), width, height, output.getvalue())


def _grow(side: int, max_size: int) -> int | None:
    next_side = min(side * 2, max_size)
    return None if next_side == side else next_side


def pack_glyphs(
    glyphs: Iterable[GeneratedGlyph],
    start_side: int,
    uv_scale: float,
    padding: int = 4,
    max_size: int = 8192,
) -> PackedAtlas:
    """Pack immutable glyphs into a deterministic mode-L PNG atlas."""

    start_side = _integer(start_side, "start_side", 1, 0xFFFF)
    padding = _integer(padding, "padding", 0, 0xFFFF)
    max_size = _integer(max_size, "max_size", 1, 8192)
    if start_side > max_size:
        raise ValueError("starting atlas size exceeds max_size")
    if isinstance(uv_scale, bool) or not isinstance(uv_scale, (int, float)):
        raise ValueError("uv_scale must be numeric")
    uv_scale = float(uv_scale)
    if not math.isfinite(uv_scale) or uv_scale <= 0:
        raise ValueError("uv_scale must be positive and finite")
    glyphs = tuple(glyphs)
    if any(not isinstance(glyph, GeneratedGlyph) for glyph in glyphs):
        raise ValueError("glyphs must contain GeneratedGlyph values")
    slots = _slots(glyphs, uv_scale, padding)
    width = height = start_side
    while True:
        positions = _layout(slots, width, height, padding)
        if positions is not None:
            return _render(glyphs, positions, width, height)
        next_side = _grow(width, max_size)
        if next_side is None:
            raise ValueError(f"unable to pack atlas within {max_size}")
        width = height = next_side


__all__ = ("PackedAtlas", "pack_glyphs")
