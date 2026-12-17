"""Ordered character input collection for the font converter."""

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path
from typing import Literal, Sequence


_RANGE = re.compile(
    r"(?i)(?:U\+)?([0-9a-f]{4})(?:-(?:U\+)?([0-9a-f]{4}))?\Z"
)
_IGNORED_TEXT_CODEPOINTS = {0x0009, 0x000A, 0x000D}


@dataclass(frozen=True)
class TextSource:
    kind: Literal["text", "file", "range"]
    value: str


def _validate_bmp(codepoint: int, source: str) -> None:
    display = f"U+{codepoint:04X}"
    if not 0 <= codepoint <= 0xFFFF:
        raise ValueError(f"{source}: {display} is outside the BMP")
    if 0xD800 <= codepoint <= 0xDFFF:
        raise ValueError(f"{source}: {display} is a surrogate")
    if codepoint == 0 or codepoint < 0x20 or 0x7F <= codepoint <= 0x9F:
        raise ValueError(f"{source}: {display} is a control character")


def _text_codepoints(text: str, source: str):
    for position, character in enumerate(text, start=1):
        codepoint = ord(character)
        if codepoint in _IGNORED_TEXT_CODEPOINTS:
            continue
        location = f"{source} character {position}"
        _validate_bmp(codepoint, location)
        yield codepoint


def _range_codepoints(token: str):
    match = _RANGE.fullmatch(token)
    if match is None:
        raise ValueError(f"range {token!r}: malformed range")

    start = int(match.group(1), 16)
    end = int(match.group(2), 16) if match.group(2) is not None else start
    if start > end:
        raise ValueError(f"range {token!r}: range must be ascending")
    if start <= 0xDFFF and end >= 0xD800:
        raise ValueError(f"range {token!r}: range crosses the surrogate block")

    for codepoint in range(start, end + 1):
        _validate_bmp(codepoint, f"range {token!r}")
        yield codepoint


def collect_codepoints(
    sources: Sequence[TextSource], fallback: int
) -> tuple[int, ...]:
    """Collect valid BMP codepoints in first-occurrence order."""

    _validate_bmp(fallback, "fallback")
    ordered: list[int] = []
    seen: set[int] = set()

    def append(codepoint: int) -> None:
        if codepoint not in seen:
            seen.add(codepoint)
            ordered.append(codepoint)

    for source_index, source in enumerate(sources, start=1):
        if source.kind == "text":
            codepoints = _text_codepoints(source.value, f"text source {source_index}")
        elif source.kind == "file":
            path = Path(source.value)
            text = path.read_text(encoding="utf-8", errors="strict")
            codepoints = _text_codepoints(text, f"file {str(path)!r}")
        elif source.kind == "range":
            codepoints = _range_codepoints(source.value)
        else:
            raise ValueError(f"source {source_index}: unsupported kind {source.kind!r}")

        for codepoint in codepoints:
            append(codepoint)

    if not ordered:
        raise ValueError("no effective character input")
    if fallback not in seen:
        ordered.insert(0, fallback)
    return tuple(ordered)
