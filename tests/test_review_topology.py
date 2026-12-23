from __future__ import annotations

import base64
import json
import re
import shutil
import subprocess
import tempfile
import unittest
import zlib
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
        match = re.search(r"const PACKED = '([^']+)';", source)
        self.assertIsNotNone(match, "PACKED payload constant missing from 28-topology.js")
        raw_bytes = zlib.decompress(base64.b64decode(match.group(1)), -15)
        decoded = json.loads(raw_bytes.decode("utf-8"))
        self.assertEqual(decoded, self.topology)

        node = shutil.which("node")
        if not node:
            self.skipTest("node executable not available")

        script = r"""
const fs = require('fs');
const vm = require('vm');
const zlib = require('zlib');
const assert = require('assert');

const modulePath = process.argv[1];
const src = fs.readFileSync(modulePath, 'utf8');
const packed = src.match(/const PACKED = '([^']+)';/)[1];
const expectedBuf = zlib.inflateRawSync(Buffer.from(packed, 'base64'));
const expectedObj = JSON.parse(expectedBuf.toString('utf8'));
const expectedKeys = Object.keys(expectedObj);
assert.strictEqual(expectedKeys.length, 9152);

// 1. Bare VM check (no Buffer / atob / TextDecoder)
const bare = { console };
vm.runInNewContext(src, bare);
const topo = bare.SorceryParaTranz.topology;
assert.strictEqual(topo.stats().templates, 9152);

// 2. Round-trip every template key and verify slot counts + decoded ASTs match Python output
const STRIP_BASE_RE = /(?:\.\d+-\d+\.root[^.]*\.__body_template__|\.__template__)$/;
const leafStem = key => {
  const stem = key.replace(STRIP_BASE_RE, '');
  const parts = stem.split('.');
  if (parts.length >= 2 && (parts[0] === 's1' || parts[0] === 's2')) {
    if (parts[1] === 'buildingBlocks') return 'BB.' + parts.slice(2).join('.');
    if (parts[1] === 'stitches') return parts.slice(2).filter(p => p !== 'stitches' && p !== 'content').join('.');
  }
  return stem;
};
const decodeKey = (enc, fb, lb) => enc[0] === '~' ? fb + enc.slice(1) : (enc[0] === '^' ? lb + enc.slice(1) : enc);
const expand = (node, fb, lb) => {
  if (node == null) return null;
  if (typeof node === 'string') return decodeKey(node, fb, lb);
  const tag = node[0];
  if (tag === '$' || tag === 'G' || tag === 'B' || tag === 'F') return node;
  if (tag === 'T') return ['T', decodeKey(node[1], fb, lb)];
  return [tag, ...node.slice(1).map(c => expand(c, fb, lb))];
};

for (let i = 0; i < expectedKeys.length; i++) {
  const k = expectedKeys[i];
  assert.strictEqual(topo.has(k), true, 'missing key ' + k);
  const raw = expectedObj[k];
  const rawSlots = Array.isArray(raw) ? raw : raw.s;
  const rawFixed = Array.isArray(raw) ? [] : raw.f;
  const ko = topo.keysOf(k);
  assert.strictEqual(ko.slotCount, rawSlots.length, 'slotCount mismatch ' + k);
  if (i % 17 === 0 || rawFixed.length > 0) {
    const entry = topo.get(k);
    const fb = k.replace(STRIP_BASE_RE, '') + '.';
    const lb = leafStem(k) + '.';
    assert.strictEqual(entry.slots.length, rawSlots.length);
    for (let s = 0; s < rawSlots.length; s++) {
      assert.strictEqual(JSON.stringify(entry.slots[s].ast), JSON.stringify(expand(rawSlots[s], fb, lb)), 'AST mismatch ' + k + '[' + s + ']');
    }
    assert.strictEqual(JSON.stringify(entry.fixed), JSON.stringify(rawFixed.map(f => decodeKey(f, fb, lb))), 'fixed mismatch ' + k);
  }
}

// 3. Real non-Sorcery-prefixed leaf keys still resolve via ownersOf()
for (const leafKey of ['BB.print_num.0.else.0.else.0.then.0.then.0', 'L4_1_then_0', 'L5_repeat_0_cycle_0_0']) {
  const owners = topo.ownersOf(leafKey);
  assert.ok(Array.isArray(owners) && owners.length > 0, 'ownersOf failed for ' + leafKey);
  for (const ownerKey of owners) {
    assert.strictEqual(topo.has(ownerKey), true);
    assert.ok(topo.membersOf(ownerKey).includes(leafKey));
  }
}

// 4. Prefix gate: synthetic keys never inflate PACKED
const poisoned = src.replace(/const PACKED = '[^']+';/, "const PACKED = 'INVALID!';");
const pBox = { console };
vm.runInNewContext(poisoned, pBox);
const pTopo = pBox.SorceryParaTranz.topology;
for (const synth of ['story.scene0.__body_template__', 'story.scene1.__template__', 'demo.root.__template__']) {
  assert.strictEqual(pTopo.has(synth), false);
  assert.strictEqual(pTopo.get(synth), null);
  assert.strictEqual(pTopo.keysOf(synth), null);
  assert.strictEqual(pTopo.ownersOf(synth), null);
  assert.strictEqual(pTopo.childrenOf(synth), null);
  assert.strictEqual(pTopo.membersOf(synth), null);
}
assert.throws(() => pTopo.has('s2.probe.__body_template__'));

// 5. Direct inflateRaw byte-for-byte match + stored/fixed/mixed/malformed edge cases
const harness = src.replace('return {\n    has(key)', 'return {\n    __inflateRaw: inflateRaw, __decodeBase64: decodeBase64,\n    has(key)');
const hBox = { console };
vm.runInNewContext(harness, hBox);
const { __inflateRaw: inflateRaw, __decodeBase64: decodeBase64 } = hBox.SorceryParaTranz.topology;
assert.strictEqual(Buffer.compare(Buffer.from(inflateRaw(decodeBase64(packed), expectedBuf.length)), expectedBuf), 0);

const storedPayload = Buffer.from('Stored block data! '.repeat(2000), 'utf8');
assert.strictEqual(Buffer.compare(Buffer.from(inflateRaw(zlib.deflateRawSync(storedPayload, { level: 0 }))), storedPayload), 0);

const fixedPayload = Buffer.from('Fixed Huffman block 0123456789! '.repeat(300), 'utf8');
assert.strictEqual(Buffer.compare(Buffer.from(inflateRaw(zlib.deflateRawSync(fixedPayload, { strategy: zlib.constants.Z_FIXED }))), fixedPayload), 0);

for (const bad of [
  new Uint8Array(0),
  new Uint8Array([0]),
  new Uint8Array([0, 0, 0, 0, 0]),
  new Uint8Array([0x06]),
  decodeBase64(packed).subarray(0, 64),
  decodeBase64(packed).subarray(0, decodeBase64(packed).length - 1),
]) {
  assert.throws(() => inflateRaw(bad));
}
"""
        proc = subprocess.run(
            [node, "-e", script, str(MODULE_PATH)],
            capture_output=True,
            text=True,
            timeout=30,
            check=False,
        )
        self.assertEqual(
            proc.returncode,
            0,
            f"Node round-trip failed:\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}",
        )


if __name__ == "__main__":
    unittest.main()
