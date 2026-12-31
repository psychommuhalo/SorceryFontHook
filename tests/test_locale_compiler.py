import json
import unittest
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from compiler.packager import locale_compiler as compiler
from compiler.packager.locale_pak import build_locale_pak, read_locale_pak
from compiler.packager.template_core import at, has_untranslated_leaf, untranslated_english
from compiler.template_lab.extract_templates import extract_rows


ROOT = Path(__file__).resolve().parents[1]
CORPUS_SOURCE = ROOT / "localization/source"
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
            result = compiler.compile_locale(ROOT, self.source, self.translations)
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
        self.assertEqual(json.loads(result.ui_strings_json), {
            "schema": "sorcery-ui-strings/v1",
            "exact": {"Line\nTwo": "行\r\n二\t\\"},
            "format": {"Item %d": "物品 %d"},
        })
        self.assertEqual(result.qa_report, {"schema": "sorcery-locale-qa/v1", "issues": []})

    def test_qa_reports_independent_findings_without_rewriting_invalid_slots(self):
        member = "s1/FightScenes/duel.json"
        key = KEY + ".__template__"
        original = "See ⟦Who:01⟧ at ⟦When:02⟧"
        prefix = dict(member=member, route=ROUTE, key=key)
        cases = [
            ("⟦Who:01⟧在 [noon]", [
                dict(prefix, kind="missing_slots", missing=["⟦When:02⟧"]),
                dict(prefix, kind="mixed_fight_english"),
            ]),
            ("⟦Who:01⟧在⟦When:02⟧⟦Who:01⟧⟦Wrong:03⟧⟧", [
                dict(prefix, kind="invalid_slots", unknown=["⟦Wrong:03⟧"],
                     duplicate=["⟦Who:01⟧"], stray_brackets=True),
            ]),
        ]
        for text, expected in cases:
            with self.subTest(text=text):
                self.write(self.translations / "模版句" / ROUTE, [
                    dict(key=key, original=original, translation=text, stage=1),
                ])
                with patch.object(compiler, "_documents", return_value=[self.spec]):
                    result = compiler.compile_locale(ROOT, self.source, self.translations)
                self.assertEqual(result.qa_report["issues"], expected)
                self.assertEqual(json.loads(result.members[member]), json.loads(self.file.read_bytes()))

    def test_english_fight_template_keeps_written_leaves(self):
        member = "s1/FightScenes/duel.json"
        path = self.translations / "模版句" / ROUTE
        rows = list(compiler._rows(self.translations / "模版句", ROUTE))
        rows[0]["translation"] = "Look at ⟦When:02⟧ to see ⟦Who:01⟧"
        rows.append(dict(key=KEY + ".0", original="See ", translation="见", stage=1))
        self.write(path, rows)
        with patch.object(compiler, "_documents", return_value=[self.spec]):
            result = compiler.compile_locale(ROOT, self.source, self.translations)
        self.assertEqual(result.qa_report["issues"], [
            dict(member=member, route=ROUTE, key=rows[0]["key"], kind="untranslated_template"),
        ])
        self.assertEqual(json.loads(result.members[member])["sentence"],
                         ["见", {"cycle": [["你"]]}, " at ", {"tag": ["中午"]}])

    def test_mixed_fight_template_keeps_chinese_at_english_gap(self):
        member = "s1/FightScenes/duel.json"
        doc = json.loads(self.file.read_bytes())
        key = KEY + ".__template__"
        issues = compiler._render(doc, "fight", [
            dict(key=key, original="See ⟦Who:01⟧ at ⟦When:02⟧",
                 translation="See ⟦When:02⟧⟦Who:01⟧现身", stage=1, route=ROUTE),
            dict(key=KEY + ".0", original="See ", translation="看见", stage=1, route=ROUTE),
            dict(key=KEY + ".1.cycle.0.0", original="you", translation="你", stage=1, route=ROUTE),
        ], member=member)
        self.assertEqual(issues, [dict(member=member, route=ROUTE, key=key, kind="mixed_fight_english")])
        self.assertEqual(doc["sentence"], ["看见", {"tag": ["noon"]}, {"cycle": [["你"]]}, "现身"])

    def test_legacy_story_qa_reports_mixed_text_and_only_untranslated_slots(self):
        member, route = "s1_stub/Sorcery1.json", "Sorcery1/Sorcery1.csv.json"
        condition = {"condition": {"get": "internalEnglish"}, "then": ["an English leaf"],
                     "otherwise": ["汉字", "ZAP DOP"]}
        block = {"buildingBlock": "internalEnglish", "params": ["ignored English"]}
        body = ["Before ", condition, " after ", block]
        content = [body, "Spell list", "Shop"]
        doc = {"stitches": {"scene": {"content": content}}}
        key = "s1.stitches.scene.content.0.0-4.root.__body_template__"
        spell = "/stitches/scene/content/1"
        line = "/stitches/scene/content/2"
        issues = compiler._render(doc, "story", [
            dict(key=key, original="Before ⟦Condition:01⟧ after ⟦Block:02⟧",
                 translation="打开 gate ⟦Condition:01⟧，施放ZAP和DOP⟦Block:02⟧", stage=1, route=route),
            dict(key=spell, original="Spell list", translation="咒语ZAP、DOP [note]", stage=1, route=route),
            dict(key=line, original="Shop", translation="欢迎 shop", stage=1, route=route),
        ], member=member)
        self.assertEqual(issues, [
            dict(member=member, route=route, key=key, kind="mixed_story_english"),
            dict(member=member, route=route, key=line, kind="mixed_story_english"),
            dict(member=member, route=route, key=key, kind="untranslated_template_leaf", slots=["⟦Condition:01⟧"]),
        ])
        self.assertEqual(body, ["打开 gate ", condition, "，施放ZAP和DOP", block])
        self.assertEqual(content[1:], ["咒语ZAP、DOP [note]", "欢迎 shop"])

    def test_untranslated_english_ignores_markup_spells_and_roman_numerals(self):
        for text in ('<t title="English">ZAP DOP</t>[inline note]⟦Slot:01⟧', "  XIV ", "施放DOP"):
            with self.subTest(text=text):
                self.assertFalse(untranslated_english(text))
        for text in ("<i>visible English</i>[hidden 汉字]", "Chapter IV", "ZAP at dawn"):
            with self.subTest(text=text):
                self.assertTrue(untranslated_english(text))
        self.assertFalse(has_untranslated_leaf({"condition": "English predicate", "then": [
            "ZAP DOP", {"tag": ["PLAYER TEXT"]}, {"buildingBlock": "Internal name"},
        ]}))

    def test_silent_condition_and_call_stay_in_order_with_body_translation(self):
        condition = {"condition": {"buildingBlock": "predicate"},
                     "then": [{"doFuncs": [{"func": "Increment"}]}]}
        call = {"doFuncs": [{"buildingBlock": "check"}]}
        subject = {"buildingBlock": "subject"}
        body = ["Before ", condition, subject, call, " after."]
        doc = {"stitches": {"scene": {"content": body}}}
        issues = compiler._render(doc, "story", [dict(
            key="s1.stitches.scene.content.0-5.root.__body_template__",
            original="Before ⟦Subject:01⟧ after.", translation="在⟦Subject:01⟧之后。", stage=1,
        )])
        self.assertEqual(issues, [])
        self.assertEqual(body, ["在", condition, subject, call, "之后。"])

    def test_body_reordering_preserves_effect_order(self):
        first = {"doFuncs": [{"buildingBlock": "first"}]}
        second = {"buildingBlock": "second"}
        body = [first, " then ", second]
        doc = {"stitches": {"scene": {"content": body}}}
        key = "s1.stitches.scene.content.0-3.root.__body_template__"
        issues = compiler._render(doc, "story", [dict(
            key=key, original="⟦First:01⟧ then ⟦Second:02⟧",
            translation="⟦Second:02⟧在⟦First:01⟧前", stage=1,
        )])
        self.assertEqual(issues, [dict(member=None, route=None, key=key, kind="effect_conflict")])
        self.assertEqual(body, [first, " then ", second])

    def test_glue_uses_rendered_conditions_and_keeps_meaningful_spaces(self):
        condition = {"condition": {"buildingBlock": "predicate", "params": {"name": "internal"}},
                     "then": ["左"], "otherwise": ["右"]}
        stage_direction = [condition, " ", "前进", " ", {"tag": ["NPC"]}]
        doc = {"stitches": {"scene": {"content": [stage_direction, "Drop", "Keep"]}}}
        compiler._render(doc, "story", [
            dict(key="/stitches/scene/content/1", original="Drop", translation=" ", stage=1),
            dict(key="/stitches/scene/content/2", original="Keep", translation=" 保留 空格 ", stage=1),
        ])
        self.assertEqual(stage_direction, [condition, "前进", {"tag": ["NPC"]}])
        self.assertEqual(doc["stitches"]["scene"]["content"][1:], ["", " 保留 空格 "])

    def test_glue_removes_chinese_slot_gaps_after_template_rewrite(self):
        doc = json.loads(self.file.read_bytes())
        rows = list(compiler._rows(self.translations / "模版句", ROUTE))
        rows[0]["translation"] = "⟦When:02⟧ 正如<i>你 </i>在改变， ⟦Who:01⟧ 。"
        self.assertEqual(compiler._render(doc, "fight", rows), [])
        self.assertEqual(doc["sentence"], [
            {"tag": ["中午"]}, "正如<i>你</i>在改变，", {"cycle": [["你"]]}, "。",
        ])

    def test_glue_handles_standalone_nodes_and_preserves_word_and_art_spacing(self):
        block = {"buildingBlock": "hero", "params": {"name": "<i>键 </i>"}}
        tag = {"tag": ["The monster"]}
        condition = {"condition": "check", "then": "<i>已非昔日之身 </i>。"}
        body = [" ", block, "  ", tag, "\xa0", condition, " 向前\xa0", {"sequence": ["走"]}]
        compiler._glue(body)
        self.assertEqual(body, [block, tag, condition, "向前", {"sequence": ["走"]}])
        self.assertEqual(condition["then"], "<i>已非昔日之身</i>。")
        self.assertEqual(block["params"]["name"], "<i>键 </i>")
        for sentence in (["Hello ", block, " ", tag, " world"], ["使用 Pray ", block, "按钮  ", tag],
                         ["使用 ", {"cycle": ["Pray"]}, " 按钮"], ["使用 Pray", " ", block, "按钮"],
                         ["Hello", " ", tag, " world", "<br>", "中文"], ["前进", "\n", tag],
                         ["<i>末  日  降  临</i>  ", tag, "  背  对  着  小  屋"], ["使用 <i>Pray</i> 按钮"],
                         ["甲 <br>乙", "<i>词  </i>", "你 <i> 在</i>"], ["<i>English </i>text"]):
            with self.subTest(sentence=sentence):
                original = list(sentence)
                compiler._glue(sentence)
                self.assertEqual(sentence, original)

    def test_glue_cleans_inline_text_without_touching_attributes_or_routes(self):
        choice = {"option": "<i>词 </i>", "linkPath": ":<i>词 </i>"}
        text = "你 <i>在</i> 家，<i title='甲 乙 > 丙'>你 </i>在这里。"
        body = [text, choice]
        compiler._glue(body)
        self.assertEqual(body, ["你<i>在</i>家，<i title='甲 乙 > 丙'>你</i>在这里。",
                                {"option": "<i>词</i>", "linkPath": ":<i>词 </i>"}])

    def test_glue_preserves_independent_cycle_arms(self):
        cycle = {"cycle": ["<i>词 </i>", " ", {"buildingBlock": "hero"}, " 再见"]}
        compiler._glue([cycle])
        self.assertEqual(cycle["cycle"], ["<i>词</i>", " ", {"buildingBlock": "hero"}, " 再见"])

    def test_story_ranges_are_reencoded_as_utf8_byte_offsets(self):
        member = "s1/Sorcery1.json"
        first = b'{"content": ["One"]}'
        second = b'{"content": ["Two"]}'
        spec = ("story", "s1", "Sorcery1.json", [ROUTE])
        self.write(self.source / member, {"indexed-content": {
            "ranges": {"first": f"0 {len(first)}", "second": f"{len(first)} {len(second)}"},
            "version": 1,
        }})
        self.source.joinpath(member).with_suffix(".inkcontent").write_bytes(first + second)
        self.write(self.translations / "模版句" / ROUTE, [
            dict(key="L0_0", original="One", translation="第一段", stage=1),
            dict(key="L1_0", original="Two", translation="第二段", stage=1),
        ])
        with patch.object(compiler, "_documents", return_value=[spec]):
            members = compiler.compile_locale(ROOT, self.source, self.translations).members
        first = '{"content":["第一段"]}'.encode()
        second = '{"content":["第二段"]}'.encode()
        self.assertEqual(members["s1/Sorcery1.inkcontent"], first + second)
        self.assertEqual(json.loads(members[member])["indexed-content"], {
            "ranges": {"first": f"0 {len(first)}", "second": f"{len(first)} {len(second)}"},
            "version": 1,
        })

    def test_credits_replaces_only_translated_html_block_contents(self):
        source = ('<!doctype html>\n<div><h2 class="title">Credits</h2>\n'
                  '<p>This &amp; <em>that</em>.<br/>\nEnd</p><h3>Names</h3></div>')
        result = compiler._credits(source.encode(), [
            dict(key="block.000", original="Credits", translation="制作人员", stage=1),
            dict(key="block.001", original="This &amp; <em>that</em>.<br/>\nEnd",
                 translation="这些和<em>那些</em>。<br/>\n结束", stage=1),
            dict(key="block.002", original="Names", translation="姓名", stage=0),
        ])
        self.assertEqual(result.decode(), '<!doctype html>\n<div><h2 class="title">制作人员</h2>\n'
                         '<p>这些和<em>那些</em>。<br/>\n结束</p><h3>Names</h3></div>')

    def test_corpus_qa_counts(self):
        if not CORPUS_SOURCE.is_dir():
            self.skipTest("requires localization/source")
        result = compiler.compile_locale(ROOT, CORPUS_SOURCE, ROOT / "utf8")
        issues = result.qa_report["issues"]
        self.assertEqual(result.qa_report["schema"], "sorcery-locale-qa/v1")
        self.assertEqual(Counter(issue["kind"] for issue in issues), {
            "missing_slots": 3, "mixed_fight_english": 13,
            "untranslated_template": 43, "mixed_story_english": 39, "untranslated_template_leaf": 30,
        })
        self.assertEqual({token for issue in issues for token in issue.get("missing", [])},
                         {"⟦Anyone:01⟧", "⟦She:02⟧", "⟦TheMonster:01⟧"})

        # Read back the literal spans of the 12 rewritten mixed templates and the two
        # English tutorial templates whose direct translations had been overwritten.
        cases = {
            "s1/FightScenes/manticore.json": [
                ("opening.plays.monsterLines.strong.0.0", "最后一刻"),
            ],
            "s1/FightScenes/sightmaster-tutorial.json": [
                ("monstersPlan.plays.monsterLines.strong.0.0.0.sequence.0", "要是你能全力攻击"),
                ("monstersPlan.plays.monsterLines.defend.0.0.0.sequence.0", "要选择轻微攻击"),
                ("monstersPlan.plays.monsterLines.dodge.0.0.0.sequence.1", "士长示意道"),
            ],
            "s2/FightScenes/beggar_tutorial.json": [
                ("monstersPlan.plays.monsterLines.strong.0.0.0.sequence.0", "你最好乖乖举起拳头"),
                ("monstersPlan.plays.monsterLines.strong.0.0.0.sequence.1", "恶狠狠地说道"),
                ("monstersPlan.plays.monsterLines.dodge.0.0.0.sequence.0.2.otherwise", "通过将你的角色向右拉动"),
                ("playerLeads.plays.monsterLines.dodge.0.0.3.sequence.0", "压倒一次弱攻轻而易举"),
            ],
            "s2/FightScenes/loopable_goblin.json": [
                ("playerDefends.plays.monsterLines.weak.0.0.7.otherwise", "你把它"),
                ("playerDefends.formatStrings.1.0.0.2.random.1", "防守姿态"),
                ("playerLeads.plays.monsterLines.weak.0.0", "那"),
                ("monsterLeads.formatStrings.0.0.0", "随后"),
            ],
            "s2/FightScenes/mantis_man.json": [
                ("playerLeads.plays.monsterLines.strong.0.0", "正向你"),
                ("damageCaused.plays.playerLines.weak.1.0", "紧接着便"),
            ],
        }
        for member, windows in cases.items():
            doc = json.loads(result.members[member])
            for path, expected in windows:
                with self.subTest(member=member, path=path):
                    span = at(doc["situationContent"], path.split("."))
                    literals = [leaf for leaf in span if type(leaf) is str]
                    self.assertTrue(any(expected in leaf for leaf in literals), span)
                    self.assertFalse(any(untranslated_english(leaf) for leaf in literals), span)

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

    def test_compiler_selects_legacy_volumes_from_configured_containers(self):
        config = {
            "containers": ["common", "s3_stub"],
            "documents": [[0, "story", 1, "Sorcery3.json"]],
            "translation_paths": [ROUTE],
            "native_volumes": {"1": {}, "3": {}},
        }
        result = ({}, [], [], [])
        native_spec = ("fight", "s1/FightScenes/duel.json", "Sorcery1/FightScenes/duel.json")
        with (patch.object(compiler, "_source_config", return_value=config),
              patch.object(compiler, "_compile", return_value=result) as legacy_compile,
              patch.object(compiler, "native_documents", return_value=[native_spec]) as native_documents,
              patch.object(compiler, "_compile_native", return_value=result) as native_compile):
            compiler.compile_locale(ROOT, self.source, self.translations, volumes=(1, 3))
        legacy_compile.assert_called_once_with(
            self.source, self.translations / "模版句", ("story", "s3_stub", "Sorcery3.json", [ROUTE]))
        native_documents.assert_called_once_with(ROOT, self.source, volumes=[1])
        native_compile.assert_called_once_with(self.source, self.translations / "模版句", native_spec)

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
        self.assertEqual(nested, [{"buildingBlock": "Aorthe"}, "一袋沙子"])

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

    def test_native_branch_writeback_reorders_template_and_keeps_choice_metadata(self):
        member = "s3_stub/Sorcery3.json"
        choices = {"option": "Tower", "linkPath": ":tower", "default": "true",
                   "teleportChoice": True, "condition": {"get": "can_teleport"}}
        body = ["See ", {"cycle": ["a falcon", "a crow"]}, " by ", {"random": ["the tower"]}, ".", choices]
        doc = {"initial": "start", "stitches": {"start": body}}
        translations = {
            "See ⟦Cycle:01⟧ by ⟦Random:02⟧.": "⟦Random:02⟧看见⟦Cycle:01⟧。",
            "a falcon": "猎鹰", "a crow": "乌鸦", "the tower": "塔边", "Tower": "去塔楼",
        }
        rows = extract_rows(doc, "story", member=member)
        for row in rows:
            row.update(translation=translations[row["original"]], stage=1)
        findings = compiler._render_native(doc, "story", rows, member=member, route="Sorcery3/Sorcery3.json")
        self.assertEqual(findings, [])
        self.assertEqual(body, [{"random": ["塔边"]}, "看见", {"cycle": ["猎鹰", "乌鸦"]}, "。", {
            "option": "去塔楼", "linkPath": ":tower", "default": "true", "teleportChoice": True,
            "condition": {"get": "can_teleport"},
        }])

    def test_native_english_template_keeps_written_leaves(self):
        member, route = "s3_stub/Sorcery3.json", "Sorcery3/Sorcery3.json"
        body = ["See ", {"cycle": ["left"]}, " near ", {"random": ["right"]}]
        doc = {"initial": "start", "stitches": {"start": body}}
        rows = extract_rows(doc, "story", member=member)
        translations = {
            "See ⟦Cycle:01⟧ near ⟦Random:02⟧": "Look for ⟦Random:02⟧ beside ⟦Cycle:01⟧",
            "left": "左", "right": "右",
        }
        for row in rows:
            row.update(translation=translations[row["original"]], stage=1)
        findings = compiler._render_native(doc, "story", rows, member=member, route=route)
        self.assertEqual(findings, [
            dict(member=member, route=route, key=rows[0]["key"], kind="untranslated_template"),
        ])
        self.assertEqual(body, ["See ", {"cycle": ["左"]}, " near ", {"random": ["右"]}])

    def test_native_qa_checks_reordered_slots_after_writing_leaves(self):
        member, route = "s3_stub/Sorcery3.json", "Sorcery3/Sorcery3.json"
        choice = {"option": "Cast", "linkPath": ":tower"}
        body = ["See ", {"cycle": ["some English", "ZAP DOP"]}, " near ",
                {"random": ["still in English"]}, choice]
        doc = {"initial": "start", "stitches": {"start": body}}
        rows = extract_rows(doc, "story", member=member)
        translations = {
            "See ⟦Cycle:01⟧ near ⟦Random:02⟧": "从⟦Random:02⟧看向 gate ⟦Cycle:01⟧",
            "some English": "往下", "Cast": "施放ZAP和DOP",
        }
        for row in rows:
            if row["original"] in translations:
                row.update(translation=translations[row["original"]], stage=1)
        findings = compiler._render_native(doc, "story", rows, member=member, route=route)
        prefix = dict(member=member, route=route, key=rows[0]["key"])
        self.assertEqual(findings, [
            dict(prefix, kind="mixed_story_english"),
            dict(prefix, kind="untranslated_template_leaf", slots=["⟦Random:02⟧"]),
        ])
        self.assertEqual(body, ["从", {"random": ["still in English"]}, "看向 gate ", {"cycle": ["往下", "ZAP DOP"]}, choice])
        self.assertEqual(choice["option"], "施放ZAP和DOP")

    def test_native_effectful_slots_cannot_move_across_other_slots(self):
        member = "s3_stub/Sorcery3.json"
        block = {"buildingBlock": "tick", "params": {}}
        body = ["Now ", {"cycle": ["one", "two"]}, " then ", block]
        doc = {"initial": "start", "stitches": {"start": body}}
        rows = extract_rows(doc, "story", member=member)
        rows[0].update(translation="⟦Tick:02⟧之后⟦Cycle:01⟧", stage=1)
        findings = compiler._render_native(doc, "story", rows, member=member, route="Sorcery3/Sorcery3.json")
        self.assertEqual([issue["kind"] for issue in findings], ["effect_conflict"])
        self.assertEqual(body, ["Now ", {"cycle": ["one", "two"]}, " then ", block])
