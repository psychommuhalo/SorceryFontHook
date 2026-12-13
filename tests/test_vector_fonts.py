import json
import struct
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables.ttProgram import Program

from packages.packager.apply import pack_obb
from packages.packager.build_symbol_fallback_font import build_symbol_font
from packages.packager.build_vector_fonts import build_vector_fonts
from packages.packager.font_converter.calibration import REFERENCE_CODEPOINTS
from tools.subset_manager_font import TOOLS, manager_characters


def _template_bytes(codepoints, line_height=1000, baseline=-200, uv_scale=0.032):
    ordered = tuple(dict.fromkeys((*REFERENCE_CODEPOINTS, *codepoints)))
    header = struct.pack("<8sHHHhhHHHfhh", b"fontex02", len(ordered), 0, 0, line_height, baseline,
                         2, 128, 128, uv_scale, 0, 0)
    return header + b"".join(
        struct.pack("<IhhhhhHHH", point, 1000, 0, -800, 1000, 200, 0, 0, 7) for point in ordered
    )


def write_font(path, characters):
    build_symbol_font(path)
    with TTFont(path, recalcTimestamp=False) as font:
        for table in font["cmap"].tables:
            table.cmap = dict.fromkeys(map(ord, characters), "uni22A2")
        font.save(path)


class ManagerBodyFontTests(unittest.TestCase):
    def test_embedded_font_covers_manager_text(self):
        with TTFont(TOOLS / 'manager_assets' / 'sfh_ui_body.ttf') as font:
            missing = manager_characters() - font.getBestCmap().keys()
        self.assertEqual(sorted(missing), [], ' '.join(f'U+{point:04X}' for point in sorted(missing)))


class VectorFontTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.profiles = root / "profiles"
        self.fonts = root / "fonts"
        self.characters = root / "characters.txt"
        self.characters.write_text("A?中永田戏西", encoding="utf-8")
        self.config = root / "font-build.toml"
        self.config.write_text(
            'schema_version = 1\n[font_build]\nprofile_root = "profiles"\n'
            'release_profiles = ["Baskerville", "Baskerville-Bold"]\n'
            'character_sources = ["characters.txt"]\noutput_dir = "fonts"\n',
            encoding="utf-8",
        )
        shared = root / "font-shared"
        shared.mkdir()
        (shared / "7000+symbols.txt").write_text("甲", encoding="utf-8")
        (shared / "template-characters.txt").write_text("乙", encoding="utf-8")
        write_font(shared / "body.ttf", "A?中戏甲乙外")
        write_font(shared / "fallback.ttf", "永外")
        write_font(shared / "symbols.ttf", "永田外")
        self.obb = root / "common.obb"
        members = []
        for profile, style, size, extra in (
            ("Baskerville", "none", 32, "7000+symbols.txt"),
            ("Baskerville-Bold", "auto", 40, "template-characters.txt"),
        ):
            directory = self.profiles / profile
            directory.mkdir(parents=True)
            template = f"{profile}.font"
            profile_template = directory / template
            profile_template.write_bytes(_template_bytes(map(ord, "?")))
            (directory / "font-converter.ini").write_text(
                f"[profile]\nformat=auto\ntemplate_font={template}\nsource_font=body.ttf\n"
                "fallback_source_fonts=fallback.ttf,symbols.ttf\n"
                f"output_name=zh_{profile}\nsize={size}\nsynthetic_bold={style}\n"
                f"characters=characters.txt,{extra}\n"
                "ranges=\npunctuation=\nfallback=003F\npreview_text=?\n",
                encoding="utf-8",
            )
            # A and ? overlap the primary cmap. 西 is covered by the original alone.
            obb_template = root / template
            obb_template.write_bytes(_template_bytes(map(ord, "?西戏" if style == "auto" else "?西")))
            members.append({"name": template, "original_name": template, "is_compressed": style == "auto"})
        pack_obb(root, {"extracted_files": members}, self.obb)

    def build(self, **kwargs):
        return build_vector_fonts(
            self.config, self.profiles, self.fonts, self.obb, self.characters, **kwargs,
        )

    def cmap(self, path):
        with TTFont(path) as font:
            return set(map(chr, font.getBestCmap()))

    def test_subsets_shared_font_once_and_dispatches_ordered_fallbacks(self):
        assets = self.build()
        self.assertEqual(set(assets), {
            f"mods/fonts/vector/{name}" for name in
            ("body.ttf", "fallback-ofl.otf", "SorceryFallbackSymbols.ttf", "font-profiles.json")
        })
        dest = self.fonts / "vector"
        self.assertEqual(self.cmap(dest / "body.ttf"), {"A", "?", "中", "戏", "甲", "乙"})
        self.assertEqual(self.cmap(dest / "fallback-ofl.otf"), {"永"})
        self.assertEqual(self.cmap(dest / "SorceryFallbackSymbols.ttf"), {"田"})
        manifest = json.loads((dest / "font-profiles.json").read_bytes())
        self.assertEqual(manifest["fallbacks"], ["file:fallback-ofl.otf", "file:SorceryFallbackSymbols.ttf"])
        first = manifest["profiles"]["Baskerville"]
        second = manifest["profiles"]["Baskerville-Bold"]
        self.assertEqual(first["source"], "file:body.ttf")
        self.assertEqual(second["source"], first["source"])
        self.assertFalse(first["bold"])
        self.assertTrue(second["bold"])
        self.assertFalse(second["italic"])
        self.assertEqual((first["pixel_size"], second["pixel_size"]), (32, 40))
        self.assertIsInstance(first["baseline_shift_px"], float)

        snapshot = {member: path.read_bytes() for member, path in assets.items()}
        self.assertEqual({member: path.read_bytes() for member, path in self.build().items()}, snapshot)

    def test_strips_hinting_and_keeps_kerning_and_metrics(self):
        source = self.config.parent / "font-shared" / "body.ttf"
        with TTFont(source, recalcTimestamp=False) as font:
            glyph_name = font.getBestCmap()[ord("A")]
            glyph = font["glyf"][glyph_name]
            glyph.program = Program()
            glyph.program.fromAssembly(["SVTCA[0]"])
            metric = font["hmtx"][glyph_name]
            addOpenTypeFeaturesFromString(font, f"""
                feature kern {{ pos {glyph_name} {glyph_name} -20; }} kern;
                feature salt {{ sub {glyph_name} by .notdef; }} salt;
            """)
            font.save(source)

        path = self.build()["mods/fonts/vector/body.ttf"]
        with TTFont(path) as font:
            glyph_name = font.getBestCmap()[ord("A")]
            self.assertEqual(font["glyf"][glyph_name].program.getBytecode(), b"")
            self.assertEqual(font["hmtx"][glyph_name], metric)
            self.assertEqual([r.FeatureTag for r in font["GPOS"].table.FeatureList.FeatureRecord], ["kern"])
            self.assertNotIn("GSUB", font)

    def test_override_replaces_first_fallback_and_retires_old_outputs(self):
        self.build()
        replacement = self.config.with_name("replacement.ttf")
        write_font(replacement, "永田")
        assets = self.build(fallback_font=replacement)
        dest = self.fonts / "vector"
        self.assertEqual(self.cmap(assets["mods/fonts/vector/fallback-ofl.otf"]), {"永", "田"})
        self.assertFalse((dest / "SorceryFallbackSymbols.ttf").exists())
        manifest = json.loads((dest / "font-profiles.json").read_bytes())
        self.assertEqual(manifest["fallbacks"], ["file:fallback-ofl.otf"])

    def test_missing_glyph_leaves_published_bundle_intact(self):
        before = {member: path.read_bytes() for member, path in self.build().items()}
        self.characters.write_text("中田荒", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, r"Baskerville: vector fonts lack U\+8352"):
            self.build()
        for member, data in before.items():
            self.assertEqual((self.fonts / "vector" / Path(member).name).read_bytes(), data)

    def test_failed_publish_restores_previous_directory(self):
        before = {path: path.read_bytes() for path in self.build().values()}
        rename = Path.rename

        def refuse_staged_directory(source, target):
            if source.parent.name.startswith(".vector-stage-"):
                raise OSError("could not publish staged fonts")
            return rename(source, target)

        with patch.object(Path, "rename", refuse_staged_directory):
            with self.assertRaisesRegex(OSError, "could not publish staged fonts"):
                self.build()
        self.assertEqual({path: path.read_bytes() for path in before}, before)
