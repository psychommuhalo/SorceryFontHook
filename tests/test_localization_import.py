import json
import tempfile
import unittest
from pathlib import Path

from packages.packager.apply import _resolve_import_changes, pack_obb, read_obb, run_import

from packages.packager.core import (
    ImportValidationError,
    TranslationRow,
    TranslationSnapshot,
    canonical_pointer,
    load_translation_snapshot,
    load_translation_rows,
    resolve_pointer,
)
from packages.template_lab.extras_extract import extract_extras, extract_fight_names


class LocalizationImportTests(unittest.TestCase):
    def test_translation_rows_preserve_exact_strings_and_identity(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            path = root / "Sorcery1" / "rows.json"
            path.parent.mkdir()
            path.write_text(
                json.dumps(
                    [{"key": "k", "original": " A\n", "translation": "甲 ", "stage": 3}],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            rows = load_translation_rows(root)

            self.assertEqual(rows[0].identity, ("Sorcery1/rows.json", "k"))
            self.assertEqual(rows[0].exact_identity, ("Sorcery1/rows.json", "k", " A\n"))
            self.assertEqual(rows[0].original, " A\n")
            self.assertEqual(rows[0].translation, "甲 ")

    def test_translation_rows_preserve_all_three_publication_states(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            (root / "rows.json").write_text(
                json.dumps(
                    [
                        {"key": "draft", "original": "a", "translation": "  ", "stage": 0},
                        {"key": "delete", "original": "b", "translation": "", "stage": 3},
                        {"key": "text", "original": "c", "translation": "译文", "stage": 9},
                    ],
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            rows = {row.key: row for row in load_translation_rows(root)}

            self.assertEqual((rows["draft"].translation, rows["draft"].stage), ("  ", 0))
            self.assertEqual((rows["delete"].translation, rows["delete"].stage), ("", 3))
            self.assertEqual((rows["text"].translation, rows["text"].stage), ("译文", 9))

    def test_snapshot_rejects_published_pure_whitespace_without_breaking_legacy_loader(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            (root / "rows.json").write_text(
                json.dumps([{"key": "k", "original": "x", "translation": " \t\n", "stage": 1}]),
                encoding="utf-8",
            )

            self.assertEqual(load_translation_rows(root)[0].translation, "")
            with self.assertRaisesRegex(ImportValidationError, "published pure whitespace"):
                load_translation_snapshot(root, allowlist=("rows.json",))

    def test_translation_snapshot_enforces_allowlist_and_has_canonical_digest(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            first = root / "Sorcery1" / "FightScenes" / "one_extract.csv.json"
            second = root / "Sorcery1" / "Sorcery1_trans.json.json"
            first.parent.mkdir(parents=True)
            first.write_text(
                json.dumps([{"key": "b", "original": "B", "translation": "乙", "stage": 3}]),
                encoding="utf-8",
            )
            second.write_text(
                json.dumps([{"key": "a", "original": "A", "translation": "甲", "stage": 1}]),
                encoding="utf-8",
            )
            allowlist = (
                "Sorcery1/FightScenes/one_extract.csv.json",
                "Sorcery1/Sorcery1_trans.json.json",
            )

            snapshot = load_translation_snapshot(root, allowlist=allowlist)

            self.assertIsInstance(snapshot, TranslationSnapshot)
            self.assertEqual(snapshot.relative_paths, allowlist)
            self.assertEqual([row.key for row in snapshot.rows], ["b", "a"])
            self.assertRegex(snapshot.canonical_sha256, r"^[0-9a-f]{64}$")
            self.assertEqual(snapshot, load_translation_snapshot(root, allowlist=reversed(allowlist)))

            first_rows = [
                {"key": "same", "original": "first", "translation": "一", "stage": 1},
                {"key": "same", "original": "second", "translation": "二", "stage": 1},
            ]
            first.write_text(json.dumps(first_rows), encoding="utf-8")
            ordered = load_translation_snapshot(root, allowlist=allowlist)
            first.write_text(json.dumps(list(reversed(first_rows))), encoding="utf-8")
            reordered = load_translation_snapshot(root, allowlist=allowlist)
            self.assertEqual(ordered.canonical_sha256, reordered.canonical_sha256)

            (root / "extra.json").write_text("[]", encoding="utf-8")
            with self.assertRaisesRegex(ImportValidationError, "extra JSON"):
                load_translation_snapshot(root, allowlist=allowlist)
            (root / "extra.json").unlink()
            first.unlink()
            with self.assertRaisesRegex(ImportValidationError, "missing JSON"):
                load_translation_snapshot(root, allowlist=allowlist)

    def test_translation_rows_reject_unknown_fields_and_boolean_stage(self):
        for row, message in (
            ({"key": "k", "original": "x", "translation": "y", "stage": 1, "typo": 2}, "unknown fields"),
            ({"key": "k", "original": "x", "translation": "y", "stage": True}, "stage"),
        ):
            with self.subTest(row=row), tempfile.TemporaryDirectory() as temp_dir:
                root = Path(temp_dir)
                (root / "rows.json").write_text(json.dumps([row]), encoding="utf-8")
                with self.assertRaisesRegex(ImportValidationError, message):
                    load_translation_rows(root)

    def test_canonical_rfc6901_pointer_round_trip(self):
        document = {"a/b": {"~key": ["value"]}}
        pointer = canonical_pointer(("a/b", "~key", 0))
        self.assertEqual(pointer, "/a~1b/~0key/0")
        self.assertEqual(resolve_pointer(document, pointer), "value")
        for invalid in ("a", "/a~2b", "/items/01", "/items/-"):
            with self.subTest(pointer=invalid):
                with self.assertRaises(ImportValidationError):
                    resolve_pointer({"items": ["x", "y"]}, invalid)

    def test_import_resolves_all_source_adapter_shapes(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            self._write_fixture_tree(translations, sources, obbs)

            _, changes, _ = _resolve_import_changes(load_translation_rows(translations), sources)
            pointers = {(document, change.original): change.pointer
                        for document, items in changes.items() for change in items}

            self.assertEqual(pointers[("s1-reference", "hello")], "/stitches/intro/content/0")
            self.assertEqual(pointers[("s1-reference", "yes")], "/stitches/intro/content/1/then/0")
            self.assertEqual(pointers[("s1-reference", "one")], "/buildingBlocks/greet/0/cycle/1/0")
            self.assertEqual(pointers[("s2-reference", "one")], "/buildingBlocks/greet/0/cycle/1/0")
            self.assertEqual(pointers[("s1-fight-test", "hit")], "/situationContent/opening/plays/playerLines/strong/0/0")
            self.assertEqual(pointers[("common-spellbook", "focus")], "/pages/1/requirements")
            self.assertEqual(pointers[("common-spirits", "ape")], "/spirits/Ape")
            self.assertEqual(pointers[("s1-inventory", "eat")], "/categories/food/items/0/usebutton/resultText")

    def test_original_is_only_an_exact_sentinel(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            self._write_fixture_tree(translations, sources, obbs)
            path = translations / "Sorcery1" / "story.json"
            rows = json.loads(path.read_text(encoding="utf-8"))
            rows[0]["original"] = "same text with different spacing "
            path.write_text(json.dumps(rows), encoding="utf-8")

            with self.assertRaisesRegex(ImportValidationError, "original mismatch"):
                _resolve_import_changes(load_translation_rows(translations), sources)

    def test_inventory_use_label_uses_exact_companion_to_disambiguate(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            sources = Path(temp_dir)
            path = sources / "s2_stub" / "inventory.json"
            path.parent.mkdir()
            items = [
                {"name": "Note", "usebutton": {"label": "Read", "resultText": "First"}},
                {"name": "Note", "usebutton": {"label": "Read", "resultText": "Second"}},
            ]
            path.write_text(json.dumps({"categories": {"clues": {"name": "Clues", "items": items}}}),
                            encoding="utf-8")
            route = "Sorcery2/inventory_s2.csv.json"
            label = TranslationRow(route, "Note_useLabel", "Read", "Read in Chinese", 3)
            with self.assertRaisesRegex(ImportValidationError, "not unique"):
                _resolve_import_changes([label], sources)
            companion = TranslationRow(route, "Note_resultText", "Second", "", 0)
            _, changes, _ = _resolve_import_changes([label, companion], sources)
            self.assertEqual(changes["s2-inventory"][0].pointer, "/categories/clues/items/1/usebutton/label")
            with self.assertRaisesRegex(ImportValidationError, "original mismatch"):
                _resolve_import_changes(
                    [TranslationRow(route, "_category_clues", "clues", "Clues in Chinese", 3)], sources
                )

    def test_extract_fight_names_round_trips_through_obb_import(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            sources, extracted, obbs = root / "unpacked", root / "extracted", root / "obbs"
            scene = {"name": "Wolf", "possessive": "Wolf's", "gender": "neuter", "proper": "false",
                     "situationContent": {"name": "Opponent"}}
            no_proper = {key: value for key, value in scene.items() if key != "proper"}
            combat_ai = {"name": None, "possessive": "Unused"}
            fixture = {
                "s1": {
                    "FightScenes/named.json": scene,
                    "FightScenes/draft.json": no_proper,
                    "FightScenes/combat-ai-defs.json": combat_ai,
                    "settings.json": {"flag": True},
                },
                "s2": {
                    "FightScenes/possessive.json": no_proper,
                    "FightScenes/same.json": scene,
                    "FightScenes/cleared.json": scene,
                    "FightScenes/spaced.json": scene,
                    "FightScenes/other.json": scene,
                    "FightScenes/combat-ai-defs.json": combat_ai,
                },
            }
            self._pack_fixture_obbs(sources, obbs, fixture)
            counts = extract_fight_names(sources, extracted)
            self.assertEqual(len(counts), 9)
            updates = {
                "named": ("name", "狼", 3),
                "draft": ("name", "草稿", 0),
                "possessive": ("possessive", "狼的", 1),
                "same": ("name", "Wolf", 3),
                "cleared": ("name", "", 3),
                "spaced": ("name", " ", 0),
                "other": ("situationContent.name", "对手", 3),
            }
            translations = root / "translations"
            for part, total in ((1, 4), (2, 10)):
                volume = f"Sorcery{part}"
                summary_route = f"{volume}/fight_names_append.csv.json"
                self.assertEqual(counts[summary_route], total)
                all_rows = []
                for route in sorted(counts):
                    if not route.startswith(f"{volume}/FightScenes/"):
                        continue
                    stem = Path(route).name.removesuffix("_names_append.csv.json")
                    self.assertEqual(counts[route], 2)
                    rows = json.loads((extracted / route).read_bytes())
                    for row, field in zip(rows, ("name", "possessive"), strict=True):
                        self.assertEqual(row["key"], f"{volume}.{stem}.{field}")
                        self.assertEqual((row["original"], row["translation"], row["stage"]), (scene[field], "", 0))
                        self.assertIn(f"s{part}/FightScenes/{stem}.json /{field}", row["context"])
                        self.assertIn('gender="neuter"', row["context"])
                        proper = "null" if stem in ("draft", "possessive") else '"false"'
                        self.assertIn(f"proper={proper}", row["context"])
                    all_rows.extend(dict(row) for row in rows)
                    field, translation, stage = updates[stem]
                    key = f"{volume}.{stem}.{field}"
                    if stem == "other":
                        rows.append({"key": key, "original": "Opponent"})
                    next(row for row in rows if row["key"] == key).update(translation=translation, stage=stage)
                    destination = translations / volume / "FightScenes" / f"{stem}_extract.csv.json"
                    destination.parent.mkdir(parents=True, exist_ok=True)
                    destination.write_text(json.dumps(rows), encoding="utf-8")
                self.assertEqual(json.loads((extracted / summary_route).read_bytes()), all_rows)

            output = root / "installed"
            run_import(translations, sources, obbs, output)
            s1 = read_obb(output / "s1.localized.obb")
            s2 = read_obb(output / "s2.localized.obb")
            self.assertEqual(json.loads(s1["FightScenes/named.json"]), {**scene, "name": "狼", "proper": True})
            self.assertEqual(json.loads(s2["FightScenes/possessive.json"]),
                             {**no_proper, "possessive": "狼的", "proper": True})
            self.assertEqual(json.loads(s2["FightScenes/cleared.json"]), {**scene, "name": ""})
            self.assertEqual(json.loads(s2["FightScenes/spaced.json"]), {**scene, "name": " "})
            self.assertEqual(json.loads(s2["FightScenes/other.json"]),
                             {**scene, "situationContent": {"name": "对手"}})
            self.assertEqual(s1["settings.json"], b'{"flag":true}')
            for part, packed, unchanged in ((1, s1, "draft"), (2, s2, "same")):
                originals = read_obb(obbs / f"s{part}.obb")
                for stem in (unchanged, "combat-ai-defs"):
                    entry = f"FightScenes/{stem}.json"
                    self.assertEqual(packed[entry], originals[entry])

    def test_extract_extras_round_trips_json_and_credits_in_obb(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            sources, extracted, obbs = root / "unpacked", root / "extracted", root / "obbs"
            credits = (
                b'<head><link rel="stylesheet" href="credits.css"/></head>\r\n'
                b'<!-- <p>ignored</p> -->\r\n<h2>Credits</h2><p/><p> </p>\r\n'
                b'<p class="people">Hello <a href="people.html"><b>team</b></a><br/>!</p>\r\n'
                b'<h3>Thanks</h3>'
            )
            opponent = {"name": "Player", "thinkingWords": ["Hmm"], "visuals": {"image": "player"}}
            inventory = {
                "food": {"name": "Food", "items": [{"name": "Meal", "usebutton": {"label": "Eat"}}]},
                "spellbook": {"name": "Magic", "items": [{"name": "Spellbook", "variable": "spellbook"}]},
            }
            clue_name = "The Order of the Lines"
            clues = [
                {"name": clue_name, "variable": "know_order_rule", "usebutton": {
                    "label": "Clue", "resultText": "The lines were given out from the highest Noble to the lowest.",
                }},
                {"name": clue_name, "variable": "know_exact_order", "usebutton": {
                    "label": "Clue", "resultText": "The first line was given to Lord Theetah.",
                }},
            ]
            fixture = {
                "common": {
                    "diceHelpText.json": {"title": "Rules", "body": "Roll the dice"},
                    "monk.json": opponent,
                    "spellBook.json": {"pages": [
                        {"name": "preface", "bodyText": "Intro"},
                        {"name": "ZAP", "description": "Long description", "summary": "Lightning"},
                    ]},
                },
                "s1_stub": {"inventory.json": {"categories": inventory}},
                "s2_stub": {
                    **dict.fromkeys(
                        ("beggarGirl.json", "creature.json", "flanker.json", "innkeeper.json",
                         "oldMan.json", "redEye.json", "sailor.json"), opponent
                    ),
                    "savesummary.json": {
                        "inventory-summary": [{"label": "key", "plural": "keys", "category": "key_id"}],
                        "event-summary": [{"event": "met the monk", "variable": "event_id"}],
                    },
                    "timeRewind.json": {
                        "mapLocationsToRewindTo": [{"label": "Bridge", "mapRef": "bridge_id"}],
                        "rewindTexts": ["rewind_id"],
                    },
                    "inventory.json": {"categories": {**inventory, "clues": {"name": "Clues", "items": clues}}},
                },
                "s1": {"credits.html": credits, "credits.css": b"p { color: red }"},
                "s2": {"credits.html": credits, "credits.css": b"p { color: blue }"},
            }
            self._pack_fixture_obbs(sources, obbs, fixture)

            counts = extract_extras(sources, extracted)
            self.assertEqual(len(counts), 16)
            self.assertEqual(sum(counts.values()), 41)
            s2_inventory = json.loads((extracted / "Sorcery2/inventory_s2_extras_append.csv.json").read_bytes())
            clue_rows = [row for row in s2_inventory if row["key"] in (clue_name, f"{clue_name}_resultText")]
            self.assertEqual([row["original"] for row in clue_rows], [clue_name, clues[1]["usebutton"]["resultText"]])
            self.assertTrue(all("/categories/clues/items/1/" in row["context"] for row in clue_rows))
            for append, existing in (
                ("common/spellbook_summaries_append", "common/spellbook"),
                ("Sorcery1/inventory_s1_extras_append", "Sorcery1/inventory_s1"),
                ("Sorcery2/inventory_s2_extras_append", "Sorcery2/inventory_s2"),
            ):
                (extracted / f"{append}.csv.json").rename(extracted / f"{existing}.csv.json")
            for route, translated in (
                ("Sorcery2/DiceOpponents/flanker", {"/thinkingWords/0": "\u55ef"}),
                ("Sorcery2/savesummary", {"/inventory-summary/0/label": "\u94a5\u5319"}),
                ("Sorcery1/credits", {"block.001": '<b>\u56e2\u961f</b><br/>'}),
                ("common/spellbook", {"ZAP_summary": "\u95ea\u7535"}),
                ("Sorcery1/inventory_s1", {"_category_food": "\u98df\u7269", "Meal_useLabel": "\u5403", "Spellbook": "法术书"}),
                ("Sorcery2/inventory_s2", {"Spellbook": "法术书", clue_name: "经文的顺序",
                                           f"{clue_name}_resultText": "第一句交给了西塔勋爵。"}),
            ):
                path = extracted / f"{route}.csv.json"
                rows = json.loads(path.read_bytes())
                self.assertTrue(all(row["stage"] == 0 and row["translation"] == "" for row in rows))
                self.assertLessEqual(translated.keys(), {row["key"] for row in rows})
                for row in rows:
                    if row["key"] in translated:
                        row.update(translation=translated[row["key"]], stage=3)
                path.write_text(json.dumps(rows), encoding="utf-8")

            output = root / "installed"
            report = run_import(extracted, sources, obbs, output)
            self.assertEqual(report["applied"], 10)
            common = read_obb(output / "common.localized.obb")
            spell = json.loads(common["spellBook.json"])["pages"][1]
            self.assertEqual(spell["summary"], "\u95ea\u7535")
            self.assertEqual(spell["description"], "Long description")
            s1 = read_obb(output / "s1.localized.obb")
            self.assertEqual(s1["credits.html"], credits.replace(
                b'Hello <a href="people.html"><b>team</b></a><br/>!', "<b>\u56e2\u961f</b><br/>".encode("utf-8")
            ))
            self.assertEqual(s1["credits.css"], fixture["s1"]["credits.css"])
            s1_catalog = json.loads(read_obb(output / "s1_stub.localized.obb")["inventory.json"])["categories"]
            food = s1_catalog["food"]
            self.assertEqual((food["name"], food["items"][0]["usebutton"]["label"]), ("\u98df\u7269", "\u5403"))
            self.assertEqual(s1_catalog["spellbook"]["items"][0]["name"], "法术书")
            s2 = read_obb(output / "s2_stub.localized.obb")
            s2_catalog = json.loads(s2["inventory.json"])["categories"]
            self.assertEqual(s2_catalog["spellbook"]["items"][0]["name"], "法术书")
            rule, learned_order = s2_catalog["clues"]["items"]
            self.assertEqual(rule, clues[0])
            self.assertEqual(learned_order["name"], "经文的顺序")
            self.assertEqual(learned_order["usebutton"]["resultText"], "第一句交给了西塔勋爵。")
            self.assertEqual(json.loads(s2["flanker.json"])["thinkingWords"], ["\u55ef"])
            self.assertEqual(json.loads(s2["savesummary.json"])["inventory-summary"][0]["label"], "\u94a5\u5319")

            for route, key in (("Sorcery2/DiceOpponents/flanker", "/thinkingWords/0"),
                               ("Sorcery1/credits", "block.001")):
                with self.subTest(route=route), self.assertRaisesRegex(ImportValidationError, "original mismatch"):
                    _resolve_import_changes(
                        [TranslationRow(f"{route}.csv.json", key, "Wrong English", "New", 3)], sources
                    )

    def test_live_obb_structure_rejects_missing_target_and_policy_drift(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            self._write_fixture_tree(translations, sources, obbs)
            common = sources / "common"
            metadata = json.loads((common / "repack_metadata.json").read_text(encoding="utf-8"))
            common_json = json.loads((common / "spirits.json").read_text(encoding="utf-8"))
            common_json["padding"] = "x" * 200
            (common / "spirits.json").write_text(json.dumps(common_json), encoding="utf-8")
            for item in metadata["extracted_files"]:
                if item["original_name"] == "spirits.json":
                    item["is_compressed"] = True
            (common / "repack_metadata.json").write_text(json.dumps(metadata), encoding="utf-8")
            pack_obb(common, metadata, obbs / "common.obb")
            for item in metadata["extracted_files"]:
                if item["original_name"] == "spirits.json":
                    item["is_compressed"] = False
            (common / "repack_metadata.json").write_text(json.dumps(metadata), encoding="utf-8")
            with self.assertRaisesRegex(ImportValidationError, "compression policy"):
                run_import(translations, sources, obbs, root / "output")

            empty = {"extracted_files": []}
            (common / "repack_metadata.json").write_text(json.dumps(empty), encoding="utf-8")
            pack_obb(common, empty, obbs / "common.obb")
            with self.assertRaisesRegex(ImportValidationError, "target entry"):
                run_import(translations, sources, obbs, root / "output")

    def test_story_resolver_uses_indexed_content_range_order(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            self._write_fixture_tree(translations, sources, obbs)
            source_path = sources / "s1_stub" / "Sorcery1Reference.json"
            source = json.loads(source_path.read_text(encoding="utf-8"))
            source["stitches"] = {"decoy": {"content": ["wrong"]}, **source["stitches"]}
            source["stitches"]["second"] = {"stitches": {"inner": {"content": ["later"]}}}
            source_path.write_text(json.dumps(source), encoding="utf-8")
            main_path = sources / "s1_stub" / "Sorcery1.json"
            main = json.loads(main_path.read_text(encoding="utf-8"))
            main["indexed-content"]["ranges"] = {"intro": "0 1", "second": "1 1"}
            main_path.write_text(json.dumps(main), encoding="utf-8")
            path = translations / "Sorcery1" / "story.json"
            rows = json.loads(path.read_text(encoding="utf-8"))
            rows.append({"key": "L1_inner_0", "original": "later", "translation": "后", "stage": 3})
            path.write_text(json.dumps(rows), encoding="utf-8")

            _, changes, _ = _resolve_import_changes(load_translation_rows(translations), sources)
            change = next(item for item in changes["s1-reference"] if item.original == "later")

            self.assertEqual(change.pointer, "/stitches/second/stitches/inner/content/0")

    def test_story_resolver_rebuilds_reference_from_main_and_inkcontent(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            self._write_fixture_tree(translations, sources, obbs)
            stale = {"stitches": {"wrong": {"content": ["stale"]}}}
            (sources / "s1_stub" / "Sorcery1Reference.json").write_text(
                json.dumps(stale), encoding="utf-8"
            )
            stitch = json.dumps(
                {"content": ["hello", {"then": ["yes"], "otherwise": ["no"]}]},
                separators=(",", ":"),
            ).encode("utf-8")
            (sources / "s1_stub" / "Sorcery1.inkcontent").write_bytes(stitch)
            main = {
                "buildingBlocks": {"greet": [{"cycle": [["zero"], ["one"]]}]},
                "indexed-content": {
                    "filename": "Sorcery1.inkcontent",
                    "ranges": {"intro": f"0 {len(stitch)}"},
                }
            }
            (sources / "s1_stub" / "Sorcery1.json").write_text(
                json.dumps(main), encoding="utf-8"
            )

            _, changes, _ = _resolve_import_changes(load_translation_rows(translations), sources)
            change = next(item for item in changes["s1-reference"] if item.original == "hello")

            self.assertEqual(change.pointer, "/stitches/intro/content/0")

    def test_direct_story_key_can_name_a_unique_nested_stitch_and_map_stitch(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            self._write_fixture_tree(translations, sources, obbs)
            source_path = sources / "s2_stub" / "Sorcery2Reference.json"
            source = json.loads(source_path.read_text(encoding="utf-8"))
            source["stitches"]["outer"] = {
                "stitches": {"map": {"content": [{"userInfo": {"options": [{"option": "place"}]}}]}}
            }
            source_path.write_text(json.dumps(source), encoding="utf-8")
            path = translations / "Sorcery2" / "story.json"
            rows = json.loads(path.read_text(encoding="utf-8"))
            rows.append({"key": "map.0.map.0", "original": "place", "translation": "地点", "stage": 3})
            path.write_text(json.dumps(rows), encoding="utf-8")

            _, changes, _ = _resolve_import_changes(load_translation_rows(translations), sources)
            change = next(item for item in changes["s2-reference"] if item.original == "place")

            self.assertEqual(change.pointer, "/stitches/outer/stitches/map/content/0/userInfo/options/0/option")

    def test_direct_story_key_uses_complete_path_to_disambiguate_stitch_name(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            self._write_fixture_tree(translations, sources, obbs)
            source_path = sources / "s2_stub" / "Sorcery2Reference.json"
            source = json.loads(source_path.read_text(encoding="utf-8"))
            source["stitches"]["one"] = {"stitches": {"same": {"stitches": {"left": {"content": ["left"]}}}}}
            source["stitches"]["two"] = {"stitches": {"same": {"stitches": {"right": {"content": ["right"]}}}}}
            source_path.write_text(json.dumps(source), encoding="utf-8")
            path = translations / "Sorcery2" / "story.json"
            rows = json.loads(path.read_text(encoding="utf-8"))
            rows.append({"key": "same.right.0", "original": "right", "translation": "右", "stage": 3})
            path.write_text(json.dumps(rows), encoding="utf-8")

            _, changes, _ = _resolve_import_changes(load_translation_rows(translations), sources)
            change = next(item for item in changes["s2-reference"] if item.original == "right")

            self.assertEqual(change.pointer, "/stitches/two/stitches/same/stitches/right/content/0")

    def test_current_export_edge_rows_resolve_without_guessing(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            translations = root / "Localization"
            sources = root / "unpacked"
            obbs = root / "obbs"
            self._write_fixture_tree(translations, sources, obbs)

            story_path = translations / "Sorcery1" / "story.json"
            story_rows = json.loads(story_path.read_text(encoding="utf-8"))
            story_rows.append(
                {"key": "intro.0", "original": "hello", "translation": "更明确", "stage": 3}
            )
            story_path.write_text(json.dumps(story_rows), encoding="utf-8")

            spirit_path = translations / "common" / "spirits.csv.json"
            spirit_rows = json.loads(spirit_path.read_text(encoding="utf-8"))
            spirit_rows.append(
                {"key": "Ape_name", "original": "Ape", "translation": "猿", "stage": 3}
            )
            spirit_path.write_text(json.dumps(spirit_rows), encoding="utf-8")

            inventory_path = translations / "Sorcery1" / "inventory_s1.csv.json"
            inventory_rows = json.loads(inventory_path.read_text(encoding="utf-8"))
            inventory_rows.append(
                {"key": "Meal", "original": "Meal", "translation": "", "stage": 0}
            )
            inventory_path.write_text(json.dumps(inventory_rows), encoding="utf-8")
            inventory_source = sources / "s1_stub" / "inventory.json"
            inventory = json.loads(inventory_source.read_text(encoding="utf-8"))
            inventory["categories"]["food"]["items"].append({"name": "Meal"})
            inventory_source.write_text(json.dumps(inventory), encoding="utf-8")

            _, changes, shadowed = _resolve_import_changes(load_translation_rows(translations), sources)
            target = [item for item in changes["s1-reference"] if item.pointer == "/stitches/intro/content/0"]
            spirit_name = next(item for item in changes["common-spirits"] if item.original == "Ape")

            self.assertEqual([item.translation for item in target], ["更明确"])
            self.assertEqual(spirit_name.target_kind, "display-name")
            self.assertIn("Sorcery1/story.json::L0_0", shadowed)

    @staticmethod
    def _pack_fixture_obbs(sources: Path, obbs: Path, fixture: dict) -> None:
        obbs.mkdir()
        for tree_name, documents in fixture.items():
            tree = sources / tree_name
            metadata = {"extracted_files": []}
            for name, data in documents.items():
                path = tree / name
                path.parent.mkdir(parents=True, exist_ok=True)
                content = data if isinstance(data, bytes) else (json.dumps(data, indent=2) + "\r\n").encode("utf-8")
                path.write_bytes(content)
                metadata["extracted_files"].append({"name": name, "original_name": name, "is_compressed": False})
            (tree / "repack_metadata.json").write_text(json.dumps(metadata), encoding="utf-8")
            pack_obb(tree, metadata, obbs / f"{tree_name}.obb", preserve_json_names=documents.keys())

    @staticmethod
    def _write_fixture_tree(translations: Path, sources: Path, obbs: Path) -> None:
        def dump(path: Path, value) -> None:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")

        story = {
            "buildingBlocks": {"greet": [{"cycle": [["zero"], ["one"]]}]},
            "stitches": {"intro": {"content": ["hello", {"then": ["yes"], "otherwise": ["no"]}]}},
        }
        dump(sources / "s1_stub" / "Sorcery1Reference.json", story)
        dump(sources / "s2_stub" / "Sorcery2Reference.json", story)
        dump(sources / "s1_stub" / "Sorcery1.json", {"indexed-content": {"ranges": {"intro": "0 1"}}})
        dump(sources / "s2_stub" / "Sorcery2.json", {"indexed-content": {"ranges": {"intro": "0 1"}}})
        dump(sources / "s1" / "FightScenes" / "test.json", {"situationContent": {"opening": {"plays": {"playerLines": {"strong": [["hit"]]}}}}})
        dump(sources / "common" / "spellBook.json", {"pages": [{"name": "preface", "bodyText": "intro"}, {"name": "ZAP", "description": "zap", "requirements": "focus"}]})
        dump(sources / "common" / "spirits.json", {"spirits": {"Ape": "ape"}})
        dump(sources / "s1_stub" / "inventory.json", {"categories": {"food": {"items": [{"name": "Meal", "usebutton": {"resultText": "eat"}}]}}})
        for source_tree, name in (
            ("s1_stub", "s1_stub.obb"),
            ("s2_stub", "s2_stub.obb"),
            ("s1", "s1.obb"),
            ("common", "common.obb"),
        ):
            tree = sources / source_tree
            metadata = {
                "extracted_files": [
                    {
                        "name": path.relative_to(tree).as_posix(),
                        "original_name": path.relative_to(tree).as_posix(),
                        "is_compressed": False,
                    }
                    for path in tree.rglob("*")
                    if path.is_file()
                ]
            }
            (tree / "repack_metadata.json").write_text(json.dumps(metadata), encoding="utf-8")
            (obbs / name).parent.mkdir(parents=True, exist_ok=True)
            pack_obb(tree, metadata, obbs / name)
        dump(translations / "Sorcery1" / "story.json", [
            {"key": "L0_0", "original": "hello", "translation": "甲", "stage": 3},
            {"key": "L0_1_then_0", "original": "yes", "translation": "乙", "stage": 3},
        ])
        dump(translations / "Sorcery1" / "direct.json", [{"key": "buildingBlocks.greet[0].cycle[1][0]", "original": "one", "translation": "一", "stage": 3}])
        dump(translations / "Sorcery2" / "story.json", [{"key": "BB.greet.0.cyc.1.0", "original": "one", "translation": "二", "stage": 3}])
        dump(translations / "Sorcery1" / "FightScenes" / "test_extract.csv.json", [{"key": "Sorcery1.test.situationContent.opening.plays.playerLines.strong.0.0", "original": "hit", "translation": "打", "stage": 3}])
        dump(translations / "common" / "spellbook.csv.json", [{"key": "ZAP_requirements", "original": "focus", "translation": "焦点", "stage": 3}])
        dump(translations / "common" / "spirits.csv.json", [{"key": "Ape", "original": "ape", "translation": "猿", "stage": 3}])
        dump(translations / "Sorcery1" / "inventory_s1.csv.json", [{"key": "Meal_resultText", "original": "eat", "translation": "吃", "stage": 3}])


if __name__ == "__main__":
    unittest.main()
