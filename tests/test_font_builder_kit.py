from __future__ import annotations

import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
from zipfile import ZipFile

import fontTools
from PIL import Image

from packages.packager import build_font_builder_kit as kit
from packages.packager import font_builder_cli as cli
from packages.packager.font_converter.format_profiles.sfhsdf01 import _HEADER
from packages.packager.font_converter.ktx import encode_rgb8_png


ROOT = Path(__file__).resolve().parents[1]


class FontBuilderKitTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.source = self.root / "source.ttc"
        self.source.write_bytes(b"font")
        self.builder = self.root / "builder"
        self.game = self.root / "game"
        (self.game / "backup").mkdir(parents=True)
        (self.game / "backup/common.obb").touch()
        (self.game / "common.obb").touch()

    def _profiles(self, root):
        shared = root / "font-shared"
        profile = root / "font-profiles/Baskerville"
        shared.mkdir(parents=True)
        profile.mkdir(parents=True)
        for name in (*cli.CHARACTER_FILES, cli.DEFAULT_FALLBACK, cli.SYMBOL_FONT):
            (shared / name).write_bytes(b"fixture")
        (profile / "Baskerville.font").write_bytes(b"template")
        (profile / "font-converter.ini").write_text(
            "[profile]\ntemplate_font=Baskerville.font\nsource_font=unused.ttf\n",
            encoding="utf-8",
        )

    def test_kit_contains_embedded_runtime_and_matches_feed(self):
        project = self.root / "project"
        config = project / "config"
        config.mkdir(parents=True)
        (config / "font-build.toml").write_text(
            'schema_version = 1\n[font_build]\nprofile_root = "config/font-profiles"\n'
            'release_profiles = ["Baskerville"]\ncharacter_sources = ["characters.txt"]\n'
            'output_dir = "generated"\n', encoding="utf-8",
        )
        private = self.root / "private"
        self._profiles(private)
        example_profile = config / "font-profiles/Baskerville"
        example_profile.mkdir(parents=True)
        (private / "font-profiles/Baskerville/font-converter.ini").rename(
            example_profile / "font-converter.example.ini"
        )
        shutil.copytree(ROOT / "packages/packager", project / "packages/packager",
                        ignore=shutil.ignore_patterns("__pycache__"))
        embedded = self.root / "embedded"
        embedded.mkdir()
        for name in ("python.exe", "python311.dll", "python311.zip"):
            (embedded / name).write_bytes(b"runtime")
        (embedded / "python311._pth").write_text("python311.zip\n.\n", encoding="ascii")
        for name in ("PIL", "fontTools", "PIL/__pycache__"):
            package = embedded / "Lib/site-packages" / name
            package.mkdir(parents=True)
            (package / "__init__.py").touch()
        tool = self.root / "msdf.exe"
        tool.write_bytes(b"msdf")
        output = self.root / "output"

        result = kit.build_font_builder_kit(project, embedded, tool, output, "fixture", private_inputs=private)
        archive = output / kit.ARCHIVE_NAME
        self.assertEqual(result, json.loads((output / kit.FEED_NAME).read_bytes()))
        self.assertEqual(result["schema"], "sorcery-font-builder-feed/v1")
        self.assertEqual(result["archive"]["url"], f"{kit.RELEASE_URL}/{archive.name}")
        self.assertEqual(result["archive"]["size"], archive.stat().st_size)
        self.assertEqual(result["archive"]["sha256"], hashlib.sha256(archive.read_bytes()).hexdigest().upper())
        with ZipFile(archive) as zipped:
            self.assertEqual(zipped.read("tools/msdf-atlas-gen.exe"), b"msdf")
            self.assertIn(b" -I ", zipped.read("run-font-builder.cmd"))
            self.assertIn(b"Lib/site-packages", zipped.read("python/python311._pth"))
            self.assertIn(b"characters.txt,7000+symbols.txt,template-characters.txt",
                          zipped.read("profiles/font-profiles/Baskerville/font-converter.ini"))
            for name in ("python/Lib/site-packages/PIL/__init__.py",
                         "python/Lib/site-packages/fontTools/__init__.py",
                         "app/packages/packager/font_builder_cli.py",
                         "profiles/font-profiles/Baskerville/Baskerville.font"):
                self.assertIn(name, zipped.namelist())
            self.assertFalse(any("__pycache__" in name or name.endswith("sorcery_build.py")
                                 for name in zipped.namelist()))
            extracted = self.root / "Extracted kit"
            zipped.extractall(extracted)
        imports = subprocess.run(
            [sys.executable, "-I", "-B", "-c",
             "import sys; sys.path[:0] = sys.argv[1:]; "
             "from packages.packager import build_distance_fonts, build_profile_fallbacks",
             str(extracted / "app"), str(Path(Image.__file__).resolve().parents[1]),
             str(Path(fontTools.__file__).resolve().parents[1])],
            cwd=extracted, capture_output=True, text=True,
        )
        self.assertEqual(imports.returncode, 0, imports.stderr)

    def _run_cli(self, *extra):
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            status = cli.main([
                "--builder-root", str(self.builder), "--game-root", str(self.game),
                "--source-font", str(self.source), "--profiles", "Baskerville", "--progress-json", *extra,
            ])
        return status, [json.loads(line) for line in stdout.getvalue().splitlines()]

    def test_cli_rejects_collection_and_reports_error_as_json(self):
        for source in (self.source, self.root / "missing.ttf"):
            self.source = source
            status, messages = self._run_cli()
            self.assertEqual(status, 1)
            self.assertEqual([entry["phase"] for entry in messages], ["prepare", "error"])
            self.assertIn("static .ttf or .otf", messages[-1]["message"])

    def test_cli_deploys_both_modes_and_rolls_back_failed_or_cancelled_batch(self):
        self._profiles(self.builder / "profiles")
        tool = self.builder / "tools/msdf-atlas-gen.exe"
        tool.parent.mkdir()
        tool.touch()
        font_name = "zh_Baskerville"
        config = SimpleNamespace(name="Baskerville", output_name=font_name, format_name="auto")
        sdf_atlas = encode_rgb8_png(Image.new("RGB", (2, 2)))
        bitmap_png = io.BytesIO()
        Image.new("L", (2, 2)).save(bitmap_png, format="PNG")
        bitmap_atlas = bitmap_png.getvalue()
        sdf_font = _HEADER.pack(b"sfhsdf01", 0, 0, 0, 0, 0, 0, 0, 2, 0.1, 0, 0)

        def generated(output, data, atlas):
            output.mkdir(parents=True)
            font = output / f"{font_name}.font"
            font.write_bytes(data)
            font.with_suffix(".ktx").write_bytes(atlas)
            return SimpleNamespace(font_path=font, atlas_path=font.with_suffix(".ktx"),
                                   atlas_width=2, atlas_height=2)

        def distance(profiles, output, obb, generator, names):
            self.assertEqual(obb, self.game / "backup/common.obb")
            self.assertEqual(generator, tool)
            self.assertEqual(names, ("Baskerville",))
            generated(output / "distance", sdf_font, sdf_atlas)

        with patch.object(cli, "_static_font", side_effect=lambda path: path), \
             patch("packages.packager.build_profile_fallbacks.build_profile_fallbacks") as fallback, \
             patch("packages.packager.font_converter.profile_config.discover_profiles", return_value=(config,)), \
             patch("packages.packager.build_distance_fonts.build_distance_fonts", side_effect=distance), \
             patch("packages.packager.font_converter.converter.convert_profile",
                   side_effect=lambda config, output: generated(output, b"bitmap", bitmap_atlas)) as convert, \
             patch("packages.packager.font_converter.format_profiles.detect_profile"):
            fonts = self.game / "SorceryFontHook/mods/fonts"
            for flags, destination, font, atlas in (
                ((), fonts / "distance", sdf_font, sdf_atlas),
                (("--mode", "bitmap"), fonts, b"bitmap", bitmap_atlas),
            ):
                status, messages = self._run_cli(*flags)
                self.assertEqual(status, 0, messages)
                self.assertEqual([entry["phase"] for entry in messages],
                                 ["prepare", "fallback", "build", "deploy", "done"])
                self.assertEqual(messages[2]["profile"], "Baskerville")
                self.assertEqual(messages[-1]["percent"], 100)
                self.assertEqual((destination / f"{font_name}.font").read_bytes(), font)
                self.assertEqual((destination / f"{font_name}.ktx").read_bytes(), atlas)
            self.assertEqual(fallback.call_args.args[2], cli.FALLBACK_SUBSET)

            (fonts / f"{font_name}.font").write_bytes(b"previous font")
            (fonts / f"{font_name}.ktx").write_bytes(b"previous atlas")
            replace = os.replace

            def interrupt_atlas_publish(source, destination):
                if Path(source).suffix == ".tmp" and Path(destination).suffix == ".ktx":
                    raise interruption
                return replace(source, destination)

            for interruption, expected_status, message in (
                (OSError("publication failed"), 1, "publication failed"),
                (KeyboardInterrupt(), 130, "Font build cancelled"),
            ):
                with self.subTest(message=message), patch(
                    "packages.packager.font_converter.publication.os.replace", side_effect=interrupt_atlas_publish
                ):
                    status, messages = self._run_cli("--mode", "bitmap")
                    self.assertEqual(status, expected_status)
                    self.assertEqual([entry["phase"] for entry in messages],
                                     ["prepare", "fallback", "build", "deploy", "error"])
                    self.assertEqual(messages[-1]["message"], message)
                    self.assertEqual((fonts / f"{font_name}.font").read_bytes(), b"previous font")
                    self.assertEqual((fonts / f"{font_name}.ktx").read_bytes(), b"previous atlas")

            convert.side_effect = KeyboardInterrupt
            status, messages = self._run_cli("--mode", "bitmap")
            self.assertEqual(status, 130)
            self.assertEqual([entry["phase"] for entry in messages], ["prepare", "fallback", "build", "error"])
            self.assertEqual((fonts / f"{font_name}.font").read_bytes(), b"previous font")
            self.assertEqual((fonts / f"{font_name}.ktx").read_bytes(), b"previous atlas")


if __name__ == "__main__":
    unittest.main()
