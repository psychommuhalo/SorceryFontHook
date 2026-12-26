import importlib
import json
from pathlib import Path
import pkgutil
from tempfile import TemporaryDirectory
import unittest
from zipfile import ZIP_DEFLATED, ZipFile

import compiler
from compiler.packager.release_lock import write_locale_zip
from compiler.template_lab.extras_extract import extract_extras, extract_fight_names, list_ui_textures


class CompilerHygieneTests(unittest.TestCase):
    def test_import_all_compiler_modules(self):
        for module in pkgutil.walk_packages(compiler.__path__, compiler.__name__ + "."):
            with self.subTest(module=module.name):
                importlib.import_module(module.name)

    def test_release_zip_round_trip_and_invalid_member(self):
        with TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "locale.zip"
            files = {"localization/字体.txt": "译文\n".encode() * 128, "localization/empty.txt": b""}
            write_locale_zip(files, archive)

            with ZipFile(archive) as zipped:
                self.assertCountEqual(zipped.namelist(), files)
                for name, data in files.items():
                    self.assertEqual(zipped.read(name), data)
                self.assertEqual(zipped.getinfo("localization/字体.txt").compress_type, ZIP_DEFLATED)

            previous = archive.read_bytes()
            for name in ("../escape.txt", "localization/./unsafe.txt", "localization/a:b.txt"):
                with self.subTest(name=name), self.assertRaises(ValueError):
                    write_locale_zip({name: b"invalid"}, archive)
                self.assertEqual(archive.read_bytes(), previous)

    def test_extras_extract_preserves_pointers_and_credits_markup(self):
        with TemporaryDirectory() as temporary:
            root = Path(temporary)
            source, output = root / "source", root / "rows"
            documents = {
                "common/diceHelpText.json": {"title": "Dice", "body": "Roll"},
                "common/monk.json": {"name": "Monk"},
                "common/spellBook.json": {"pages": [{"name": "ZAP", "summary": "Lightning"}]},
                "s1_stub/map.json": {"locations": {"a/~": {"descriptiveName": "Town"}}},
                "s1_stub/inventory.json": {"categories": []},
                "s2_stub/inventory.json": {"categories": {}},
                "s2_stub/savesummary.json": {},
                "s2_stub/timeRewind.json": {},
            }
            for opponent in ("beggarGirl", "creature", "flanker", "innkeeper", "oldMan", "redEye", "sailor"):
                documents[f"s2_stub/{opponent}.json"] = {"name": opponent}
            for name, data in documents.items():
                path = source / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps(data), encoding="utf-8")

            for part in ("s1", "s2"):
                (source / part).mkdir()
                (source / part / "credits.html").write_text("<h2>Credits</h2>\n<p><b>A</b> &amp; B</p>", encoding="utf-8")

            counts = extract_extras(source, output)
            route = "Sorcery1/map.csv.json"
            self.assertEqual(counts[route], 1)
            self.assertEqual(json.loads((output / route).read_bytes()), [{
                "key": "/locations/a~1~0/descriptiveName",
                "original": "Town",
                "translation": "",
                "stage": 0,
                "context": "s1_stub/map.json /locations/a~1~0/descriptiveName",
            }])
            self.assertNotIn("Sorcery2/map.csv.json", counts)
            credits = json.loads((output / "Sorcery1/credits.csv.json").read_bytes())
            self.assertEqual([(row["key"], row["original"]) for row in credits], [
                ("block.000", "Credits"), ("block.001", "<b>A</b> &amp; B"),
            ])

    def test_fight_names_and_ui_texture_listing(self):
        with TemporaryDirectory() as temporary:
            root = Path(temporary)
            source, output = root / "source", root / "rows"
            for part in ("s1", "s2"):
                (source / part / "FightScenes").mkdir(parents=True)
            fight = source / "s2/FightScenes/monk.json"
            fight.write_text('{"name":"Monk","possessive":"his","gender":"male","proper":false}', encoding="utf-8")
            counts = extract_fight_names(source, output)
            self.assertEqual(counts["Sorcery1/fight_names_append.csv.json"], 0)
            self.assertEqual(counts["Sorcery2/FightScenes/monk_names_append.csv.json"], 2)
            rows = json.loads((output / "Sorcery2/fight_names_append.csv.json").read_bytes())
            self.assertEqual([row["key"] for row in rows], ["Sorcery2.monk.name", "Sorcery2.monk.possessive"])

            (source / "common").mkdir()
            (source / "common/title.ktx").touch()
            (source / "common/background.ktx").touch()
            self.assertEqual(list_ui_textures(source), [{"texture": "common/title.ktx"}])
