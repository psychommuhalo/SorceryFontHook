import json
import unittest
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from compiler.packager import locale_compiler as compiler
from compiler.packager.locale_pak import build_locale_pak, read_locale_pak


ROOT = Path(__file__).resolve().parents[1]
ROUTE = "Sorcery1/FightScenes/duel_extract.csv.json"
KEY = "Sorcery1.duel.sentence"


class LocaleCompilerTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.source = self.root / "source"
        self.translations = self.root / "input"
        self.spec = ("fight", "s1", "FightScenes/duel.json", [ROUTE])
        self.file = self.source / "s1/FightScenes/duel.json"
        self.write(self.file, {"sentence": ["See ", {"cycle": [["you"]]}, " at ", {"tag": ["noon"]}]})
        self.write(self.translations / "模版句" / ROUTE, [
            dict(key=KEY + ".__template__", original="See ⟦Who:01⟧ at ⟦When:02⟧",
                 translation="⟦When:02⟧见⟦Who:01⟧", stage=1),
            dict(key=KEY + ".1.cycle.0.0", original="you", translation="你", stage=1),
            dict(key=KEY + ".3.tag.0", original="noon", translation="中午", stage=1),
        ])
        self.write(self.translations / "模版句/common/native_ui.json", [
            dict(key="ui.exact.1", original="Line\nTwo", translation="行\r\n二\t\\", stage=1),
            dict(key="ui.fmt.2", original="Item %d", translation="物品 %d", stage=1),
        ])

    def write(self, path, value):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(json.dumps(value).encode())

    def test_one_read_and_reordered_children(self):
        reads = Counter()
        read = Path.read_bytes

        def count(path):
            reads[path] += 1
            return read(path)

        with patch.object(compiler, "_documents", return_value=[self.spec]), patch.object(Path, "read_bytes", count):
            result = compiler.compile_locale(self.root, self.source, self.translations)
        self.assertEqual(reads[self.file], 1)
        self.assertEqual(max(reads.values()), 1)
        self.assertFalse((self.root / ".generated").exists())
        self.assertFalse(list(self.root.rglob("*.pkl")))
        self.assertLess(len(json.dumps(result.summary)), 5000)
        files = read_locale_pak(build_locale_pak(result.members))
        self.assertEqual(json.loads(files["s1/FightScenes/duel.json"])["sentence"],
                         [{"tag": ["中午"]}, "见", {"cycle": [["你"]]}])
        self.assertEqual(result.ui_strings_tsv.decode(),
                         "exact\tLine\\nTwo\t行\\r\\n二\\t\\\\\nformat\tItem %d\t物品 %d\n")

    def test_source_inventory_and_multiline_rows(self):
        specs = list(compiler._documents(ROOT))
        self.assertEqual(len(specs), 81)
        self.assertEqual(len({route for *_, routes in specs for route in routes}), 82)
        self.assertEqual(len({folder for _, folder, *_ in specs}), 5)
        rows = list(compiler._rows(ROOT / "utf8/模版句", "common/native_ui.json"))
        lines = compiler._tsv(rows, []).decode().splitlines()
        self.assertTrue(all(len(line.split("\t")) == 3 for line in lines))
        multiline = [row for row in rows if "\n" in row["original"] and row["stage"] > 0]
        self.assertGreaterEqual(len(multiline), 9)
        for row in multiline:
            self.assertIn(row["original"].replace("\n", "\\n"), [line.split("\t")[1] for line in lines])

    def test_clipped_255_char_body_template_compiles(self):
        nested = [" ", {"buildingBlock": "Aorthe"}, " pouch of sand"]
        node = {"condition": "c", "then": nested}
        for _ in range(9):
            node = {"condition": "c", "then": [], "otherwise": [node]}
        doc = {"buildingBlocks": {"loseanitem": [node]}, "stitches": {}}
        prefix = "s2.buildingBlocks.loseanitem" + ".0.otherwise" * 9 + ".0.then.0-3"
        full = prefix + ".root" + "-otherwise" * 9 + "-then.__body_template__"
        self.assertGreater(len(full), 255)
        clipped = full[:255]
        compiler._render(doc, "story", [dict(
            key=clipped, original=" ⟦Aorthe:01⟧ pouch of sand", translation="⟦Aorthe:01⟧一袋沙子", stage=1,
        )])
        self.assertEqual(nested, [" ", {"buildingBlock": "Aorthe"}, "一袋沙子"])

    def test_dice_route_options_keep_english(self):
        dice = {"action": "Dice", "userInfo": {"links": {
            "firstBid": {"player": ":opening:bid"},
            "defaultLines": {"AI": ":reply"},
            "win": ":victory:leave", "lose": ":defeat",
        }}}
        doc = {"stitches": {
            "tavern": {"content": [{"condition": "play", "then": [dice]}]},
            "opening": {"stitches": {"bid": {"content": [
                "The dice roll.", {"option": "Bid", "linkPath": ":raise_bid:again"},
            ]}}},
            "reply": {"content": [{"option": "Call"}]},
            "raise_bid": {"stitches": {"again": {"content": [
                {"condition": "rolling", "then": [{"divert": ":next_round"}]},
            ]}}},
            "next_round": {"content": [
                {"option": "Roll", "linkPath": ":victory:leave"}, {"divert": ":defeat"},
            ]},
            "how_to_play_dice": {"content": [{"option": "Learn"}]},
            "default_dice_play": {"content": [{"option": "Try again"}]},
            "victory": {"stitches": {"leave": {"content": [
                {"option": "Collect", "linkPath": ":after_game"},
            ]}}},
            "defeat": {"content": [{"option": "Pay", "linkPath": ":after_game"}]},
            "after_game": {"content": [{"option": "Leave"}]},
        }}
        cases = [
            ("opening/stitches/bid/content/0", "The dice roll.", "骰子滚动。", "骰子滚动。"),
            ("opening/stitches/bid/content/1/option", "Bid", "下注", "Bid"),
            ("reply/content/0/option", "Call", "跟注", "Call"),
            ("next_round/content/0/option", "Roll", "掷骰", "Roll"),
            ("how_to_play_dice/content/0/option", "Learn", "学习", "Learn"),
            ("default_dice_play/content/0/option", "Try again", "再试一次", "Try again"),
            ("victory/stitches/leave/content/0/option", "Collect", "收钱", "收钱"),
            ("defeat/content/0/option", "Pay", "付钱", "付钱"),
            ("after_game/content/0/option", "Leave", "离开", "离开"),
        ]
        compiler._render(doc, "story", [
            dict(key=f"/stitches/{path}", original=original, translation=translation, stage=1)
            for path, original, translation, _ in cases
        ])
        for path, _, _, expected in cases:
            with self.subTest(path=path):
                value = doc["stitches"]
                for part in path.split("/"):
                    value = value[int(part) if isinstance(value, list) else part]
                self.assertEqual(value, expected)
