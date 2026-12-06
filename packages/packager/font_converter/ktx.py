"""The narrow, lossless RGB8 container formats used by distance atlases.

Sorcery's square PNG loader applies DXT compression. Distance atlases are stored
on disk as lossless 8-bit RGB PNGs and expanded to uncompressed RGB8 KTX1 in
memory by SorceryFontHook.dll so the game's KTX loader preserves every sample
and selects linear min/mag filtering for a single mip level.
"""
import io
import struct
from PIL import Image

SIGNATURE = b'\xABKTX 11\xBB\r\n\x1A\n'
PNG_SIGNATURE = b'\x89PNG\r\n\x1a\n'
HEADER = struct.Struct('<12s13I')


def encode_rgb8_png(image, *, compress_level=9):
    if image.mode != 'RGB' or not 0 < image.width <= 4096 or not 0 < image.height <= 4096:
        raise ValueError('distance atlas must be RGB, with dimensions 1..4096')
    buffer = io.BytesIO()
    image.save(buffer, format='PNG', compress_level=compress_level)
    return buffer.getvalue()


def decode_rgb8_ktx(data):
    if len(data) < 68:
        raise ValueError('truncated RGB8 KTX atlas')
    fields = HEADER.unpack_from(data)
    width, height = fields[7:9]
    expected = (SIGNATURE, 0x04030201, 0x1401, 1, 0x1907, 0x8051,
                0x1907, width, height, 0, 0, 1, 1, 0)
    if fields != expected or not 0 < width <= 4096 or not 0 < height <= 4096:
        raise ValueError('distance atlas requires single-level uncompressed RGB8 KTX')
    stride = (width * 3 + 3) & ~3
    size = stride * height
    if struct.unpack_from('<I', data, 64)[0] != size or len(data) != 68 + size:
        raise ValueError('RGB8 KTX atlas payload length mismatch')
    return Image.frombytes('RGB', (width, height), data[68:], 'raw', 'RGB', stride)


def decode_rgb8_png(data):
    if len(data) < 33 or data[:8] != PNG_SIGNATURE:
        raise ValueError('distance atlas requires lossless RGB8 PNG')
    if struct.unpack_from('>I', data, 8)[0] != 13 or data[12:16] != b'IHDR':
        raise ValueError('distance PNG atlas missing IHDR')
    width, height, bit_depth, color_type, comp, flt, interlace = struct.unpack_from('>IIBBBBB', data, 16)
    if (not 0 < width <= 4096 or not 0 < height <= 4096 or
            bit_depth != 8 or color_type != 2 or comp != 0 or flt != 0 or interlace != 0):
        raise ValueError('distance atlas requires non-interlaced 8-bit RGB PNG within 4096x4096')
    with Image.open(io.BytesIO(data)) as image:
        image.load()
        if image.mode != 'RGB' or image.size != (width, height):
            raise ValueError('distance PNG decoded to unexpected mode or dimensions')
        return image.copy()


def decode_distance_atlas(data):
    if data[:8] == PNG_SIGNATURE:
        return decode_rgb8_png(data)
    return decode_rgb8_ktx(data)
