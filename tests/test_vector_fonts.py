import struct
import sys
import zlib
from io import BytesIO
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from zipfile import ZipFile

from fontTools.ttLib import TTFont

from compiler.packager.apply import pack_obb, read_obb_index
from compiler.packager.build_contracts import load_font_build_config
from compiler.packager.build_symbol_fallback_font import build_symbol_font
from compiler.packager.build_vector_fonts import build_vector_fonts
from compiler.packager.font_converter.model import read_template_font
from compiler.packager.font_converter.profile_config import load_profile
from compiler.packager.font_converter.source_font import read_font_codepoints, source_cmap
from compiler.packager.locale_pak import read_locale_pak
from compiler.packager.release_verify import MAX_PLAYER_ARCHIVE_BYTES
from compiler.subset_manager_font import TOOLS, manager_characters


def _template_bytes(characters):
    header = struct.pack("<8sHHHhhHHHfhh", b"fontex02", len(characters), 0, 0,
                         1000, -200, 2, 128, 128, 0.032, 0, 0)
    return header + b"".join(
        struct.pack("<IhhhhhHHH", ord(char), 1000, 0, -800, 1000, 200, 0, 0, 7)
        for char in characters
    )


def _write_font(path, characters):
    build_symbol_font(path)
    with TTFont(path, recalcTimestamp=False) as font:
        for table in font["cmap"].tables:
            table.cmap = dict.fromkeys(map(ord, characters), "uni22A2")
        font.save(path)


def _characters(path):
    with TTFont(path) as font:
        return set(map(chr, font.getBestCmap()))


class ManagerBodyFontTests(unittest.TestCase):
    def test_embedded_font_covers_manager_text(self):
        with TTFont(TOOLS / "manager_assets" / "sfh_ui_body.ttf") as font:
            missing = manager_characters() - font.getBestCmap().keys()
        self.assertEqual(missing, set())


class VectorFontTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.profiles = root / "profiles"
        self.characters = root / "characters.txt"
        self.characters.write_text("A?0z中永戏西⊢∃∆衪\n", encoding="utf-8")
        self.config = root / "font-build.toml"
        self.config.write_text(
            'schema_version = 1\n[font_build]\nprofile_root = "profiles"\n'
            'release_profiles = ["Baskerville", "Baskerville-Bold"]\n'
            'character_sources = ["characters.txt"]\noutput_dir = "fonts"\n'
            '[font_build.profiles.Baskerville]\nsource_font = "../../font-shared/body.ttf"\n'
            'size = 32\nsynthetic_bold = "none"\nsynthetic_oblique = "none"\n'
            '[font_build.profiles.Baskerville-Bold]\nsource_font = "../../font-shared/body.ttf"\n'
            'size = 40\nsynthetic_bold = "auto"\nsynthetic_oblique = "auto"\n',
            encoding="utf-8",
        )
        self.shared = root / "font-shared"
        self.shared.mkdir()
        (self.shared / "7000+symbols.txt").write_text("甲戏西\n", encoding="utf-8")
        (self.shared / "template-characters.txt").write_text("A?西Ωφ\n", encoding="utf-8")
        self.primary = self.shared / "body.ttf"
        self.fallback = root / "fallback.ttf"
        _write_font(self.primary, "A?0z中戏甲乙φ")
        _write_font(self.fallback, "永田")
        _write_font(self.shared / "SorceryFallbackSymbols.ttf", "⊢∃∆衪")
        self.obb = root / "common.obb"
        members = []
        for name, compressed, native in (
            ("Baskerville", False, "A?西Ω"),
            ("Baskerville-Bold", True, "A?西戏Ω"),
        ):
            member = f"{name}.font"
            (root / member).write_bytes(_template_bytes(native))
            members.append({"name": member, "original_name": member, "is_compressed": compressed})
        pack_obb(root, {"extracted_files": members}, self.obb)

    def build(self):
        return {
            path.name: path for path in build_vector_fonts(
                self.config, self.profiles, self.config.parent / "fonts", self.obb,
                self.characters, fallback_font=self.fallback,
            ).values()
        }

    def test_primary_coverage_and_active_fallbacks(self):
        assets = self.build()
        self.assertEqual(set(assets), {
            "body.ttf", "fallback-ofl.otf", "SorceryFallbackSymbols.ttf", "font-profiles.tsv",
        })
        self.assertEqual(_characters(assets["body.ttf"]), set("A?0z中戏甲φ"))
        self.assertEqual(_characters(assets["fallback-ofl.otf"]), {"永"})
        self.assertEqual(_characters(assets["SorceryFallbackSymbols.ttf"]), {"⊢", "∃", "∆", "衪"})
        with TTFont(assets["body.ttf"]) as font:
            self.assertFalse(set(font.keys()) & {"vmtx", "vhea", "GPOS", "GSUB"})
        rows = [line.split("\t") for line in assets["font-profiles.tsv"].read_text("utf-8").splitlines()]
        self.assertEqual([len(row) for row in rows], [6, 6, 2, 2])
        self.assertEqual([row[:5] for row in rows[:2]], [
            ["Baskerville", "file:body.ttf", "0", "0", "32"],
            ["Baskerville-Bold", "file:body.ttf", "1", "1", "40"],
        ])
        self.assertEqual([round(float(row[5]), 1) for row in rows[:2]], [3.4, 10.4])
        self.assertEqual(rows[-2:], [
            ["fallback", "file:fallback-ofl.otf"],
            ["fallback", "file:SorceryFallbackSymbols.ttf"],
        ])
        snapshot = {name: path.read_bytes() for name, path in assets.items()}
        self.assertEqual({name: path.read_bytes() for name, path in self.build().items()}, snapshot)
        self.characters.write_text("A?0z中永戏西⊢∃∆衪荒\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, r"Baskerville: vector fonts lack U\+8352"):
            self.build()
        self.assertEqual({name: path.read_bytes() for name, path in assets.items()}, snapshot)
        self.characters.write_text("A?0z中戏西⊢∃∆衪\n", encoding="utf-8")
        (self.shared / "template-characters.txt").unlink()
        active = self.build()
        self.assertEqual(set(active), set(assets) - {"fallback-ofl.otf"})
        self.assertFalse(assets["fallback-ofl.otf"].exists())
        self.assertEqual(_characters(active["SorceryFallbackSymbols.ttf"]), set("⊢∃∆衪"))
        self.assertTrue(active["font-profiles.tsv"].read_text("utf-8").endswith("fallback\tfile:SorceryFallbackSymbols.ttf\n"))

    def test_local_ini_overrides_only_listed_settings(self):
        directory = self.profiles / "Baskerville-Bold"
        directory.mkdir(parents=True)
        _write_font(directory / "local.ttf", "A?0z中戏甲乙φ")
        (directory / "font-converter.ini").write_text(
            "[profile]\nsource_font=local.ttf\nsize=36\nsynthetic_bold=none\ntext=乙\n",
            encoding="utf-8",
        )
        assets = self.build()
        rows = [line.split("\t") for line in assets["font-profiles.tsv"].read_text("utf-8").splitlines()]
        self.assertEqual(rows[1][:5], ["Baskerville-Bold", "file:local.ttf", "0", "1", "36"])

        config = self.config.read_text("utf-8").split("[font_build.profiles.", 1)[0]
        self.config.write_text(config, encoding="utf-8")
        self.assertEqual(load_font_build_config(self.config).profiles, {})
        legacy = load_profile(directory)
        self.assertEqual(legacy.source_font, directory / "local.ttf")
        self.assertEqual(legacy.pixel_size, 36)
        self.assertFalse(legacy.italic)


def verify_release_fonts(archive: Path):
    root = TOOLS.parent
    vector = "SorceryFontHook/mods/fonts/vector/"
    config = load_font_build_config(root / "config/font-build.toml")
    primary = {
        name: load_profile(root / config.profile_root / name, config.profiles.get(name)).source_font
        for name in config.release_profiles
    }
    shared = root / "config/font-shared"
    fallback_sources = {"fallback-ofl.otf": shared / "ChillDuanHeiSongPro_Regular.otf",
                        "SorceryFallbackSymbols.ttf": shared / "SorceryFallbackSymbols.ttf"}
    fallback_cmaps = {name: read_font_codepoints(path) for name, path in fallback_sources.items()}
    expected_fallbacks = {name: set() for name in fallback_sources}
    obb_path = root.parent / "common.obb"
    entries = {entry.name: entry for entry in read_obb_index(obb_path)}
    assert archive.stat().st_size <= MAX_PLAYER_ARCHIVE_BYTES
    with ZipFile(archive) as package, obb_path.open("rb") as stream:
        pak = read_locale_pak(package.read("SorceryFontHook/localization/locale.sfhpak"))
        character_text = pak["font-coverage.txt"].decode() + (shared / "7000+symbols.txt").read_text("utf-8-sig")
        if (extra := shared / "template-characters.txt").is_file():
            character_text += extra.read_text("utf-8-sig")
        requested = set(map(ord, character_text)) - {9, 10, 13}
        fonts, glyphs, profiles, fallbacks = {}, {}, {}, []
        for row in package.read(vector + "font-profiles.tsv").decode().splitlines():
            fields = row.split("\t")
            name, source = fields[:2]
            assert source.startswith("file:")
            source = source.removeprefix("file:")
            if source not in fonts:
                with TTFont(BytesIO(package.read(vector + source))) as font:
                    fonts[source] = set(source_cmap(font))
                    glyphs[source] = len(font.getGlyphOrder())
            if name == "fallback":
                assert len(fields) == 2
                fallbacks.append(source)
            else:
                assert len(fields) == 6 and name not in profiles
                profiles[name] = source
        assert len(profiles) == 9 and len(set(profiles.values())) == 6
        assert profiles == {name: path.name for name, path in primary.items()}
        originals = {path.name: read_font_codepoints(path) for path in set(primary.values())}
        for name, source in profiles.items():
            assert fonts[source] == requested & originals[source], (name, source)
            remaining = requested - originals[source]
            for fallback, cmap in fallback_cmaps.items():
                expected_fallbacks[fallback].update(remaining & cmap)
                remaining -= cmap
            entry = entries[name + ".font"]
            stream.seek(entry.data_offset)
            data = stream.read(entry.packed_size)
            template = read_template_font(zlib.decompress(data) if entry.compressed else data)
            missing = remaining - template.codepoint_to_index.keys()
            assert not missing, (name, missing)
        assert fallbacks == [name for name, cmap in expected_fallbacks.items() if cmap]
        assert all(fonts[name] == expected_fallbacks[name] for name in fallbacks)
        members = sorted(name for name in package.namelist() if name.startswith(vector))
        assert members == sorted(vector + name for name in ("font-profiles.tsv", *fonts))
        assert package.testzip() is None
    print(f"profiles={len(profiles)} primary={len(originals)} fallback={len(fallbacks)} missing=0 "
          f"glyphs={glyphs}")


if __name__ == "__main__":
    verify_release_fonts(Path(sys.argv[1]))
