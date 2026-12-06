from __future__ import annotations

import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest

from packages.packager.core import TranslationRow
from packages.template_lab.review_artifacts import context_contract, project_review_artifacts
from packages.template_lab.review_context import RowProvenance, translator_context


class ReviewContextTests(unittest.TestCase):
    def assert_contract(self, row: object, **kwargs: object) -> str:
        context = translator_context(row, **kwargs)
        key = row.get("key", "") if isinstance(row, dict) else getattr(row, "key", "")
        template = key.endswith((".__template__", ".__body_template__", ".__postpositive_template__"))
        titles = ("完整句子：", "上文：", "下文：", "包含槽位：") if template else ("上文：", "下文：")
        for title in titles:
            self.assertEqual(sum(line.startswith(title) for line in context.splitlines()), 1)
        for title in (
            "Source owner:", "Source pointer:", "Source window:",
            "Source execution path:", "Source expression:", "Slots:",
            "Template members:", "Template owners:", "Template slot sources:",
            "Parent template:",
        ):
            self.assertNotIn(title, context)
        self.assertNotIn("空值例句：", context)
        self.assertNotIn("例句：", context)
        return context

    def test_hurry_template_uses_exact_supplied_neighbours(self) -> None:
        original = "You ⟦Hurry:01⟧ with the Sergeant."
        row = {"key": "s1.stitches.toTutorialFight.0-3.root.__body_template__", "original": original,
               "context": (
                   "Source owner: s1\nSource pointer: /stitches/toTutorialFight\n"
                   "Source window: [0, 3]\nSource execution path: root\n"
                   "Source expression: You {hurry|walk} with the Sergeant.\n"
                   "Slots:\n⟦Hurry:01⟧ = {hurry|walk}\n"
                   'Template members: [{"key":"L4_1_then_0","original":"hurry"}]'
               )}
        context = self.assert_contract(row, fallback_context=(
            "上文：[Map] The Training Ground\n下文：[Option] Ready my sword"
        ))
        self.assertIn("上文：[Map] The Training Ground\n下文：[Option] Ready my sword", context)
        self.assertIn("完整句子：You {hurry|walk} with the Sergeant.", context)
        self.assertTrue(context.endswith("包含槽位：\n⟦Hurry:01⟧ = {hurry|walk}"))

    def test_multiline_template_and_slot_ownership_keeps_all_owners(self) -> None:
        row = {
            "key": "leaf",
            "original": "hurry",
            "context": (
                "例句：You 【hurry】.\n"
                "完整句子：You {hurry|walk}.\n"
                "所属模板：route-a::root-a::You ⟦Hurry:01⟧.\n"
                "  owner A continuation\n"
                "所属模板：route-b::root-b::They ⟦Hurry:01⟧.\n"
                "  owner B continuation\n"
                "所属槽位：⟦Hurry:01⟧\n"
                "  slot source continuation\n"
                "所属槽位：⟦Walk:02⟧\n"
                "  second slot continuation\n"
                "Source pointer: /machine/provenance\n"
                "  machine continuation"
            ),
        }

        context = translator_context(row)

        self.assertIn("所属模板：route-a::root-a::You ⟦Hurry:01⟧.\n  owner A continuation", context)
        self.assertIn("所属模板：route-b::root-b::They ⟦Hurry:01⟧.\n  owner B continuation", context)
        self.assertIn("所属槽位：⟦Hurry:01⟧\n  slot source continuation", context)
        self.assertIn("所属槽位：⟦Walk:02⟧\n  second slot continuation", context)
        self.assertNotIn("Source pointer:", context)
        self.assertNotIn("machine continuation", context)
        self.assertEqual(translator_context({**row, "context": context}), context)

    def test_picture_building_block_and_nullable_choice(self) -> None:
        expression = " your picture of the {BuildingBlock:CapNth} Noble{ of Kharé| of the city|}"
        row = {"key": "Sorcery2.Sorcery2.buildingBlocks.your_particular_picture.__body_template__",
               "original": " your picture of the ⟦CapNth:01⟧ Noble⟦OfKhar:02⟧",
               "context": "Source expression: " + expression + "\nSlots:\n"
                          "⟦CapNth:01⟧ = {BuildingBlock:CapNth}\n"
                          "⟦OfKhar:02⟧ = { of Kharé| of the city|}"}
        context = self.assert_contract(row)
        self.assertIn("⟦CapNth:01⟧ = {BuildingBlock:CapNth}", context)
        self.assertIn("⟦OfKhar:02⟧ = { of Kharé| of the city|}", context)
        self.assertIn("上文：\n下文：\n包含槽位：", context)

    def test_person_nested_choices_and_empty_choice_payload(self) -> None:
        expression = "{ {BuildingBlock:article} Gnome|{ {BuildingBlock:article} Sprite|}}{ {BuildingBlock:article} scholar|}"
        row = {"key": "s2.buildingBlocks.person.1-4.root.__postpositive_template__",
               "original": "⟦ArticleGnome:01⟧⟦ArticleScholar:02⟧",
               "context": "Source expression: " + expression + "\nSlots:\n"
                          "⟦ArticleGnome:01⟧ = { {BuildingBlock:article} Gnome|{ {BuildingBlock:article} Sprite|}}\n"
                          "⟦ArticleScholar:02⟧ = { {BuildingBlock:article} scholar|中文}"}
        context = self.assert_contract(row)
        self.assertIn("Sprite|}", context)
        self.assertIn("scholar|}", context)
        self.assertNotIn("中文", context)

    def test_leaf_removes_repeated_example_and_recovers_lost_labels(self) -> None:
        fallback = (
            "例句：You 【hurry】 with the Sergeant.\n"
            "完整句子：You {hurry|walk} with the Sergeant.\n"
            "上文：[Map] The Training Ground\n下文：[Option] Ready my sword"
        )
        row = TranslationRow("Sorcery1/story.json", "L4_1_then_0", "hurry", "赶忙", 3,
                             fallback.replace("上文：", "").replace("下文：", "") + "\n"
                             'Template owners: [{"key":"root","original":"You ⟦Hurry:01⟧."}]\n'
                             "Parent template: You ⟦Hurry:01⟧.")
        context = self.assert_contract(row, fallback_context=fallback)
        self.assertEqual(context, fallback.split("\n", 1)[1])
        self.assertEqual(row.translation, "赶忙")

    def test_multiline_metadata_and_unlabelled_suffix_drop_completely(self) -> None:
        row = {"original": "Wait.", "context": (
            "例句：Wait.\n完整句子：Wait.\n"
            "Source pointer:\n  /stitches/secret\n"
            "Template members:\n[\n  {\n    \"key\": \"secret\",\n"
            '    "original": "not display"\n  }\n]\n'
            "The actual English context suffix.\n上文：Earlier.\n下文：Later."
        )}
        context = self.assert_contract(row)
        self.assertNotIn("secret", context)
        self.assertNotIn("not display", context)
        self.assertNotIn("The actual English context suffix.", context)

    def test_standalone_exact_original_omits_full_sentence(self) -> None:
        self.assertEqual(self.assert_contract({"original": "Wait."}),
                         "上文：\n下文：")
        self.assertIn("完整句子： Wait.", self.assert_contract({
            "original": "Wait.", "context": "完整句子： Wait.",
        }))
        original = "Wait {here|}."
        self.assertIn("完整句子：" + original, self.assert_contract({
            "original": original, "context": "完整句子：" + original,
        }))

    def test_contaminated_choice_keeps_empty_branch(self) -> None:
        context = self.assert_contract({"original": "⟦Wait:01⟧", "context":
                                       "Source expression: {中文|Wait.}\nSlots:\n"
                                       "⟦Wait:01⟧ = {中文|Wait.}"})
        self.assertNotIn("例句：", context)
        self.assertIn("完整句子：{|Wait.}", context)
        self.assertNotIn("中文", context)

    def test_contaminated_current_keeps_complete_source_fallback(self) -> None:
        current = "完整句子：中文\nSlots：\n⟦W:01⟧ = 中文"
        fallback = "完整句子：A {word|term}\n包含叶子：\n⟦W:01⟧ = {word|term}"

        context = translator_context(
            {"original": "A ⟦W:01⟧", "context": current},
            fallback_context=fallback,
        )

        self.assertIn("完整句子：A {word|term}", context)
        self.assertNotIn("包含叶子：", context)
        self.assertIn("包含槽位：\n⟦W:01⟧ = {word|term}", context)
        self.assertNotIn("⟦W:01⟧ = ∅", context)

    def test_incomplete_current_keeps_complete_source_skeleton_and_slot(self) -> None:
        current = "完整句子：A\nSlots：\n⟦W:01⟧ ="
        fallback = "完整句子：A {word|term}\n包含叶子：\n⟦W:01⟧ = {word|term}"

        context = translator_context(
            {"original": "A ⟦W:01⟧", "context": current},
            fallback_context=fallback,
        )

        self.assertIn("完整句子：A {word|term}", context)
        self.assertNotIn("包含叶子：", context)

    def test_lost_empty_before_label_does_not_leave_unstable_blank_line(self) -> None:
        context = self.assert_contract({"original": "Wait.", "context":
                                       "例句：Wait.\n完整句子：Wait.\n\nThen go."},
                                      fallback_context="上文：\n下文：Then go.")
        self.assertEqual(context, "完整句子：Wait.\n上文：\n下文：Then go.")

    def test_fixed_template_retains_empty_slot_section(self) -> None:
        context = self.assert_contract({"key": "window.__body_template__", "original": "Wait."})
        self.assertTrue(context.endswith("下文：\n包含槽位："))

    def test_unindented_wrapped_slot_keeps_complete_choice(self) -> None:
        context = self.assert_contract({"original": "⟦Wait:01⟧", "context":
                                       "Source expression: {Wait.|Go.|}\nSlots:\n"
                                       "⟦Wait:01⟧ = {Wait.|\nGo.|}"})
        self.assertIn("完整句子：{Wait.|Go.|}", context)
        self.assertNotIn("包含叶子：", context)
        self.assertIn("包含槽位：\n⟦Wait:01⟧ = {Wait.|\nGo.|}", context)

    def test_contract_nullable_slot_uses_explicit_source_expression(self) -> None:
        context = self.assert_contract(
            {"key": "window.__body_template__", "original": "⟦Article:01⟧ girl"},
            contract={"slots": [{
                "token": "⟦Article:01⟧",
                "source_expression": "a",
                "nullable": True,
            }]},
        )
        self.assertTrue(context.endswith("包含槽位：\n⟦Article:01⟧ = a"))

    def test_contract_does_not_invent_empty_arm_without_nullable_proof(self) -> None:
        context = self.assert_contract(
            {"key": "window.__body_template__", "original": "⟦Article:01⟧ girl"},
            contract={"slots": [{
                "token": "⟦Article:01⟧",
                "source_expression": "a",
                "nullable": False,
            }]},
        )
        self.assertTrue(context.endswith("包含槽位：\n⟦Article:01⟧ = a"))

    def test_neighbours_keep_nearest_sentence_and_only_they_are_shortened(self) -> None:
        full = "A" * 5000 + "\r\n\r\n {first|}.  "
        definition = "B" * 5000 + "\r\nsecond line\r\n third line {|choice}  "
        before = "Earlier. " + "C" * 120 + "."
        after = "D" * 120 + ". Later."
        context = self.assert_contract({
            "key": "root.__template__", "original": "⟦Name:01⟧",
            "context": f"完整句子：{full}\n上文：{before}\n下文：{after}\n包含槽位：\n⟦Name:01⟧ = {definition}",
        })
        self.assertEqual(context, "\n".join((
            "完整句子：" + full, "上文：…" + "C" * 98 + ".", "下文：" + "D" * 99 + "…",
            "包含槽位：", "⟦Name:01⟧ = " + definition,
        )))

    def test_reader_and_writers_restore_hurry_from_exact_source(self) -> None:
        route = "Sorcery1/Sorcery1_Localization.csv.json"
        pointer = "/stitches/toTutorialFight/content"
        token = "⟦Hurry:01⟧"
        root = {"key": "s1.stitches.toTutorialFight.0-3.root.__body_template__",
                "original": f"You {token} with the Sergeant.", "translation": "", "stage": 0,
                "context": f"Slots:\n{token} = {{快步赶往|步行至}}"}
        member = {"key": "hurry", "original": "hurry", "translation": "快步赶往", "stage": 3}
        root_id = route, root["key"], root["original"]
        member_id = route, member["key"], member["original"]
        provenance = {root_id: RowProvenance(pointer, (0, 3), root["key"], (token,), (member_id,)),
                      member_id: RowProvenance(pointer + "/1/then/0")}
        source = {"stitches": {"toTutorialFight": {"content": [
            "You ", {"condition": "test", "then": ["hurry"], "otherwise": ["walk"]}, " with the Sergeant.",
        ]}}}
        for raw in (False, True):
            with self.subTest(raw=raw), TemporaryDirectory() as directory:
                candidate = Path(directory)
                path = candidate / route
                path.parent.mkdir()
                path.write_text(json.dumps([root, member], ensure_ascii=False), encoding="utf-8")
                project_review_artifacts(candidate, [route], provenance_by_identity=provenance,
                                         source_documents={"s1": source}, source_qualified_primary=raw)
                rendered_root, rendered_member = json.loads(path.read_text(encoding="utf-8"))
                contract = context_contract(rendered_root, route)
                self.assertEqual(contract["slots"], [{"token": token, "expression": "{hurry|walk}"}])
                display = translator_context(rendered_root, contract=contract)
                self.assertIn("完整句子：You {hurry|walk} with the Sergeant.", display)
                self.assertIn(f"包含槽位：\n{token} = {{hurry|walk}}", display)
                self.assertIn(f"所属模板：{route}::{root['key']}", rendered_member["context"])
                self.assertIn(f"所属槽位：{token}", rendered_member["context"])
                self.assertNotIn("Template members:", rendered_root["context"])
                self.assertNotIn("Template owners:", rendered_member["context"])
                index = json.loads((candidate / "reports/review-index.json").read_text(encoding="utf-8"))
                indexed_root, indexed_member = index["rows"]
                self.assertEqual(indexed_root["members"], [{"key": "hurry", "original": "hurry"}])
                self.assertEqual(indexed_member["owners"], [{"key": root["key"], "original": root["original"]}])
                self.assertEqual((rendered_member["translation"], rendered_member["stage"]), ("快步赶往", 3))

    def test_writer_projects_nearest_typed_owners_and_their_slots(self) -> None:
        route = "story.json"
        outer = (route, "outer.__template__", "⟦Outer:01⟧")
        middle = (route, "middle.__template__", "⟦Middle:01⟧")
        inner = (route, "inner.__template__", "⟦Wrong:01⟧ ⟦Word:02⟧")
        shared = (route, "shared.__template__", "⟦Share:01⟧")
        left = (route, "left", "word")
        right = (route, "right", "word")
        proof = {
            outer: RowProvenance(owner_key=outer[1], members=(middle, right)),
            middle: RowProvenance(owner_key=middle[1], members=(inner, right)),
            inner: RowProvenance(owner_key=inner[1], members=(left, right), slot_sources=(
                ("⟦Wrong:01⟧", "/story/1/then/0"), ("⟦Word:02⟧", "/story/1/then/1"),
            )),
            shared: RowProvenance(owner_key=shared[1], members=(right,), slot_sources=(
                ("⟦Share:01⟧", "/story/1"),
            )),
            left: RowProvenance(source_pointer="/story/1/then/0"),
            right: RowProvenance(source_pointer="/story/1/then/1"),
        }
        with TemporaryDirectory() as directory:
            candidate = Path(directory)
            path = candidate / route
            path.write_text(json.dumps([{"key": key, "original": original}
                                        for _, key, original in proof]), encoding="utf-8")
            project_review_artifacts(candidate, [route], provenance_by_identity=proof)
            rows = json.loads(path.read_text(encoding="utf-8"))
            self.assertTrue(rows[-2]["context"].endswith(
                "所属模板：story.json::inner.__template__\n所属槽位：⟦Wrong:01⟧"
            ))
            self.assertEqual([line for line in rows[-1]["context"].splitlines() if line.startswith("所属")], [
                "所属模板：story.json::inner.__template__", "所属槽位：⟦Word:02⟧",
                "所属模板：story.json::shared.__template__", "所属槽位：⟦Share:01⟧",
            ])

    def test_writer_uses_spec_english_instead_of_translated_slot_context(self) -> None:
        route = "story.json"
        token = "⟦Hurry:01⟧"
        key = "root.__template__"
        original = f"You {token}."
        spec = SimpleNamespace(
            relative_path=route, key=key, canonical_original=original, source_pointer="/story",
            full_source_sentence="You {hurry|walk}.",
            slots=(SimpleNamespace(name="Hurry", number=1, source_pointer="/story/1",
                                   source_expression="{hurry|walk}", representative="hurry"),),
        )
        with TemporaryDirectory() as directory:
            candidate = Path(directory)
            path = candidate / route
            path.write_text(json.dumps([{"key": key, "original": original,
                                        "context": f"Slots:\n{token} = {{快步赶往|步行至}}"}]), encoding="utf-8")
            project_review_artifacts(candidate, [route], template_specs=(spec,))
            row, = json.loads(path.read_text(encoding="utf-8"))
            self.assertIn("完整句子：You {hurry|walk}.", row["context"])
            self.assertIn(f"包含槽位：\n{token} = {{hurry|walk}}", row["context"])


if __name__ == "__main__":
    unittest.main()
