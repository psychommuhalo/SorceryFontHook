"""Player release archive contract."""

import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from zipfile import ZIP_DEFLATED, ZipFile

from compiler.packager import locale_compiler, release_package
from compiler.packager.locale_pak import read_locale_pak
from compiler.packager.locale_update_package import package_locale_update


class SorceryPackageTests(unittest.TestCase):
    def test_ui_formats_share_one_compilation(self):
        rows = [
            dict(key="ui.exact.1", original="Line\nTwo", translation="两行\n文字", stage=1),
            dict(key="ui.fmt.2", original="Item %d", translation="物品 %d", stage=1),
        ]
        with (
            patch.object(locale_compiler, "_documents", return_value=[]),
            patch.object(locale_compiler, "_rows", return_value=rows),
            patch.object(locale_compiler, "compile_ui_strings", wraps=locale_compiler.compile_ui_strings) as compile_ui,
        ):
            compiled = locale_compiler.compile_locale(Path(), Path(), Path())
        compile_ui.assert_called_once()
        self.assertEqual(json.loads(compiled.ui_strings_json), {
            "schema": "sorcery-ui-strings/v1", "exact": {"Line\nTwo": "两行\n文字"}, "format": {"Item %d": "物品 %d"},
        })
        self.assertEqual(compiled.ui_strings_tsv.decode(), "exact\tLine\\nTwo\t两行\\n文字\nformat\tItem %d\t物品 %d\n")

    def test_player_archive_members_and_size_limit(self) -> None:
        with TemporaryDirectory() as temporary:
            parent = Path(temporary)
            root = parent / "repo"
            output = parent / "publish"
            native = root / "out/Win32/Release"
            native.mkdir(parents=True)
            config = root / "config"
            config.mkdir()
            font_config = config / "font-build.toml"
            font_config.write_text(
                'schema_version = 1\n[font_build]\n'
                'profile_root = "config/font-profiles"\n'
                'release_profiles = ["Baskerville"]\n'
                'character_sources = ["characters.txt"]\n'
                'output_dir = "fonts"\n',
                encoding="utf-8",
            )
            (config / "SorceryFontHook.release.ini").write_bytes(b"[general]\n")
            (native / "version.dll").write_bytes(b"proxy")
            (native / "SorceryFontHook.dll").write_bytes(b"hook")
            settings = b"settings" * 1024
            (native / "SorceryFontHook Settings.exe").write_bytes(settings)
            (native / "SorceryFontHook.pdb").write_bytes(b"symbols")
            textures = root / "mods/textures/zh"
            textures.mkdir(parents=True)
            (textures / "flag.png").write_bytes(b"flag")
            (textures / "label.ktx").write_bytes(b"label")
            (textures / "preview.txt").write_bytes(b"ignored")

            documents = {f"common/document-{index}.json": b'{}' for index in range(83)}
            compiled = SimpleNamespace(
                members=documents, ui_strings_tsv=b"exact\ten\tzh\n", font_coverage_txt=b"A\n",
                ui_strings_json=b'{"schema":"sorcery-ui-strings/v1","exact":{"en":"zh"},"format":{}}',
                summary={"documents": len(documents)},
            )
            font_files = {
                "font-profiles.tsv": "Baskerville\tfile:字体.ttf\t0\t0\t30\t0\n".encode("utf-8"),
                "字体.ttf": b"font",
            }

            def build_fonts(config_path, profiles, font_output, obb, characters):
                self.assertEqual(config_path, font_config)
                self.assertEqual(profiles, config / "font-profiles")
                self.assertEqual(obb, parent / "common.obb")
                self.assertEqual(characters.read_bytes(), compiled.font_coverage_txt)
                font_output.mkdir()
                for name, data in font_files.items():
                    (font_output / name).write_bytes(data)
                return {f"mods/fonts/vector/{name}": font_output / name for name in font_files}

            with (
                patch.object(release_package, "compile_locale", return_value=compiled) as compile_locale,
                patch.object(release_package, "build_vector_fonts", side_effect=build_fonts),
            ):
                result = release_package.package(root, output)
                compile_locale.assert_called_once_with(root, root / "localization/source", root / "utf8")
                archive = output / "SorceryFontHook.zip"
                self.assertEqual(list(output.iterdir()), [archive])
                self.assertEqual(Path(result["archive"]), archive)
                self.assertEqual(result["size"], archive.stat().st_size)
                self.assertEqual(result["localization"], compiled.summary)
                original = archive.read_bytes()
                with patch.object(release_package, "MAX_PLAYER_ARCHIVE_BYTES", 1):
                    with self.assertRaisesRegex(ValueError, "limit is 1"):
                        release_package.package(root, output)
                self.assertEqual(list(output.iterdir()), [archive])
                self.assertEqual(archive.read_bytes(), original)

            contents = {
                "version.dll": b"proxy",
                "SorceryFontHook/defaults/version.dll": b"proxy",
                "SorceryFontHook/mods/textures/zh/flag.png": b"flag",
                "SorceryFontHook/mods/textures/zh/label.ktx": b"label",
                "SorceryFontHook Settings.exe": settings,
                "SorceryFontHook/SorceryFontHook.dll": b"hook",
                "SorceryFontHook/defaults/mods/SorceryFontHook.ini": b"[general]\n",
                "SorceryFontHook/mods/fonts/vector/font-profiles.tsv": font_files["font-profiles.tsv"],
                "SorceryFontHook/mods/fonts/vector/字体.ttf": b"font",
            }
            locale = "SorceryFontHook/localization/locale.sfhpak"
            manifest_path = "SorceryFontHook/localization/update.manifest.json"
            with ZipFile(archive) as package:
                self.assertCountEqual(package.namelist(), [*contents, locale, manifest_path])
                manifest = json.loads(package.read(manifest_path))
                self.assertTrue(manifest["version"] and manifest["generated_at"])
                self.assertEqual(manifest["file_count"], 1)
                self.assertEqual(manifest["paths"], ["localization/locale.sfhpak"])
                for name, data in contents.items():
                    self.assertEqual(package.read(name), data, name)
                self.assertEqual(package.getinfo("SorceryFontHook Settings.exe").compress_type, ZIP_DEFLATED)
                player_pak = package.read(locale)
                self.assertEqual(read_locale_pak(player_pak), {
                    **documents,
                    "ui-strings.tsv": compiled.ui_strings_tsv,
                    "ui-strings.json": compiled.ui_strings_json,
                    "font-coverage.txt": compiled.font_coverage_txt,
                })
            status_path = parent / "status.json"
            status = {
                "paratranz_project_id": 14173, "paratranz_fingerprint": "a" * 64,
                "paratranz_updated_at": "2026-11-02T00:00:00Z",
                "progress": {
                    "total": 59462, "hidden": 1257, "translated": 58205, "checked": 5067, "reviewed": 909,
                    "percent": 100.0, "checked_percent": 8.7, "reviewed_percent": 1.6,
                },
            }
            status_path.write_text(json.dumps(status), encoding="utf-8")
            with patch.object(locale_compiler, "compile_locale", return_value=compiled):
                update = package_locale_update(root, parent / "update", paratranz_status_json=status_path)
            feed = json.loads(Path(update["feed"]).read_bytes())
            self.assertEqual(feed["schema"], "sorcery-locale-update-feed/v1")
            self.assertEqual(feed["pak_format"], "ast-tsv-v2")
            self.assertEqual(feed["progress"], status["progress"])
            with ZipFile(update["locale_update"]) as package:
                self.assertEqual(package.read("localization/locale.sfhpak"), player_pak)
                self.assertEqual(package.read("localization/textures/flag.png"), b"flag")
                self.assertEqual(package.read("localization/textures/label.ktx"), b"label")
            for name, value in (("percent", 101), ("checked_percent", -0.1), ("reviewed_percent", 100.1)):
                invalid = dict(status, progress={**status["progress"], name: value})
                status_path.write_text(json.dumps(invalid), encoding="utf-8")
                with self.subTest(name=name), self.assertRaisesRegex(ValueError, rf"progress\.{name}"):
                    package_locale_update(root, parent / "update", paratranz_status_json=status_path)


if __name__ == "__main__":
    unittest.main()
