"""Extract native UI candidates from GNUstep constant strings in a Win32 PE."""

import re
import struct
import zlib
from collections import Counter
from pathlib import Path

_PE_SECTION = struct.Struct("<8sIIII16x")
_CONSTANT_STRING = struct.Struct("<III")
_FORMAT_SPEC = re.compile(
    r"%(?:[1-9][0-9]*\$)?([-+ #0']*)[0-9]*(?:\.[0-9]*)?"
    r"(?:hh|ll|[hlz])?([@diuoxXfFeEgGaAcsp])"
)
_FILE_EXTENSION = re.compile(r"\.(?:png|ktx|json|frag|vert|font|obb|pak|log|dll|cpp|plist)\b", re.IGNORECASE)
_PATH_OR_URL = re.compile(r"^(?:[A-Za-z]:[\\/]|[\\/]|[a-z][a-z0-9+.-]*://)|\bwww\.", re.IGNORECASE)
_PASCAL_CASE = re.compile(
    r"(?=[A-Z0-9_]*+[a-z])(?:[A-Z][a-z0-9]*+){2,}+[A-Za-z0-9_]*\Z"
)
_FONT_NAME = re.compile(
    r"(?:Baskerville(?:-.*)?|Helvetica(?:-.*)?|ShangriLaNF|Zapfino)\Z",
    re.IGNORECASE,
)
_LOG = re.compile(
    r"\*\*\*|^(?:warning|debug|fatal|error)\s*[: -]|^-{3,}\s*(?:latest text|from|to)\b"
    r"|shader compile log|GL error|error reported by Windows|slow frames in a row"
    r"|not implemented!|\bformat 0x%|%@\.%@:|^\(SDL\)|^\(visit @ %"
    r"|^(?:compressed|decompressed) %d bytes|^initializing\b"
    r"|^missing expansion file\b|^failed to load part\b|^no back blocks\b"
    r"|^expecting only letters\b|@inklestudios\.com|\bOpenGL\b"
    r"|(?<![A-Za-z0-9])GL_[A-Za-z0-9_]*",
    re.IGNORECASE,
)
_CODE = re.compile(
    r"(?:(?:GL|SDL|NS|GS|AP|INK)[A-Z][A-Za-z0-9_]*"
    r"|GL_[A-Za-z0-9_]*|OpenGL|<[A-Za-z_]\w*:[\s\S]*>"
    r"|#[0-9a-fA-F]{3,8}|#[a-z]+\s+[\s\S]*"
    r"|[A-Za-z0-9_]*_[A-Za-z0-9_]+(?:\.?[A-Za-z0-9_]+)*"
    r"|[a-z][A-Za-z0-9]*[A-Z][A-Za-z0-9]*"
    r"|(?:[A-Za-z_]\w*:)+"
    r"|[^\s/\\]+(?:[/\\][^\s/\\]+)+)\Z"
)


def _pe_sections(data: bytes) -> dict[bytes, tuple[int, int, int]]:
    if len(data) < 64 or not data.startswith(b"MZ"):
        raise ValueError("not a Win32 PE executable")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe : pe + 6] != b"PE\0\0\x4c\x01" or pe + 24 > len(data):
        raise ValueError("not a Win32 PE executable")
    count = struct.unpack_from("<H", data, pe + 6)[0]
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    table = optional + optional_size
    if (optional_size < 32 or table + count * _PE_SECTION.size > len(data)
            or data[optional : optional + 2] != b"\x0b\x01"):
        raise ValueError("invalid PE32 optional header or section table")
    image_base = struct.unpack_from("<I", data, optional + 28)[0]

    sections = {}
    for index in range(count):
        name, virtual_size, rva, raw_size, offset = _PE_SECTION.unpack_from(
            data, table + index * _PE_SECTION.size
        )
        name = name.rstrip(b"\0")
        if name not in (b".rdata", b".data"):
            continue
        if offset + raw_size > len(data):
            raise ValueError(f"PE section exceeds file bounds: {name.decode('ascii')}")
        sections[name] = (image_base + rva, min(virtual_size or raw_size, raw_size), offset)
    if b".rdata" not in sections:
        raise ValueError("PE executable has no .rdata section")
    return sections


def _is_ui_candidate(text: str) -> bool:
    label = text.strip()
    words = re.sub(r"%(?:\d+\$)?[-+#0 ']*\d*(?:\.\d*)?(?:ll|hh|[lhz])?[@diuoxXfFeEgGaAcCsp%]", "", label)
    return (
        any(character.isalpha() for character in words)
        and all(character.isprintable() or character in "\r\n\t" for character in text)
        and not (_LOG.search(label) or _FILE_EXTENSION.search(label)
                 or _PATH_OR_URL.search(label) or _CODE.fullmatch(label)
                 or _PASCAL_CASE.fullmatch(label) or _FONT_NAME.fullmatch(label))
    )


def _has_format_arguments(text: str) -> bool:
    for percent in re.finditer(r"%%|%", text):
        if percent[0] == "%%":
            continue
        spec = _FORMAT_SPEC.match(text, percent.start())
        if spec and (spec[2] not in "@csp" or not spec[1].strip("-")):
            return True
    return False


def extract_ui_strings(exe: Path) -> list[dict]:
    data = exe.read_bytes()
    sections = _pe_sections(data)
    rdata_va, rdata_size, rdata_offset = sections[b".rdata"]
    candidates = []
    counts = Counter()
    for _, size, offset in sections.values():
        for record in range(offset, offset + size - _CONSTANT_STRING.size + 1, 4):
            isa, address, length = _CONSTANT_STRING.unpack_from(data, record)
            relative = address - rdata_va
            if not (isa and 0 <= relative and 0 < length < rdata_size - relative):
                continue
            start = rdata_offset + relative
            end = start + length
            if data[end] != 0 or data.find(b"\0", start, end) != -1:
                continue
            try:
                text = data[start:end].decode("utf-8")
            except UnicodeDecodeError:
                continue
            counts[isa] += 1
            candidates.append((isa, text))

    if not counts:
        return []
    isa = counts.most_common(1)[0][0]
    rows = []
    for text in sorted({text for address, text in candidates if address == isa and _is_ui_candidate(text)}):
        is_format = _has_format_arguments(text)
        kind = "format" if is_format else "exact"
        prefix = "fmt" if is_format else "exact"
        key = f"ui.{prefix}.{zlib.crc32(text.encode('utf-8')):08x}"
        rows.append({"key": key, "original": text, "translation": "", "stage": 0, "context": f"type={kind}"})
    return rows
