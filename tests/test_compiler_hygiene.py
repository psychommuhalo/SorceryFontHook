import importlib
import json
from pathlib import Path
import pkgutil
from tempfile import TemporaryDirectory
import unittest
from zipfile import ZIP_DEFLATED, ZipFile

import compiler
from compiler.packager.locale_compiler import _render
from compiler.packager.locale_update_package import write_locale_zip
from compiler.template_lab.extras_extract import (
    _missing_inventory_fields, extract_extras, extract_fight_names, list_ui_textures,
)
from tests.obb_test_helper import pack_obb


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

    def test_archive_extras_compile_into_the_original_fields(self):
        fight = {"name": "Goblin", "possessive": "Goblin's", "proper": False,
                 "text": [{"tag": ["the monster's"]}, "的剑"]}
        book = {"pages": [{"name": "ZAP", "summary": "Create lightning"}]}
        inventory = {"categories": {"food": {"name": "Rations", "items": [
            {"name": "One meal", "usebutton": {"label": "Eat"}},
        ]}}}
        archives = {
            "common": {"spellBook.json": book},
            "s1_stub": {"inventory.json": inventory},
            "s1": {"FightScenes/goblin.json": fight, "other.json": {"name": "Other"}},
            "s2": {"FightScenes/combat-ai-defs.json": {}},
        }
        with TemporaryDirectory() as temporary:
            root = Path(temporary)
            for archive, documents in archives.items():
                entries = []
                for name, document in documents.items():
                    path = root / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(json.dumps(document), encoding="utf-8")
                    entries.append(dict(name=name, original_name=name, is_compressed=True))
                pack_obb(root, {"extracted_files": entries}, root / f"{archive}.obb")

            output = root / "rows"
            counts = extract_fight_names(root / "absent", output, obb_dir=root)
            self.assertEqual(counts["Sorcery1/fight_names_append.csv.json"], 2)
            self.assertEqual(counts["Sorcery2/fight_names_append.csv.json"], 0)
            extract_extras(root / "absent", output, volumes=(1,), obb_dir=root)
            cases = [
                ("Sorcery1/FightScenes/goblin_names_append.csv.json", "fight", fight,
                 {"Sorcery1.goblin.name": "地精", "Sorcery1.goblin.possessive": "地精"}),
                ("common/spellbook_summaries_append.csv.json", "spellbook", book, {"ZAP_summary": "召唤闪电"}),
                ("Sorcery1/inventory_s1_extras_append.csv.json", "catalog", inventory,
                 {"_category_food": "口粮", "One meal_useLabel": "食用"}),
            ]
            for route, adapter, document, translations in cases:
                rows = json.loads((output / route).read_bytes())
                self.assertCountEqual([row["key"] for row in rows], translations)
                for row in rows:
                    row.update(stage=1, translation=translations[row["key"]])
                self.assertEqual(_render(document, adapter, rows), [])
            self.assertIs(fight["proper"], True)
            self.assertEqual(fight["name"], "地精")
            self.assertEqual(fight["possessive"] + fight["text"][1], "地精的剑")
            self.assertEqual(book["pages"][0]["summary"], "召唤闪电")
            food = inventory["categories"]["food"]
            self.assertEqual(food["name"], "口粮")
            self.assertEqual(food["items"][0]["usebutton"]["label"], "食用")

    def test_duplicate_inventory_labels_resolve_by_physical_address(self):
        items = [{"name": "Order", "usebutton": {"label": "Clue"}} for _ in range(2)]
        inventory = {"categories": {"clues": {"items": items}}}
        pointer = "/categories/clues/items/1/usebutton/label"
        known = {("Order", "Order"), ("/categories/clues/items/1/name", "Order")}
        labels = [(key, value) for key, value, _ in _missing_inventory_fields(inventory, known) if value]
        self.assertEqual(labels, [("Order_useLabel", "Clue"), (pointer, "Clue")])
        known.add((pointer, "Clue"))
        self.assertEqual([key for key, value, _ in _missing_inventory_fields(inventory, known) if value],
                         ["Order_useLabel"])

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
