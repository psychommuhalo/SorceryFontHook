import copy
import json
from pathlib import Path
import struct
import unittest

from packages.packager.rlb_compiler import compile_rlb


# The native reader uses these compiled bytes for its unaligned and file views.
def mixed_layouts() -> dict:
    return {
        "schema_version": 3,
        "registry_sha256": "0" * 64,
        "layouts": [
            {
                "backend": "concat-v2", "layout_id": "concat", "runtime_path": "a/b/c/d",
                "captures": [{"slot": 1, "runtime_path": "a/b/c/d/child"}],
                "operations": [{"kind": "literal", "text": "你好 "}, {"kind": "slot", "slot": 1}],
                "dependencies": [],
            },
            {
                "backend": "branch-flush-v1", "layout_id": "branch", "parent_runtime_path": "a/b/c/d",
                "window": [1, 3], "hook_contract_id": "sorcery-branch-flush-hook-contract/v1",
                "captures": [
                    {"id": "child", "path": "child", "kind": "slot", "slot": 1,
                     "expected_text": "answer", "expected_utf8_sha256": "legacy"},
                    {"id": "punctuation", "path": "punctuation", "kind": "literal",
                     "expected_text": "。", "expected_utf8_sha256": "legacy"},
                ],
                "branches": [
                    {"id": "no", "required_captures": ["child"],
                     "operations": [{"kind": "slot", "capture": "child"}], "tail_diverts": []},
                    {"id": "yes", "required_captures": ["child", "punctuation"],
                     "operations": [{"kind": "literal", "text": "你好 "},
                                    {"kind": "slot", "capture": "child"}],
                     "tail_diverts": [{"path": "jump", "destination": "end"}]},
                ],
            },
        ],
    }


class RlbCompilerTests(unittest.TestCase):
    def test_deterministic_relative_paths_and_literal_pool(self):
        document = mixed_layouts()
        original = compile_rlb(document)
        document["layouts"].reverse()
        self.assertEqual(compile_rlb(document), original)
        magic, concat, branches, strings, records_size, _, _ = struct.unpack_from("<8s6I", original)
        self.assertEqual((magic, concat, branches), (b"RLB01\0\0\0", 1, 1))
        offsets_start = 32 + (concat + branches) * 8 + records_size
        pool_start = offsets_start + (strings + 1) * 3
        offsets = [int.from_bytes(original[pos:pos + 3], "little")
                   for pos in range(offsets_start, pool_start, 3)]
        pool = [original[pool_start + start:pool_start + end]
                for start, end in zip(offsets, offsets[1:])]
        self.assertIn(b"/child", pool)
        self.assertNotIn(b"a/b/c/d/child", pool)
        self.assertEqual(pool.count("你好 ".encode()), 1)
        self.assertNotIn(b"legacy", original)
        self.assertNotIn(b"concat", original)
        self.assertEqual(len(original), 256)

    def test_supports_legacy_v2_and_validates_dependencies_before_omitting_them(self):
        fixture = Path(__file__).parent / "fixtures/task6_runtime_layouts/runtime-layouts-v2.json"
        document = json.loads(fixture.read_bytes())
        binary = compile_rlb(document)
        document["schema_version"] = 3
        for row in document["layouts"]:
            row["backend"] = "concat-v2"
        self.assertEqual(compile_rlb(document), binary)
        first, second = document["layouts"]
        first["dependencies"] = [second["layout_id"]]
        second["dependencies"] = [first["layout_id"]]
        with self.assertRaisesRegex(ValueError, "dependency"):
            compile_rlb(document)

    def test_rejects_duplicate_slots_and_branch_signatures(self):
        document = mixed_layouts()
        document["layouts"][0]["operations"].append({"kind": "slot", "slot": 1})
        with self.assertRaisesRegex(ValueError, "duplicate slot"):
            compile_rlb(document)
        document = mixed_layouts()
        document["layouts"][1]["branches"][1]["required_captures"].pop()
        with self.assertRaisesRegex(ValueError, "capture signature"):
            compile_rlb(document)

    def test_branch_windows_are_checked_by_parent_and_start(self):
        document = mixed_layouts()
        later = copy.deepcopy(document["layouts"][1])
        later.update(layout_id="aaa", window=[3, 5])
        document["layouts"].insert(0, later)
        self.assertEqual(struct.unpack_from("<I", compile_rlb(document), 12)[0], 2)
        later["window"] = [2, 5]
        with self.assertRaisesRegex(ValueError, "overlapping"):
            compile_rlb(document)
