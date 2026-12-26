import json
import struct
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile

from compiler.packager.locale_pak import build_locale_pak, build_locale_paks, read_locale_pak
from compiler.packager.release_verify import archive_limit, check_volume_sizes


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
                    "s5/credits.html", r"s1\credits.html", "s1/.file", "中文.json"):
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

    def test_split_books_keep_shared_entries_in_main_and_default_is_monolithic(self):
        entries = {
            "common/FightScenes/ogre.json": b"shared",
            "s1/FightScenes/ogre.json": b"first",
            "s3/FightScenes/ogre.json": b"third",
            "s3_stub/Sorcery3.inkcontent": b"story",
            "s3_stub/Sorcery3.json": b"ranges",
            "s4/FightScenes/ogre.json": b"fourth",
            "ui-strings.json": b"{}",
            "ui-strings.tsv": b"exact\tCancel\ttranslated\n",
        }
        self.assertEqual(build_locale_paks(entries), {"locale.sfhpak": build_locale_pak(entries)})
        config = json.loads('{"split_books": ["s4", "s2", "s3"]}')
        volumes = build_locale_paks(entries, split_books=config["split_books"])
        self.assertEqual(list(volumes), ["locale.sfhpak", "locale-s3.sfhpak", "locale-s4.sfhpak"])
        main, third, fourth = map(read_locale_pak, volumes.values())
        self.assertEqual(main, {key: entries[key] for key in (
            "common/FightScenes/ogre.json", "s1/FightScenes/ogre.json", "ui-strings.json", "ui-strings.tsv",
        )})
        self.assertEqual(third, {key: entries[key] for key in (
            "s3/FightScenes/ogre.json", "s3_stub/Sorcery3.inkcontent", "s3_stub/Sorcery3.json",
        )})
        self.assertEqual(fourth, {"s4/FightScenes/ogre.json": b"fourth"})
        with self.assertRaisesRegex(ValueError, "unknown SFHPAK01 split book"):
            build_locale_paks(entries, split_books=("s5",))

    def test_release_limits_count_each_extra_book_once_and_use_compressed_bytes(self):
        config = dict(containers=["common", "s1", "s2"], volumes=[1, 2], split_books=["s3"],
                      volume_limits={"s3": 128})
        self.assertEqual(archive_limit(1000, config), 1000)
        config["volumes"].extend([3, 3])
        self.assertEqual(archive_limit(1000, config), 1128)
        with TemporaryDirectory() as folder:
            path = Path(folder) / "player.zip"
            with ZipFile(path, "w", ZIP_DEFLATED) as archive:
                archive.writestr("SorceryFontHook/localization/locale-s3.sfhpak", b"x" * 1024)
            check_volume_sizes(path, config)
            config["volume_limits"]["s3"] = 1
            with self.assertRaisesRegex(ValueError, "locale-s3.sfhpak"):
                check_volume_sizes(path, config)

    def test_entry_limit_applies_to_each_volume(self):
        entries = {f"s3/entry-{index}": b"x" for index in range(4096)}
        entries["s4/key"] = b"y"
        with self.assertRaisesRegex(ValueError, "too many SFHPAK01 entries"):
            build_locale_paks(entries)
        volumes = build_locale_paks(entries, split_books=("s3",))
        self.assertEqual(len(read_locale_pak(volumes["locale-s3.sfhpak"])), 4096)
        self.assertEqual(read_locale_pak(volumes["locale.sfhpak"]), {"s4/key": b"y"})
