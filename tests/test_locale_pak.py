import struct
import unittest

from packages.packager.locale_pak import build_locale_pak, read_locale_pak


class LocalePakTests(unittest.TestCase):
    def test_deterministic_round_trip_and_mapped_entries(self):
        entries = {
            "s1_stub/Sorcery1.json": b'{"indexed-content":{}}',
            "s1_stub/Sorcery1.inkcontent": "中文故事".encode(),
            "s2/FightScenes/ogre.json": b'{"name":"ogre"}',
            "s2/credits.html": b"<p>Credits</p>",
            "runtime-layouts.rlb": b"RLB01\0\xff",
            "ui-strings.json": b"{}",
            "font-coverage.txt": b"ABC",
        }
        package = build_locale_pak(entries)
        self.assertEqual(package, build_locale_pak(dict(reversed(list(entries.items())))))
        self.assertEqual(read_locale_pak(package), entries)
        for index, key in enumerate(sorted(entries)):
            key_offset, key_size, offset, stored, size, codec = struct.unpack_from(
                "<6I", package, 16 + index * 24
            )
            self.assertEqual(package[key_offset:key_offset + key_size], key.encode())
            self.assertEqual(offset % 16, 0)
            self.assertEqual(size, len(entries[key]))
            if key.endswith((".inkcontent", ".rlb")):
                self.assertEqual(codec, 0)
                self.assertEqual(package[offset:offset + stored], entries[key])
            else:
                self.assertEqual(codec, 1)

    def test_rejects_noncanonical_keys_and_bad_payloads(self):
        for key in ("../file.json", "s1//story.json", "s2/../credits.html",
                    "s3/credits.html", r"s1\credits.html", "s1/.file", "中文.json"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                build_locale_pak({key: b"test"})
        with self.assertRaises(ValueError):
            build_locale_pak({"ui-strings.json": b""})

        package = build_locale_pak({"s1/credits.html": b"<p>Credits</p>"})
        corrupted = bytearray(package)
        corrupted[-1] ^= 0xFF
        unaligned = bytearray(package)
        unaligned[24] ^= 1
        wrong_size = bytearray(package)
        wrong_size[32] ^= 1
        for bad in (package[:-1], package + b"\0", corrupted, unaligned, wrong_size):
            with self.assertRaises(ValueError):
                read_locale_pak(bytes(bad))

    def test_empty_archive_round_trips(self):
        self.assertEqual(read_locale_pak(build_locale_pak({})), {})
