from __future__ import annotations

import base64
import json
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from compiler.packager import locale_compiler as lc
from compiler.packager import review_topology as rt

REPO_ROOT = Path(__file__).resolve().parents[1]
SOURCE_ROOT = REPO_ROOT / "localization" / "source"
UTF8_ROOT = REPO_ROOT / "utf8"
MODULE_PATH = REPO_ROOT / "review-script" / "userscript" / "28-topology.js"
EXPECTED_TEMPLATE_COUNT = 9152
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
        total = 0
        root = UTF8_ROOT / "模版句"
        for adapter, folder, name, routes in lc._documents(REPO_ROOT):
            if adapter not in ("fight", "story"):
                continue
            doc_name = name.replace("Reference.json", ".json") if adapter == "story" else name
            member = f"{folder}/{doc_name}"
            doc = json.loads((SOURCE_ROOT / member).read_bytes())
            if adapter == "story":
                lc._story(doc, (SOURCE_ROOT / member.replace(".json", ".inkcontent")).read_bytes())
            for route in routes:
                for row in lc._rows(root, route):
                    key = row["key"]
                    if not key.endswith((".__template__", ".__body_template__")):
                        continue
                    if rt._plan_template(doc, row, adapter) is None:
                        continue
                    self.assertNotIn(key, seen, f"duplicate template key: {key}")
                    seen.add(key)
                    total += 1
        self.assertEqual(total, EXPECTED_TEMPLATE_COUNT)
        self.assertEqual(seen, set(self.topology))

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
        source = MODULE_PATH.read_text(encoding="utf-8")
        match = re.search(r"const SHARDS = (\{[^\n]+\});", source)
        self.assertIsNotNone(match, "SHARDS payload constant missing from 28-topology.js")
        shards = json.loads(match.group(1))
        self.assertGreaterEqual(len(shards), 4)
        self.assertEqual(sum(info["c"] for info in shards.values()), EXPECTED_TEMPLATE_COUNT)
        for sid, info in shards.items():
            comp = base64.b64decode(info["p"])
            self.assertGreater(len(comp), 0, f"empty shard payload: {sid}")
            self.assertGreater(info["n"], 0, f"invalid shard raw length: {sid}")
            bloom = base64.b64decode(info["b"])
            self.assertEqual(len(bloom) * 8, info["m"] + 1, f"bloom mask mismatch: {sid}")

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

        # Prepare Python-compressed test vectors for direct unlzfast verification
        lz_vectors = {
            "lit": base64.b64encode(rt._lzfast_compress(b"Simple literal block 0123456789!")).decode("ascii"),
            "litLen": len(b"Simple literal block 0123456789!"),
            "rle": base64.b64encode(rt._lzfast_compress(b"A" * 400 + b"XYZ" * 150)).decode("ascii"),
            "rleRaw": base64.b64encode(b"A" * 400 + b"XYZ" * 150).decode("ascii"),
            "far": base64.b64encode(
                rt._lzfast_compress(b"HeaderToken_" + bytes(range(256)) * 2 + b"HeaderToken_" * 20)
            ).decode("ascii"),
            "farRaw": base64.b64encode(
                b"HeaderToken_" + bytes(range(256)) * 2 + b"HeaderToken_" * 20
            ).decode("ascii"),
        }

        script = r"""
const fs = require('fs');
const vm = require('vm');
const assert = require('assert');

const modulePath = process.argv[1];
const payload = JSON.parse(fs.readFileSync(0, 'utf8'));
const expectedObj = payload.expected;
const lzVectors = payload.lzVectors;
const src = fs.readFileSync(modulePath, 'utf8');
const expectedKeys = Object.keys(expectedObj);
assert.strictEqual(expectedKeys.length, 9152);

const eq = (a, b, msg) => assert.strictEqual(JSON.stringify(a), JSON.stringify(b), msg);
const walkExp = (node, leaves, children, members) => {
  if (node == null) return;
  if (typeof node === 'string') { leaves.push(node); members.push(node); return; }
  const tag = node[0];
  if (tag === '$' || tag === 'G' || tag === 'B' || tag === 'F') return;
  if (tag === 'T') { children.push(node[1]); members.push(node[1]); return; }
  for (let i = 1; i < node.length; i++) walkExp(node[i], leaves, children, members);
};

// 1. Bare VM check (no Buffer / atob / TextDecoder)
const bare = { console };
vm.runInNewContext(src, bare);
const topo = bare.SorceryParaTranz.topology;
assert.strictEqual(topo.stats().templates, 9152);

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

  if (i % 13 === 0 || exp.f.length > 0) {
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

// 4. Lazy shard isolation: poisoning Sorcery 1 and Fight shards never touches Sorcery 2 story lookups
const shardsMatch = src.match(/const SHARDS = (\{[^\n]+\});/);
const shardsObj = JSON.parse(shardsMatch[1]);
const s1Poisoned = {};
for (const [sid, info] of Object.entries(shardsObj)) {
  s1Poisoned[sid] = (sid === 's1' || sid === 's1c' || sid === 'f1' || sid === 'f2')
    ? { ...info, p: 'INVALID!' }
    : info;
}
const isoSrc = src.replace(/const SHARDS = \{[^\n]+\};/, 'const SHARDS = ' + JSON.stringify(s1Poisoned) + ';');
const isoBox = { console };
vm.runInNewContext(isoSrc, isoBox);
const isoTopo = isoBox.SorceryParaTranz.topology;
assert.strictEqual(isoTopo.has('s2.buildingBlocks.progress_fight.0-6.root.__body_template__'), true);
assert.ok(isoTopo.keysOf('s2.buildingBlocks.progress_fight.0-6.root.__body_template__').slotCount > 0);
assert.ok(isoTopo.get('s2.buildingBlocks.progress_fight.0-6.root.__body_template__').slots.length > 0);
assert.ok(isoTopo.ownersOf('BB.print_num.0.else.0.else.0.then.0.then.0').length > 0);
assert.throws(() => isoTopo.has('s1.stitches.toTutorialFight.0-3.root.__body_template__'));

// 5. Prefix gate: synthetic keys never decode any shard
const allPoisoned = {};
for (const [sid, info] of Object.entries(shardsObj)) {
  allPoisoned[sid] = { ...info, p: 'INVALID!' };
}
const poisoned = src.replace(/const SHARDS = \{[^\n]+\};/, 'const SHARDS = ' + JSON.stringify(allPoisoned) + ';');
const pBox = { console };
vm.runInNewContext(poisoned, pBox);
const pTopo = pBox.SorceryParaTranz.topology;
assert.strictEqual(pTopo.stats().templates, 9152);
for (const synth of ['story.scene0.__body_template__', 'story.scene1.__template__', 'demo.root.__template__']) {
  assert.strictEqual(pTopo.has(synth), false);
  assert.strictEqual(pTopo.get(synth), null);
  assert.strictEqual(pTopo.keysOf(synth), null);
  assert.strictEqual(pTopo.ownersOf(synth), null);
  assert.strictEqual(pTopo.childrenOf(synth), null);
  assert.strictEqual(pTopo.membersOf(synth), null);
}
assert.throws(() => pTopo.has('s2.buildingBlocks.probe.__body_template__'));

// 6. Direct unlzfast, decodeBase64, and pure-JS UTF-8 round-trip + malformed edge cases
const harness = src.replace(
  'return {\n    has(key)',
  'return {\n    __unlzfast: unlzfast, __decodeBase64: decodeBase64, __decodeUtf8Pure: decodeUtf8Pure,\n    has(key)'
);
const hBox = { console };
vm.runInNewContext(harness, hBox);
const { __unlzfast: unlzfast, __decodeBase64: decodeBase64, __decodeUtf8Pure: decodeUtf8Pure } = hBox.SorceryParaTranz.topology;

assert.strictEqual(
  Buffer.from(unlzfast(decodeBase64(lzVectors.lit), lzVectors.litLen)).toString('utf8'),
  'Simple literal block 0123456789!'
);
const rleExpected = Buffer.from(lzVectors.rleRaw, 'base64');
assert.strictEqual(Buffer.compare(Buffer.from(unlzfast(decodeBase64(lzVectors.rle), rleExpected.length)), rleExpected), 0);
const farExpected = Buffer.from(lzVectors.farRaw, 'base64');
assert.strictEqual(Buffer.compare(Buffer.from(unlzfast(decodeBase64(lzVectors.far), farExpected.length)), farExpected), 0);

const utf8Sample = 'Sorcery! 魔法师 — “测试” 🧙';
const utf8Bytes = new Uint8Array(Buffer.from(utf8Sample, 'utf8'));
assert.strictEqual(decodeUtf8Pure(utf8Bytes, 0, utf8Bytes.length), utf8Sample);

for (const [bad, outLen] of [
  [new Uint8Array(0), 10],
  [new Uint8Array([0x05, 1, 2]), 6],       // truncated literal
  [new Uint8Array([0x40]), 4],             // truncated near offset
  [new Uint8Array([0x40, 0]), 4],          // zero near offset
  [new Uint8Array([0x40, 5]), 4],          // out-of-bounds near offset
  [new Uint8Array([0x80, 1]), 4],          // truncated far offset
  [new Uint8Array([0x80, 0, 0]), 4],       // zero far offset
  [new Uint8Array([0x00, 65, 0x7f, 1]), 100], // truncated extra length
  [new Uint8Array([0x00, 65]), 2],         // output shorter than declared
]) {
  assert.throws(() => unlzfast(bad, outLen));
}
for (const badB64 of ['ABC', 'AB!D', 'A===', '\u00ffAAA']) {
  assert.throws(() => decodeBase64(badB64));
}
"""
        proc = subprocess.run(
            [node, "-e", script, str(MODULE_PATH)],
            input=json.dumps({"expected": expected_expanded, "lzVectors": lz_vectors}),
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


if __name__ == "__main__":
    unittest.main()
