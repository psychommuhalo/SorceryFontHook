import os
import tempfile
import unittest
from pathlib import Path

from packages.packager.build_contracts import sha256_tree
from packages.packager.core import TranslationRow, TranslationSnapshot
from packages.packager.source_graph import SourceGraph, input_key, snapshot_key
from packages.packager.structured_templates import discover_templates


class SourceGraphTests(unittest.TestCase):
    def test_graph_round_trip_and_invalidation_from_source_bytes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            source.mkdir()
            file = source / "story.json"
            doc = {"content": ["A ", {"condition": "x", "then": "red", "otherwise": "blue"}, "!"]}
            file.write_bytes(b'{"text":"A"}')
            route = "Sorcery1/Sorcery1_Localization.csv.json"
            specs = discover_templates(route, "s1-reference", doc)
            self.assertTrue(specs)
            context = {(route, "root", "A"): ("Source owner: s1",)}
            source_index = {
                "body_slots": {},
                "concat": {route: tuple((route, spec.key, spec.canonical_original) for spec in specs)},
            }
            registry = {"entries": [], "fixed_templates": [{
                "document": "s1-reference",
                "segments": [[{"json_pointer": "/content/0", "original": "A "}]],
            }]}
            migrated_rows = {(route, "leaf", "First"): ("首句", 3)}
            graph = SourceGraph("snapshot", {"entries": []}, registry, "digest",
                                {route: (doc, specs)}, source_index, context, migrated_rows,
                                {"s1-reference": b"source"})
            key = input_key({"localization_source": sha256_tree(source)}, b"{}", preview_templates=False)
            cache = root / "graph.bin"
            graph.write(cache, key)
            self.assertEqual(SourceGraph.load(cache, key), graph)
            timestamp = file.stat()
            file.write_bytes(b'{"text":"B"}')
            os.utime(file, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
            changed = input_key({"localization_source": sha256_tree(source)}, b"{}", preview_templates=False)
            self.assertIsNone(SourceGraph.load(cache, changed))
            self.assertIsNone(SourceGraph.load(cache, input_key(
                {"localization_source": sha256_tree(source)}, b'{"changed":true}', preview_templates=False,
            )))
            self.assertIsNone(SourceGraph.load(cache, input_key(
                {"localization_source": sha256_tree(source), "template_context": "changed"},
                b"{}", preview_templates=False,
            )))
            cache.write_bytes(cache.read_bytes()[:-1])
            self.assertIsNone(SourceGraph.load(cache, key))

    def test_topology_depends_on_exact_identity_and_binding_hints_only(self):
        def key(original, text, stage, context):
            row = TranslationRow("test.json", "s1.intro.__body_template__", original, text, stage, context)
            return snapshot_key(TranslationSnapshot((row,), ("test.json",), ""))

        old = key("A", "甲", 0, "Source pointer: /a\n上文：正文")
        self.assertEqual(old, key("A", "乙", 5, "Source pointer: /a\n上文：不同正文"))
        self.assertNotEqual(old, key("A", "甲", 0, "Source pointer: /b"))
        self.assertNotEqual(old, key("B", "甲", 0, "Source pointer: /a"))
