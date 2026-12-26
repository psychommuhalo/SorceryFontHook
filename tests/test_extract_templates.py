import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from compiler.packager.locale_compiler import _rows, native_entries, resolve_native_key
from compiler.template_lab import extract_templates as extraction


class NativeExtractionTests(unittest.TestCase):
    def test_story_follows_diverts_keeps_stitches_together_and_places_blocks(self):
        doc = {
            "initial": "start",
            "stitches": {
                "unvisited": ["Fallback", {"buildingBlock": "shared"}],
                "later": ["Later", {"buildingBlock": "shared"}],
                "start": ["Start", {"divert": ":scene:begin"}],
                "scene": {"initial": "unlinked", "stitches": {
                    "unlinked": {"content": ["Unlinked"]},
                    "last": {"content": ["Last", {"divert": ":later"}]},
                    "begin": {"content": [
                        "Around ", {"buildingBlock": "local"}, ".", "<br>",
                        {"condition": {"get": "hidden"}, "default": "true",
                         "option": "Continue", "linkPath": "last"},
                        {"action": "Map", "userInfo": {"options": [
                            {"option": "Tower", "linkPath": ":later", "teleportChoice": True},
                        ]}},
                    ]},
                }},
            },
            "buildingBlocks": {"shared": ["Shared"], "local": ["Local"]},
        }
        rows = extraction.extract_rows(doc, "story", member="s3_stub/Sorcery3.json")
        self.assertEqual([row["original"] for row in rows], [
            "Start", "Around ⟦Local:01⟧.", "Local", "Continue", "Tower", "Last", "Unlinked",
            "Later⟦Shared:01⟧", "Fallback⟦Shared:01⟧", "Shared",
        ])
        self.assertTrue(all(20 <= len(row["context"].encode()) <= 40 for row in rows))
        self.assertTrue(rows[4]["key"].endswith("/userInfo/options/0/option@0:1"))

    def test_fight_order_parents_and_branch_leaves_use_native_content(self):
        def section(name):
            return {"plays": {"monsterLines": {"strong": [f"{name} monster"]},
                              "playerLines": {"strong": [f"{name} player"]}},
                    "formatStrings": [[f"{name} format ", {"cycle": ["up", "down"]}]]}

        sections = ("opening", "playerLeads", "monsterLeads", "playerDefends", "damageCaused", "monstersPlan")
        doc = {"possessive": "Orc's", "name": "Orc", "endText": {"victorious": "Win"},
               "weakeningText": {"enemyWeak": "Weak"}, "failingText": {"enemyFailing": "Fail"},
               "situations": {"opening": "raw metadata"},
               "situationContent": {name: section(name) for name in reversed(sections)}}
        rows = extraction.extract_rows(doc, "fight", member="s4/FightScenes/orc.json")
        expected = ["Orc", "Orc's"]
        for name in sections:
            expected.extend([f"{name} format ⟦Cycle:01⟧", "up", "down", f"{name} player", f"{name} monster"])
        self.assertEqual([row["original"] for row in rows], [*expected, "Weak", "Fail", "Win"])

    def test_folded_keys_are_unique_and_resolve_full_addresses(self):
        stem = "界" * 70
        stories = {stem + suffix: ["Line"] for suffix in ("a", "b")}
        doc = {"stitches": stories}
        member = "s3_stub/Sorcery3.json"
        entries = list(native_entries(doc, "story", member=member))
        keys = {e.row["key"] for e in entries}
        self.assertEqual(len(keys), 2)
        for entry in entries:
            key = entry.row["key"]
            self.assertIn("/~h", key)
            self.assertLessEqual(len(key.encode()), 180)
            self.assertEqual(resolve_native_key(doc, "story", key, member=member).path, entry.path)

    def test_story_paragraph_breaks_stay_outside_template_windows(self):
        doc = {"stitches": {"start": ["Before", " <BR /> <br> ", "After ", {"buildingBlock": "who"}, "."]}}
        entries = list(native_entries(doc, "story", member="s3_stub/Sorcery3.json"))
        self.assertEqual([(x.row["original"], x.start, x.end) for x in entries], [
            ("Before", 0, 1), ("After ⟦Who:01⟧.", 2, 5),
        ])

    def test_route_is_written_whole_and_rejects_oversize_without_changing_file(self):
        root = Path(__file__).resolve().parents[1] / ".generated"
        root.mkdir(exist_ok=True)
        route = "Sorcery3/Sorcery3.json"
        rows = [dict(key=f"key{i}", original="x" * 40, translation="", stage=0) for i in range(5)]
        with TemporaryDirectory(prefix="m7-routes-", dir=root) as temp, patch.object(extraction, "ROUTE_SIZE_LIMIT", 220):
            output = Path(temp)
            extraction._write_route(output, route, rows[:1])
            size = (output / route).stat().st_size
            with self.assertRaisesRegex(ValueError, route):
                extraction._write_route(output, route, rows)
            with patch.object(extraction, "ROUTE_SIZE_LIMIT", size), self.assertRaisesRegex(ValueError, route):
                extraction._write_route(output, route, rows[:1])
            self.assertEqual(list(output.rglob("*.json")), [output / route])
            self.assertEqual(list(_rows(output, route)), rows[:1])
