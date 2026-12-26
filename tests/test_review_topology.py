from __future__ import annotations

import base64
import json
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib
from pathlib import Path

from compiler.packager import locale_compiler as lc
from compiler.packager import review_topology as rt
from compiler.packager.template_core import plan_template, template_key

REPO_ROOT = Path(__file__).resolve().parents[1]
SOURCE_ROOT = REPO_ROOT / "localization" / "source"
UTF8_ROOT = REPO_ROOT / "utf8"
MODULE_PATH = REPO_ROOT / "review-script" / "userscript" / "28-topology.js"
RUNTIME_PATH = MODULE_PATH.with_name("28-topology-runtime.js")
EXPECTED_TEMPLATE_COUNT = 9163
VALID_TEMPLATE_PREFIXES = ("s1.", "s2.", "Sorcery1.", "Sorcery2.")


@unittest.skipUnless(
    SOURCE_ROOT.is_dir() and (UTF8_ROOT / "模版句").is_dir(),
    "requires localization/source and utf8/模版句 corpus",
)
class ReviewTopologyTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.topology = rt.build_topology_map(REPO_ROOT, SOURCE_ROOT, UTF8_ROOT)

    def test_coverage_prefixes_and_zero_key_collisions(self) -> None:
        self.assertEqual(len(self.topology), EXPECTED_TEMPLATE_COUNT)
        for key in self.topology:
            self.assertTrue(
                key.startswith(VALID_TEMPLATE_PREFIXES),
                f"unexpected template prefix: {key}",
            )
        # Re-count plannable templates across every route to confirm zero collisions.
        seen: set[str] = set()
        clipped = 0
        story_fixed = 0
        clipped_fixed = 0
        root = UTF8_ROOT / "模版句"
        for adapter, folder, name, routes in lc._documents(REPO_ROOT):
            if adapter not in ("fight", "story"):
                continue
            member = f"{folder}/{name}"
            doc = json.loads((SOURCE_ROOT / member).read_bytes())
            if adapter == "story":
                lc._story(doc, (SOURCE_ROOT / member.replace(".json", ".inkcontent")).read_bytes())
            for route in routes:
                for row in lc._rows(root, route):
                    key = row["key"]
                    full_key = template_key(key)
                    if full_key is None:
                        continue
                    plan = plan_template(doc, row, full_key, adapter)
                    self.assertIsNotNone(plan, key)
                    self.assertNotIn(key, seen, f"duplicate template key: {key}")
                    seen.add(key)
                    clipped += full_key != key
                    entry = self.topology[key]
                    if isinstance(entry, dict) and adapter == "story":
                        if full_key != key:
                            clipped_fixed += len(entry["f"])
                        else:
                            story_fixed += len(entry["f"])
        self.assertEqual(clipped, 11)
        self.assertEqual(story_fixed, 450)
        self.assertEqual(clipped_fixed, 6)
        self.assertEqual(seen, set(self.topology))

    def test_silent_nodes_add_no_slots_or_empty_literal_nodes(self) -> None:
        key = "s2.stitches.innkeeper_game.stitches.lose.content.5-14.root.__body_template__"
        entry = self.topology[key]
        slots = entry["s"] if isinstance(entry, dict) else entry
        self.assertEqual(len(slots), 3)
        self.assertEqual(rt._encode_ast(["", " ", {"doFuncs": [{"func": "Increment"}]}],
                                        "/content", {}, {}, "", ""), ["$", " "])
        self.assertEqual(rt._encode_ast({"cycle": [[""], ["shows"]]}, "/content", {}, {}, "", ""),
                         ["C", None, ["$", "shows"]])

    def test_legacy_leaf_stem_applies_to_each_volume(self) -> None:
        for volume in (1, 2, 3, 4):
            self.assertEqual(rt._leaf_stem(f"s{volume}.buildingBlocks.opening.__template__"), "BB.opening")
            self.assertEqual(rt._leaf_stem(f"s{volume}.stitches.route.stitches.intro.content.__template__"), "route.intro")

    def test_deterministic_generation_matches_checked_in_module(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out1 = Path(tmp) / "first.js"
            out2 = Path(tmp) / "second.js"
            info1 = rt.write_topology_module(REPO_ROOT, SOURCE_ROOT, UTF8_ROOT, out1)
            info2 = rt.write_topology_module(REPO_ROOT, SOURCE_ROOT, UTF8_ROOT, out2)
            self.assertEqual(info1, info2)
            self.assertEqual(info1["templates"], EXPECTED_TEMPLATE_COUNT)
            first_bytes = out1.read_bytes()
            self.assertEqual(first_bytes, out2.read_bytes())
            self.assertEqual(
                first_bytes,
                MODULE_PATH.read_bytes(),
                "review-script/userscript/28-topology.js is out of sync with review_topology.py",
            )
            text = first_bytes.decode("utf-8")
            self.assertTrue(text.startswith("// sorcery-paratranz-review:module=28-topology\n"))

    def test_packed_payload_roundtrips_exactly_in_python_and_node(self) -> None:
        data = rt._pack_topology(self.topology)
        self.assertGreaterEqual(len(data["shards"]), 4)
        packed_keys = {}
        for prefix, ids in data["groups"].items():
            for shard_id in ids:
                last, size, payload = data["shards"][shard_id]
                raw = zlib.decompress(base64.b64decode(payload, validate=True), wbits=-zlib.MAX_WBITS)
                self.assertEqual(len(raw), size)
                entries = json.loads(raw)
                self.assertGreater(len(entries), 0)
                self.assertLessEqual(len(entries), rt._TEMPLATES_PER_SHARD)
                self.assertEqual(entries[-1][0], last)
                for suffix, entry in entries:
                    key = f"{prefix}.{suffix}"
                    self.assertNotIn(key, packed_keys)
                    packed_keys[key] = entry
        self.assertEqual(packed_keys, self.topology)

        node = shutil.which("node")
        if not node:
            self.skipTest("node executable not available")

        # Build canonical expected expanded map from Python build_topology_map()
        expected_expanded = {}
        for k, v in self.topology.items():
            fb = rt._STRIP_BASE.sub("", k) + "."
            lb = rt._leaf_stem(k) + "."
            slots = v if isinstance(v, list) else v["s"]
            fixed = [] if isinstance(v, list) else v["f"]

            def _dec(enc: str) -> str:
                if enc.startswith("~"):
                    return fb + enc[1:]
                if enc.startswith("^"):
                    return lb + enc[1:]
                return enc

            def _exp(n):
                if n is None:
                    return None
                if isinstance(n, str):
                    return _dec(n)
                tag = n[0]
                if tag in ("$", "G", "B", "F"):
                    return n
                if tag == "T":
                    return ["T", _dec(n[1])]
                return [tag, *[_exp(c) for c in n[1:]]]

            expected_expanded[k] = {"s": [_exp(s) for s in slots], "f": [_dec(f) for f in fixed]}

        raw_sample = (b"Simple literal block 0123456789! " + bytes(range(256)) * 2 + b"A" * 400) * 80
        vectors = []
        for level, strategy in ((0, zlib.Z_DEFAULT_STRATEGY), (9, zlib.Z_FIXED), (9, zlib.Z_DEFAULT_STRATEGY)):
            compress = zlib.compressobj(level, zlib.DEFLATED, -zlib.MAX_WBITS, strategy=strategy)
            packed = compress.compress(raw_sample) + compress.flush()
            vectors.append(base64.b64encode(packed).decode("ascii"))

        script = r"""
const fs = require('fs');
const vm = require('vm');
const assert = require('assert');

const [modulePath, runtimePath] = process.argv.slice(1);
const payload = JSON.parse(fs.readFileSync(0, 'utf8'));
const expectedObj = payload.expected;
const expectedCount = payload.templateCount;
const dataSource = fs.readFileSync(modulePath, 'utf8');
const runtimeSource = fs.readFileSync(runtimePath, 'utf8');
const expectedKeys = Object.keys(expectedObj);
assert.strictEqual(expectedKeys.length, expectedCount);

const eq = (a, b, msg) => assert.strictEqual(JSON.stringify(a), JSON.stringify(b), msg);
const walkExp = (node, leaves, children, members) => {
  if (node == null) return;
  if (typeof node === 'string') { leaves.push(node); members.push(node); return; }
  const tag = node[0];
  if (tag === '$' || tag === 'G' || tag === 'B' || tag === 'F') return;
  if (tag === 'T') { children.push(node[1]); members.push(node[1]); return; }
  for (let i = 1; i < node.length; i++) walkExp(node[i], leaves, children, members);
};

// Verify both synchronous entry points and the fallback decoders without browser helpers.
const topo = require(runtimePath);
const install = (patch = '') => {
  const box = {};
  vm.runInNewContext(dataSource + '\n' + patch + '\n' + runtimeSource, box);
  return box.SorceryParaTranz.topology;
};
const bare = install();
assert.strictEqual(topo.stats().templates, expectedCount);
assert.strictEqual(bare.stats().templates, expectedCount);
const sample = expectedKeys[0];
eq(bare.get(sample), topo.get(sample), 'bare runtime fallback');

// 2. Round-trip every template key and verify keysOf, childrenOf, membersOf, and get ASTs match Python output
for (let i = 0; i < expectedKeys.length; i++) {
  const k = expectedKeys[i];
  assert.strictEqual(topo.has(k), true, 'missing key ' + k);
  const exp = expectedObj[k];
  const leaves = [], children = [], members = [];
  for (let s = 0; s < exp.s.length; s++) walkExp(exp.s[s], leaves, children, members);
  for (let f = 0; f < exp.f.length; f++) members.push(exp.f[f]);

  const ko = topo.keysOf(k);
  assert.strictEqual(ko.slotCount, exp.s.length, 'slotCount mismatch ' + k);
  eq(ko.leaves, leaves, 'keysOf.leaves mismatch ' + k);
  eq(ko.children, children, 'keysOf.children mismatch ' + k);
  eq(ko.fixed, exp.f, 'keysOf.fixed mismatch ' + k);
  eq(topo.childrenOf(k), children.length ? children : null, 'childrenOf mismatch ' + k);
  eq(topo.membersOf(k), members, 'membersOf mismatch ' + k);
  if (k.length === 255 && exp.f.length) {
    for (const fixed of exp.f) assert.ok(topo.ownersOf(fixed).includes(k));
  }

  const entry = topo.get(k);
  assert.strictEqual(entry.key, k);
  assert.strictEqual(entry.slots.length, exp.s.length);
  for (let s = 0; s < exp.s.length; s++) {
    eq(entry.slots[s].ast, exp.s[s], 'AST mismatch ' + k + '[' + s + ']');
  }
  eq(entry.fixed, exp.f, 'fixed mismatch ' + k);
  eq(entry.leaves, leaves, 'get.leaves mismatch ' + k);
  eq(entry.children, children, 'get.children mismatch ' + k);
}

// 3. Real non-Sorcery-prefixed leaf keys AND cross-shard T children still resolve via ownersOf()
for (const memberKey of [
  'BB.print_num.0.else.0.else.0.then.0.then.0',
  'L4_1_then_0',
  'L5_repeat_0_cycle_0_0',
  'Sorcery1.Sorcery1_Localization.stitches.tutorial_fight.stitches.repeat.content.0.cycle.1.__template__',
  'Sorcery1.Sorcery1_trans.json.buildingBlocks.spell_goes_wrong.1.cycle.0.__template__',
]) {
  const owners = topo.ownersOf(memberKey);
  assert.ok(owners && owners.length > 0, 'ownersOf failed for ' + memberKey);
  for (const ownerKey of owners) {
    assert.strictEqual(topo.has(ownerKey), true);
    assert.ok(topo.membersOf(ownerKey).includes(memberKey));
  }
}

// A damaged payload must stay untouched when its shard cannot contain the lookup.
const data = require(modulePath);
const unrelated = Object.entries(data.groups).flatMap(([group, ids]) => group === 's2' ? [] : ids);
const probe = 's2.buildingBlocks.progress_fight.0-6.root.__body_template__';
const poison = ids => ids.map(id => 'SorceryReviewTopologyData.shards[' + id + '][2] = "INVALID!";').join('\n');
const isoTopo = install(poison(unrelated));
assert.strictEqual(isoTopo.has(probe), true);
assert.ok(isoTopo.keysOf(probe).slotCount > 0);
assert.ok(isoTopo.get(probe).slots.length > 0);
assert.ok(isoTopo.ownersOf('BB.print_num.0.else.0.else.0.then.0.then.0').length > 0);
assert.throws(() => isoTopo.has('s1.stitches.toTutorialFight.0-3.root.__body_template__'));

const sameGroup = 's2.stitches.innkeeper_game.stitches.lose.content.5-14.root.__body_template__';
const sameGroupId = data.groups.s2.find(id => sameGroup.slice(3) <= data.shards[id][0]);
const sameGroupTopo = install(poison([sameGroupId]));
assert.strictEqual(sameGroupTopo.has(probe), true);
assert.throws(() => sameGroupTopo.has(sameGroup));

const allShards = data.shards.map((_, index) => index);
const pTopo = install(poison(allShards) + '\nSorceryReviewTopologyData.reverse[1] = "INVALID!";');
assert.strictEqual(pTopo.stats().templates, expectedCount);
for (const synth of ['story.scene0.__body_template__', 'story.scene1.__template__', 'demo.root.__template__']) {
  assert.strictEqual(pTopo.has(synth), false);
  assert.strictEqual(pTopo.get(synth), null);
  assert.strictEqual(pTopo.keysOf(synth), null);
  assert.strictEqual(pTopo.ownersOf(synth), null);
  assert.strictEqual(pTopo.childrenOf(synth), null);
  assert.strictEqual(pTopo.membersOf(synth), null);
}
assert.throws(() => pTopo.has('s2.buildingBlocks.probe.__body_template__'));

// Exercise the same inflate implementation in a realm with no Node zlib or browser helpers.
const harness = runtimeSource.replace('  const api = {', '  const api = { inflateRaw, decodeBase64, decodePayload,');
const box = {};
vm.runInNewContext(dataSource + '\n' + harness, box);
const { inflateRaw, decodeBase64, decodePayload } = box.SorceryParaTranz.topology;
const raw = Buffer.from(payload.rawSample, 'base64');
for (let type = 0; type < 3; type++) {
  const compressed = decodeBase64(payload.vectors[type]);
  assert.strictEqual((compressed[0] >>> 1) & 3, type, 'expected DEFLATE block type');
  assert.deepStrictEqual(Buffer.from(inflateRaw(compressed, raw.length)), raw);
  assert.throws(() => inflateRaw(compressed.subarray(0, compressed.length - 1), raw.length));
  assert.throws(() => inflateRaw(compressed, raw.length - 1));
  assert.throws(() => inflateRaw(compressed, raw.length + 1));
}
assert.throws(() => inflateRaw(new Uint8Array(0), 10));
assert.throws(() => inflateRaw(new Uint8Array([7]), 0));
for (const badB64 of ['ABC', 'AB!D', 'A===', '\u00ffAAA']) {
  assert.throws(() => decodeBase64(badB64));
}
const utf8Sample = 'Sorcery! 魔法师 — “测试” 🧙';
const utf8Raw = Buffer.from(JSON.stringify(utf8Sample));
const utf8Payload = require('node:zlib').deflateRawSync(utf8Raw).toString('base64');
assert.strictEqual(decodePayload(utf8Raw.length, utf8Payload), utf8Sample);
"""
        proc = subprocess.run(
            [node, "-e", script, str(MODULE_PATH), str(RUNTIME_PATH)],
            input=json.dumps({"expected": expected_expanded, "vectors": vectors,
                              "rawSample": base64.b64encode(raw_sample).decode("ascii"),
                              "templateCount": EXPECTED_TEMPLATE_COUNT}),
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )
        self.assertEqual(
            proc.returncode,
            0,
            f"Node round-trip failed:\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}",
        )

    def test_binary_legacy_volumes_preserve_each_raw_shard(self) -> None:
        for volume in (1, 2):
            prefixes = (f"s{volume}.", f"Sorcery{volume}.")
            topology = {key: entry for key, entry in self.topology.items() if key.startswith(prefixes)}
            legacy = rt._pack_topology(topology)
            blob = rt.pack_volume(topology, volume)
            self.assertEqual(blob, rt.pack_volume(topology, volume))
            self.assertEqual(blob[:4], b"SFT1")
            self.assertEqual(struct.unpack_from("<I", blob, len(blob) - 4)[0], zlib.crc32(blob[:-4]))
            offset = 8 + struct.unpack_from("<I", blob, 4)[0]
            directory = json.loads(blob[8:offset])
            self.assertEqual(directory["volume"], volume)
            self.assertEqual(directory["templates"], len(topology))
            self.assertEqual(directory["groups"], legacy["groups"])
            for (_, size, length), (_, expected_size, expected) in zip(directory["shards"], legacy["shards"], strict=True):
                self.assertEqual(size, expected_size)
                self.assertEqual(blob[offset:offset + length], base64.b64decode(expected))
                offset += length
            size, length = directory["reverse"]
            self.assertEqual(size, legacy["reverse"][0])
            self.assertEqual(blob[offset:offset + length], base64.b64decode(legacy["reverse"][1]))
            self.assertEqual(offset + length + 4, len(blob))


if __name__ == "__main__":
    unittest.main()
