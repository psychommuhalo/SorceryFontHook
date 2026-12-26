"""Build and validate the read-only SFHPAK01 localization archive.

The little-endian header stores magic, entry count and data offset. Each
directory row stores key offset/size, payload offset/stored size/decoded size,
and codec (0 = RAW, 1 = ZLIB). Offsets are absolute. ASCII keys follow the
directory in sorted order, and each payload starts on a 16-byte boundary.
"""

from __future__ import annotations

import re
import struct
import zlib
from collections.abc import Iterable


_MAGIC = b"SFHPAK01"
_HEADER = struct.Struct("<8sII")
_ENTRY = struct.Struct("<6I")
_RAW, _ZLIB = 0, 1
_MAX_SIZE = 128 * 1024 * 1024
_MAX_ENTRIES = 4096
_KEY = re.compile(rb"[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*")
_BOOKS = ("s1", "s2", "s3", "s4")
_CONTAINERS = {b"common", b"s1", b"s1_stub", b"s2", b"s2_stub", b"s3", b"s3_stub", b"s4", b"s4_stub"}


def build_locale_paks(entries: dict[str, bytes], *, split_books: Iterable[str] = ()) -> dict[str, bytes]:
    """Return pak bytes by filename for the selected sources.json split_books.

    Each selected book and its stub share a volume. The main pak holds common
    resources, metadata and all unselected books. An empty selection writes a
    single pak with the complete input.
    """
    selected = set(split_books)
    if selected.difference(_BOOKS):
        raise ValueError("unknown SFHPAK01 split book")

    main = {}
    books = {book: {} for book in _BOOKS if book in selected}
    volume_by_container = {container: volume for book, volume in books.items()
                           for container in (book, f"{book}_stub")}
    for key, payload in entries.items():
        container, separator, _ = key.partition("/")
        volume = volume_by_container.get(container, main) if separator else main
        volume[key] = payload
    return {
        "locale.sfhpak": build_locale_pak(main),
        **{f"locale-{book}.sfhpak": build_locale_pak(volume) for book, volume in books.items() if volume},
    }


def _align(value: int) -> int:
    return (value + 15) & ~15


def _valid_key(key: bytes) -> bool:
    if len(key) > 255 or not _KEY.fullmatch(key):
        return False
    parts = key.split(b"/")
    return (
        (len(parts) == 1 or parts[0] in _CONTAINERS)
        and all(not part.startswith(b".") and not part.endswith(b".") for part in parts)
    )


def build_locale_pak(entries: dict[str, bytes]) -> bytes:
    if len(entries) > _MAX_ENTRIES:
        raise ValueError("too many SFHPAK01 entries")

    keyed_entries = []
    directory = bytearray()
    data = bytearray()
    keys_start = _HEADER.size + _ENTRY.size * len(entries)
    decoded_total = 0
    for name, payload in sorted(entries.items()):
        key = name.encode("ascii")
        if not _valid_key(key) or not payload:
            raise ValueError(f"invalid SFHPAK01 entry: {name!r}")
        decoded_total += len(payload)
        if decoded_total > _MAX_SIZE:
            raise ValueError("SFHPAK01 decoded size exceeds limit")
        keyed_entries.append((key, payload))

    keys = b"".join(key for key, _ in keyed_entries)
    data_start = _align(keys_start + len(keys))
    key_offset = keys_start
    for key, payload in keyed_entries:
        padding = _align(len(data)) - len(data)
        data.extend(b"\0" * padding)
        # Leave larger payloads raw so the outer ZIP can compress them together.
        codec = _ZLIB if len(payload) <= 4096 and key.endswith((b".json", b".tsv", b".txt", b".html")) else _RAW
        stored = payload if codec == _RAW else zlib.compress(payload, level=6)
        directory.extend(
            _ENTRY.pack(key_offset, len(key), data_start + len(data), len(stored), len(payload), codec)
        )
        key_offset += len(key)
        data.extend(stored)
    if data_start + len(data) > _MAX_SIZE:
        raise ValueError("SFHPAK01 stored size exceeds limit")
    return b"".join((
        _HEADER.pack(_MAGIC, len(entries), data_start), directory, keys,
        b"\0" * (data_start - keys_start - len(keys)), data,
    ))


def read_locale_pak(package: bytes) -> dict[str, bytes]:
    """Validate bounds and zlib streams, returning the original entry bytes."""
    if not _HEADER.size <= len(package) <= _MAX_SIZE:
        raise ValueError("invalid SFHPAK01 size")
    magic, count, data_start = _HEADER.unpack_from(package)
    key_cursor = _HEADER.size + count * _ENTRY.size
    if magic != _MAGIC or count > _MAX_ENTRIES or not key_cursor <= data_start <= len(package):
        raise ValueError("invalid SFHPAK01 header")

    result = {}
    last_key = b""
    data_cursor = data_start
    decoded_total = 0
    for index in range(count):
        key_offset, key_size, offset, stored_size, size, codec = _ENTRY.unpack_from(
            package, _HEADER.size + index * _ENTRY.size
        )
        decoded_total += size
        if (
            key_offset != key_cursor or not 0 < key_size <= data_start - key_cursor
            or offset != _align(data_cursor) or not 0 < stored_size <= len(package) - offset
            or not size or decoded_total > _MAX_SIZE
        ):
            raise ValueError("invalid SFHPAK01 entry bounds")
        key = package[key_offset:key_offset + key_size]
        if key <= last_key or not _valid_key(key):
            raise ValueError("invalid SFHPAK01 directory order or key")
        stored = package[offset:offset + stored_size]
        if codec == _RAW and stored_size == size:
            decoded = stored
        elif codec == _ZLIB and not key.endswith(b".inkcontent"):
            stream = zlib.decompressobj()
            try:
                decoded = stream.decompress(stored, size + 1)
            except zlib.error as error:
                raise ValueError("invalid SFHPAK01 zlib stream") from error
            if not stream.eof or stream.unused_data or len(decoded) != size:
                raise ValueError("invalid SFHPAK01 decoded size or stream end")
        else:
            raise ValueError("invalid SFHPAK01 codec")
        result[key.decode("ascii")] = decoded
        last_key = key
        key_cursor += key_size
        data_cursor = offset + stored_size
    if data_start != _align(key_cursor) or data_cursor != len(package):
        raise ValueError("invalid SFHPAK01 trailing data or alignment")
    return result
