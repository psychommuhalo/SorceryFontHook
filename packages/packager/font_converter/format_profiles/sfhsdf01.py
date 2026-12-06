"""Binary glyph records shared by native fonts and RGB distance fonts."""

from struct import Struct


_HEADER = Struct("<8sHHHhhHHHfhh")
_GLYPH = Struct("<IhhhhhHHH")
_RELATIONSHIP_SIZE = 12
_MAGIC = b"sfhsdf01"


def _records(data):
    if len(data) < _HEADER.size:
        raise ValueError("truncated font header")
    header = _HEADER.unpack_from(data)
    if header[0] not in (b"fontex02", _MAGIC):
        raise ValueError("unrecognized font format")
    end = _HEADER.size + header[1] * _GLYPH.size
    if len(data) != end + (header[2] + header[3]) * _RELATIONSHIP_SIZE:
        raise ValueError("font record counts do not match length")
    records = list(_GLYPH.iter_unpack(data[_HEADER.size:end]))
    if len({row[0] for row in records}) != len(records):
        raise ValueError("duplicate font codepoint")
    return header, records


def encode_distance_font(native, header, glyphs, atlas_size, uv_scale):
    glyphs = tuple(glyphs)
    end = _HEADER.size + header[1] * _GLYPH.size
    return b"".join((
        _HEADER.pack(_MAGIC, len(glyphs), *header[2:8], atlas_size, uv_scale, *header[10:]),
        *(_GLYPH.pack(*glyph) for glyph in glyphs),
        native[end:],
    ))
