"""Generate the synchronous ground-truth topology module for the review userscript."""

from __future__ import annotations

import base64
import json
import re
import sys
import zlib
from pathlib import Path

import orjson

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
    from compiler.packager import locale_compiler as lc
    from compiler.packager.primitives import canonical_pointer
else:
    from . import locale_compiler as lc
    from .primitives import canonical_pointer

_TOKEN = re.compile(r"⟦[^⟦⟧]+⟧")
_STRIP_BASE = re.compile(r"(?:\.\d+-\d+\.root[^.]*\.__body_template__|\.__template__)$")


def _window_slots(row: dict, target: list, start: int, end: int) -> dict[str, int] | None:
    text = row["original"]
    slots: dict[str, int] = {}
    for i in range(start, end):
        node = target[i]
        if type(node) is str:
            if not text.startswith(node):
                return None
            text = text[len(node):]
            continue
        token = _TOKEN.match(text)
        if not token and type(node) is dict and "condition" in node:
            continue
        if type(node) is dict and node.keys() == {"doFuncs"}:
            block = node["doFuncs"][0].get("buildingBlock", "")
            if token and token[0][1:].split(":")[0].lower() == block.replace("_", "").lower():
                slots[token[0]] = i
                text = text[token.end():]
            continue
        if not token:
            return None
        slots[token[0]] = i
        text = text[token.end():]
    return slots if not text else None


def _plan_template(doc: dict, row: dict, adapter: str):
    key = row["key"]
    if key.endswith(".__body_template__"):
        parts = key.split(".")
        path = parts[1:-3]
        start, end = map(int, parts[-3].split("-"))
        target = lc._at(doc, path)
        slots = _window_slots(row, target, start, end)
        if slots is None:
            return None
        return path, target, start, end, slots
    path = lc._path(doc, adapter, key, None)
    target = lc._at(doc, path)
    tokens = _TOKEN.findall(row["original"])
    indices = [i for i, item in enumerate(target) if type(item) is not str]
    if len(indices) != len(tokens):
        return None
    return path, target, 0, len(target), dict(zip(tokens, indices))


def _leaf_stem(template_key: str) -> str:
    stem = _STRIP_BASE.sub("", template_key)
    parts = stem.split(".")
    if len(parts) >= 2 and parts[0] in ("s1", "s2"):
        body = parts[1:]
        if body[0] == "buildingBlocks":
            return "BB." + ".".join(body[1:])
        if body[0] == "stitches":
            return ".".join(p for p in body[1:] if p not in ("stitches", "content"))
    return stem


def _encode_key(key: str, full_base: str, leaf_base: str) -> str:
    if full_base and key.startswith(full_base):
        return "~" + key[len(full_base):]
    if leaf_base and leaf_base != full_base and key.startswith(leaf_base):
        return "^" + key[len(leaf_base):]
    return key


def _encode_ast(node, path: str, leaves: dict[str, str], windows: dict[str, dict[int, tuple[int, str]]],
                full_base: str, leaf_base: str, *, root_slot: bool = False):
    if path in leaves:
        return _encode_key(leaves[path], full_base, leaf_base)
    if type(node) is str:
        return ["$", node]
    if type(node) is list:
        items = []
        nested = windows.get(path, {})
        i = 0
        while i < len(node):
            if i in nested:
                end_i, child_key = nested[i]
                items.append(["T", _encode_key(child_key, full_base, leaf_base)])
                i = end_i
            else:
                item = _encode_ast(node[i], f"{path}/{i}", leaves, windows, full_base, leaf_base)
                if item is not None:
                    items.append(item)
                i += 1
        if not items:
            return None
        return items[0] if len(items) == 1 else ["S", *items]
    if type(node) is dict:
        if "condition" in node:
            then_ast = _encode_ast(node.get("then"), f"{path}/then", leaves, windows, full_base, leaf_base)
            if "otherwise" in node:
                else_ast = _encode_ast(node.get("otherwise"), f"{path}/otherwise", leaves, windows, full_base, leaf_base)
                if not root_slot and then_ast is None and else_ast is None:
                    return None
                return ["?", then_ast, else_ast]
            if not root_slot and then_ast is None:
                return None
            return ["?", then_ast]
        for op, tag in (("cycle", "C"), ("random", "R"), ("sequence", "Q")):
            if op in node:
                arms = [_encode_ast(arm, f"{path}/{op}/{idx}", leaves, windows, full_base, leaf_base)
                        for idx, arm in enumerate(node[op])]
                return [tag, *arms]
        if "tag" in node and node["tag"]:
            return ["G", node["tag"][0]]
        if "buildingBlock" in node:
            return ["B", node["buildingBlock"]]
        if root_slot and "doFuncs" in node and node["doFuncs"]:
            fn = node["doFuncs"][0]
            block = fn.get("buildingBlock", "")
            if block:
                return ["F", block, 1 if fn.get("params") else 0]
    return None


def build_topology_map(repo_root: Path, source_root: Path, utf8_root: Path) -> dict:
    """Build exact template-key -> slot ASTs (and fixed literal keys) map."""
    result: dict = {}
    root = utf8_root / "模版句"
    for adapter, folder, name, routes in lc._documents(repo_root):
        if adapter not in ("fight", "story"):
            continue
        doc_name = name.replace("Reference.json", ".json") if adapter == "story" else name
        member = f"{folder}/{doc_name}"
        doc = orjson.loads((source_root / member).read_bytes())
        if adapter == "story":
            lc._story(doc, (source_root / member.replace(".json", ".inkcontent")).read_bytes())
        lookup = list(doc["stitches"]) if adapter == "story" else None
        for route in routes:
            rows = list(lc._rows(root, route))
            leaves: dict[str, str] = {}
            windows: dict[str, dict[int, tuple[int, str]]] = {}
            templates = []
            for row in rows:
                key = row["key"]
                if not key.endswith((".__template__", ".__body_template__")):
                    try:
                        leaves[canonical_pointer(lc._path(doc, adapter, key, lookup))] = key
                    except Exception:
                        pass
                    continue
                plan = _plan_template(doc, row, adapter)
                if plan is None:
                    continue
                path, target, start, end, slots = plan
                ptr = canonical_pointer(path)
                windows.setdefault(ptr, {})[start] = (end, key)
                templates.append((key, target, ptr, start, end, slots))
            for key, target, ptr, start, end, slots in templates:
                full_base = _STRIP_BASE.sub("", key) + "."
                leaf_base = _leaf_stem(key) + "."
                slot_asts = [
                    _encode_ast(target[idx], f"{ptr}/{idx}", leaves, windows, full_base, leaf_base, root_slot=True)
                    for idx in slots.values()
                ]
                fixed = [
                    _encode_key(leaves[f"{ptr}/{i}"], full_base, leaf_base)
                    for i in range(start, end)
                    if type(target[i]) is str and f"{ptr}/{i}" in leaves
                ] if adapter == "fight" else []
                if key in result:
                    raise ValueError(f"duplicate template key across routes: {key}")
                result[key] = {"s": slot_asts, "f": fixed} if fixed else slot_asts
    return result


_MODULE_TEMPLATE = r'''// sorcery-paratranz-review:module=28-topology
// Compiled ground-truth Ink AST topology for Sorcery 1&2 ParaTranz templates.
// Synchronously inflated on first use with zero network or external files.
(function installTopology(root, factory) {
  'use strict';
  const api = factory();
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.topology = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis), function createTopology() {
  'use strict';

  const PACKED = '__PACKED__';
  const RAW_BYTES = __RAW_BYTES__;
  const STRIP_BASE_RE = /(?:\.\d+-\d+\.root[^.]*\.__body_template__|\.__template__)$/;

  function mayExist(key) {
    if (typeof key !== 'string' || key.length < 4) return false;
    const c0 = key.charCodeAt(0);
    if (c0 === 115) {
      const c1 = key.charCodeAt(1);
      return (c1 === 50 || c1 === 49) && key.charCodeAt(2) === 46;
    }
    if (c0 === 83) {
      return key.startsWith('Sorcery2.') || key.startsWith('Sorcery1.');
    }
    return false;
  }

  // Minimal synchronous RFC 1951 raw-deflate decoder (no async streams needed).
  const LEN_BASE = [3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258];
  const LEN_EXTRA = [0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0];
  const DIST_BASE = [1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577];
  const DIST_EXTRA = [0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13];
  const CL_ORDER = [16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15];

  function buildTree(lengths, start, count) {
    const counts = new Int32Array(16);
    let maxBits = 0;
    for (let i = 0; i < count; i++) {
      const len = lengths[start + i];
      if (len) { counts[len]++; if (len > maxBits) maxBits = len; }
    }
    const tableBits = maxBits < 9 ? (maxBits || 1) : 9;
    const tableSize = 1 << tableBits;
    const fast = new Int32Array(tableSize);
    const offsets = new Int32Array(16);
    for (let b = 1; b < 15; b++) offsets[b + 1] = offsets[b] + counts[b];
    const symbols = new Int32Array(offsets[15] + counts[15]);
    const nextCode = new Int32Array(16);
    let code = 0;
    for (let b = 1; b <= maxBits; b++) {
      code = (code + counts[b - 1]) << 1;
      nextCode[b] = code;
    }
    for (let i = 0; i < count; i++) {
      const len = lengths[start + i];
      if (!len) continue;
      symbols[offsets[len]++] = i;
      const c = nextCode[len]++;
      if (len <= tableBits) {
        let rev = 0;
        for (let x = c, b = 0; b < len; b++) { rev = (rev << 1) | (x & 1); x >>>= 1; }
        const entry = (i << 4) | len;
        const step = 1 << len;
        for (let fill = rev; fill < tableSize; fill += step) fast[fill] = entry;
      }
    }
    return { counts, symbols, maxBits, fast, mask: tableSize - 1 };
  }

  function inflateRaw(src, initialCapacity) {
    const srcLen = src.length;
    let pos = 0, bitBuf = 0, bitCnt = 0;
    const need = n => {
      while (bitCnt < n) {
        if (pos >= srcLen) throw new Error('unexpected EOF');
        bitBuf |= src[pos++] << bitCnt;
        bitCnt += 8;
      }
    };
    const bits = n => { need(n); const v = bitBuf & ((1 << n) - 1); bitBuf >>>= n; bitCnt -= n; return v; };
    const decode = tree => {
      while (bitCnt < 15 && pos < srcLen) {
        bitBuf |= src[pos++] << bitCnt;
        bitCnt += 8;
      }
      const fastEntry = tree.fast[bitBuf & tree.mask];
      if (fastEntry) {
        const len = fastEntry & 15;
        if (bitCnt < len) throw new Error('unexpected EOF');
        bitBuf >>>= len; bitCnt -= len;
        return fastEntry >>> 4;
      }
      let code = 0, first = 0, index = 0;
      const counts = tree.counts, symbols = tree.symbols, maxBits = tree.maxBits;
      for (let len = 1; len <= maxBits; len++) {
        if (!bitCnt) {
          if (pos >= srcLen) throw new Error('unexpected EOF');
          bitBuf = src[pos++]; bitCnt = 8;
        }
        code |= bitBuf & 1; bitBuf >>>= 1; bitCnt--;
        const c = counts[len];
        if (code - c < first) return symbols[index + (code - first)];
        index += c; first = (first + c) << 1; code <<= 1;
      }
      throw new Error('invalid deflate code');
    };
    let fixedLitTree = null, fixedDistTree = null;
    let out = new Uint8Array(initialCapacity || Math.max(srcLen * 4, 4096)), outLen = 0;
    const grow = extra => {
      if (outLen + extra <= out.length) return;
      let next = out.length;
      while (next < outLen + extra) next <<= 1;
      const copy = new Uint8Array(next); copy.set(out.subarray(0, outLen)); out = copy;
    };
    for (let final = 0; !final;) {
      final = bits(1);
      const type = bits(2);
      if (type === 0) {
        pos -= bitCnt >> 3;
        bitBuf = 0; bitCnt = 0;
        if (pos + 4 > srcLen) throw new Error('unexpected EOF');
        const len = src[pos] | (src[pos + 1] << 8);
        const nlen = src[pos + 2] | (src[pos + 3] << 8);
        if ((len ^ 0xffff) !== nlen) throw new Error('invalid stored block length');
        pos += 4;
        if (pos + len > srcLen) throw new Error('unexpected EOF');
        if (outLen + len > out.length) grow(len);
        out.set(src.subarray(pos, pos + len), outLen);
        pos += len; outLen += len;
      } else if (type === 1 || type === 2) {
        let litTree, distTree;
        if (type === 1) {
          if (!fixedLitTree) {
            const fl = new Uint8Array(288);
            fl.fill(8, 0, 144); fl.fill(9, 144, 256); fl.fill(7, 256, 280); fl.fill(8, 280, 288);
            fixedLitTree = buildTree(fl, 0, 288);
            fixedDistTree = buildTree(new Uint8Array(32).fill(5), 0, 32);
          }
          litTree = fixedLitTree; distTree = fixedDistTree;
        } else {
          const hlit = bits(5) + 257, hdist = bits(5) + 1, hclen = bits(4) + 4;
          const clLens = new Uint8Array(19);
          for (let i = 0; i < hclen; i++) clLens[CL_ORDER[i]] = bits(3);
          const clTree = buildTree(clLens, 0, 19);
          const total = hlit + hdist;
          const lens = new Uint8Array(total);
          for (let i = 0; i < total;) {
            const sym = decode(clTree);
            if (sym < 16) lens[i++] = sym;
            else {
              const rep = sym === 16 ? bits(2) + 3 : sym === 17 ? bits(3) + 3 : bits(7) + 11;
              if (sym === 16 && i === 0) throw new Error('invalid repeat code');
              if (i + rep > total) throw new Error('invalid code length repeat');
              const val = sym === 16 ? lens[i - 1] : 0;
              lens.fill(val, i, i + rep); i += rep;
            }
          }
          litTree = buildTree(lens, 0, hlit);
          distTree = buildTree(lens, hlit, hdist);
        }
        for (;;) {
          const sym = decode(litTree);
          if (sym < 256) { if (outLen >= out.length) grow(1); out[outLen++] = sym; }
          else if (sym === 256) break;
          else {
            const li = sym - 257;
            if (li >= 29) throw new Error('invalid length symbol');
            const le = LEN_EXTRA[li];
            const len = LEN_BASE[li] + (le ? bits(le) : 0);
            const dSym = decode(distTree);
            if (dSym >= 30) throw new Error('invalid distance symbol');
            const de = DIST_EXTRA[dSym];
            const dist = DIST_BASE[dSym] + (de ? bits(de) : 0);
            if (dist > outLen) throw new Error('invalid distance');
            if (outLen + len > out.length) grow(len);
            if (dist >= len) {
              out.copyWithin(outLen, outLen - dist, outLen - dist + len);
              outLen += len;
            } else {
              let srcIdx = outLen - dist;
              const endIdx = outLen + len;
              while (outLen < endIdx) out[outLen++] = out[srcIdx++];
            }
          }
        }
      } else {
        throw new Error('invalid deflate block type');
      }
    }
    return out.subarray(0, outLen);
  }

  const B64_LUT = new Int8Array(128).fill(-1);
  for (let i = 0; i < 64; i++) B64_LUT['ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/'.charCodeAt(i)] = i;

  function decodeBase64(b64) {
    let end = b64.length;
    while (end > 0 && b64.charCodeAt(end - 1) === 61) end--;
    const out = new Uint8Array((end * 3) >>> 2);
    let o = 0, i = 0;
    const full = end & ~3;
    for (; i < full; i += 4) {
      const n = (B64_LUT[b64.charCodeAt(i)] << 18) | (B64_LUT[b64.charCodeAt(i + 1)] << 12)
        | (B64_LUT[b64.charCodeAt(i + 2)] << 6) | B64_LUT[b64.charCodeAt(i + 3)];
      out[o++] = (n >>> 16) & 255;
      out[o++] = (n >>> 8) & 255;
      out[o++] = n & 255;
    }
    if (i < end) {
      const a = B64_LUT[b64.charCodeAt(i)], b = B64_LUT[b64.charCodeAt(i + 1)];
      const c = i + 2 < end ? B64_LUT[b64.charCodeAt(i + 2)] : 0;
      const n = (a << 18) | (b << 12) | (c << 6);
      out[o++] = (n >>> 16) & 255;
      if (i + 2 < end) out[o++] = (n >>> 8) & 255;
    }
    return out;
  }

  function leafStem(key) {
    const stem = key.replace(STRIP_BASE_RE, '');
    const parts = stem.split('.');
    if (parts.length >= 2 && (parts[0] === 's1' || parts[0] === 's2')) {
      if (parts[1] === 'buildingBlocks') return 'BB.' + parts.slice(2).join('.');
      if (parts[1] === 'stitches') return parts.slice(2).filter(p => p !== 'stitches' && p !== 'content').join('.');
    }
    return stem;
  }

  function decodeKey(encoded, fullBase, leafBase) {
    if (encoded[0] === '~') return fullBase + encoded.slice(1);
    if (encoded[0] === '^') return leafBase + encoded.slice(1);
    return encoded;
  }

  let rawMap = null;
  let expandedCache = null;
  let keysCache = null;
  let reverseBuilt = false;
  let ownersByKey = null;
  let childrenByKey = null;
  let membersByKey = null;

  function ensureRaw() {
    if (rawMap) return rawMap;
    const compressed = typeof Buffer === 'function' ? Buffer.from(PACKED, 'base64') : decodeBase64(PACKED);
    const bytes = inflateRaw(compressed, RAW_BYTES);
    let json;
    if (typeof TextDecoder === 'function') {
      json = new TextDecoder().decode(bytes);
    } else {
      let s = '', high = false;
      for (let i = 0; i < bytes.length; i++) {
        if (bytes[i] >= 128) { high = true; break; }
      }
      for (let i = 0; i < bytes.length; i += 16384) {
        s += String.fromCharCode.apply(null, bytes.subarray(i, Math.min(i + 16384, bytes.length)));
      }
      json = high ? decodeURIComponent(escape(s)) : s;
    }
    const map = new Map();
    if (json.length >= 4 && json.charCodeAt(0) === 123 && json.charCodeAt(1) === 10) {
      let start = 2;
      const end = json.length - 2;
      while (start < end) {
        let nl = json.indexOf('\n', start);
        if (nl < 0) nl = end;
        const sep = json.indexOf('":', start);
        if (sep > start) {
          const valEnd = json.charCodeAt(nl - 1) === 44 ? nl - 1 : nl;
          map.set(json.slice(start + 1, sep), json.slice(sep + 2, valEnd));
        }
        start = nl + 1;
      }
    } else {
      const parsed = JSON.parse(json);
      for (const k of Object.keys(parsed)) map.set(k, parsed[k]);
    }
    rawMap = map;
    expandedCache = new Map();
    keysCache = new Map();
    return rawMap;
  }

  function rawEntry(templateKey) {
    const data = ensureRaw();
    let raw = data.get(templateKey);
    if (raw === undefined) return null;
    if (typeof raw === 'string') {
      raw = JSON.parse(raw);
      data.set(templateKey, raw);
    }
    return raw;
  }

  function collectKeys(node, fullBase, leafBase, leaves, children) {
    if (node == null) return;
    if (typeof node === 'string') { leaves.push(decodeKey(node, fullBase, leafBase)); return; }
    const tag = node[0];
    if (tag === '$' || tag === 'G' || tag === 'B' || tag === 'F') return;
    if (tag === 'T') { children.push(decodeKey(node[1], fullBase, leafBase)); return; }
    for (let i = 1; i < node.length; i++) collectKeys(node[i], fullBase, leafBase, leaves, children);
  }

  function keysOf(templateKey) {
    if (!mayExist(templateKey)) return null;
    if (keysCache) {
      const cached = keysCache.get(templateKey);
      if (cached) return cached;
    }
    const raw = rawEntry(templateKey);
    if (!raw) return null;
    const rawSlots = Array.isArray(raw) ? raw : raw.s;
    const rawFixed = Array.isArray(raw) ? [] : raw.f;
    const fullBase = templateKey.replace(STRIP_BASE_RE, '') + '.';
    const leafBase = leafStem(templateKey) + '.';
    const leaves = [], children = [];
    for (let i = 0; i < rawSlots.length; i++) collectKeys(rawSlots[i], fullBase, leafBase, leaves, children);
    const fixed = rawFixed.map(k => decodeKey(k, fullBase, leafBase));
    const entry = { slotCount: rawSlots.length, leaves, children, fixed };
    keysCache.set(templateKey, entry);
    return entry;
  }

  function expandNode(node, fullBase, leafBase, leavesOut, childrenOut) {
    if (node == null) return null;
    if (typeof node === 'string') {
      const k = decodeKey(node, fullBase, leafBase);
      leavesOut.push(k);
      return k;
    }
    const tag = node[0];
    if (tag === '$' || tag === 'G' || tag === 'B' || tag === 'F') return node;
    if (tag === 'T') {
      const k = decodeKey(node[1], fullBase, leafBase);
      childrenOut.push(k);
      return ['T', k];
    }
    const copy = [tag];
    for (let i = 1; i < node.length; i++) {
      copy.push(expandNode(node[i], fullBase, leafBase, leavesOut, childrenOut));
    }
    return copy;
  }

  function get(templateKey) {
    if (!mayExist(templateKey)) return null;
    if (expandedCache) {
      const cached = expandedCache.get(templateKey);
      if (cached) return cached;
    }
    const raw = rawEntry(templateKey);
    if (!raw) return null;
    const rawSlots = Array.isArray(raw) ? raw : raw.s;
    const rawFixed = Array.isArray(raw) ? [] : raw.f;
    const fullBase = templateKey.replace(STRIP_BASE_RE, '') + '.';
    const leafBase = leafStem(templateKey) + '.';
    const allLeaves = [];
    const allChildren = [];
    const slots = rawSlots.map(ast => {
      const slotLeaves = [];
      const slotChildren = [];
      const expanded = expandNode(ast, fullBase, leafBase, slotLeaves, slotChildren);
      for (const k of slotLeaves) allLeaves.push(k);
      for (const k of slotChildren) allChildren.push(k);
      return { ast: expanded, leaves: slotLeaves, children: slotChildren };
    });
    const fixed = rawFixed.map(k => decodeKey(k, fullBase, leafBase));
    const entry = { key: templateKey, slots, fixed, leaves: allLeaves, children: allChildren };
    expandedCache.set(templateKey, entry);
    return entry;
  }

  function ensureReverse() {
    if (reverseBuilt) return;
    reverseBuilt = true;
    const data = ensureRaw();
    ownersByKey = new Map();
    childrenByKey = new Map();
    membersByKey = new Map();
    const addOwner = (memberKey, ownerKey) => {
      let list = ownersByKey.get(memberKey);
      if (!list) ownersByKey.set(memberKey, list = []);
      if (!list.includes(ownerKey)) list.push(ownerKey);
    };
    const walkRaw = (node, fullBase, leafBase, ownerKey, members, children) => {
      if (node == null) return;
      if (typeof node === 'string') {
        const k = decodeKey(node, fullBase, leafBase);
        members.push(k);
        addOwner(k, ownerKey);
        return;
      }
      const tag = node[0];
      if (tag === '$' || tag === 'G' || tag === 'B' || tag === 'F') return;
      if (tag === 'T') {
        const k = decodeKey(node[1], fullBase, leafBase);
        members.push(k);
        children.push(k);
        addOwner(k, ownerKey);
        return;
      }
      for (let i = 1; i < node.length; i++) walkRaw(node[i], fullBase, leafBase, ownerKey, members, children);
    };
    for (const [templateKey, stored] of data) {
      let raw = stored;
      if (typeof raw === 'string') {
        raw = JSON.parse(raw);
        data.set(templateKey, raw);
      }
      const rawSlots = Array.isArray(raw) ? raw : raw.s;
      const rawFixed = Array.isArray(raw) ? [] : raw.f;
      const fullBase = templateKey.replace(STRIP_BASE_RE, '') + '.';
      const leafBase = leafStem(templateKey) + '.';
      const members = [];
      const children = [];
      for (let i = 0; i < rawSlots.length; i++) {
        walkRaw(rawSlots[i], fullBase, leafBase, templateKey, members, children);
      }
      for (let i = 0; i < rawFixed.length; i++) {
        const k = decodeKey(rawFixed[i], fullBase, leafBase);
        members.push(k);
        addOwner(k, templateKey);
      }
      membersByKey.set(templateKey, members);
      if (children.length) childrenByKey.set(templateKey, children);
    }
  }

  return {
    has(key) { return mayExist(key) && ensureRaw().has(key); },
    get,
    keysOf,
    ownersOf(key) {
      if (!key || typeof key !== 'string') return null;
      if ((key.endsWith('.__body_template__') || key.endsWith('.__template__')) && !mayExist(key)) return null;
      ensureReverse();
      return ownersByKey.get(key) || null;
    },
    childrenOf(key) { if (!mayExist(key)) return null; ensureReverse(); return childrenByKey.get(key) || null; },
    membersOf(key) { if (!mayExist(key)) return null; ensureReverse(); return membersByKey.get(key) || null; },
    stats() { return { templates: ensureRaw().size, packedChars: PACKED.length }; },
  };
});
'''


def write_topology_module(repo_root: Path, source_root: Path, utf8_root: Path, output_path: Path) -> dict:
    topology = build_topology_map(repo_root, source_root, utf8_root)
    if topology:
        lines = [
            f"{json.dumps(k, ensure_ascii=False)}:{json.dumps(v, ensure_ascii=False, separators=(',', ':'))}"
            for k, v in topology.items()
        ]
        raw = ("{\n" + ",\n".join(lines) + "\n}").encode("utf-8")
    else:
        raw = b"{}"
    compressor = zlib.compressobj(9, zlib.DEFLATED, -15)
    compressed = compressor.compress(raw) + compressor.flush()
    packed = base64.b64encode(compressed).decode("ascii")
    output = _MODULE_TEMPLATE.replace("__PACKED__", packed).replace("__RAW_BYTES__", str(len(raw)))
    output_path.write_text(output, encoding="utf-8", newline="\n")
    return {
        "templates": len(topology),
        "raw_bytes": len(raw),
        "compressed_bytes": len(compressed),
        "module_bytes": len(output.encode("utf-8")),
    }


if __name__ == "__main__":
    repo = Path(__file__).resolve().parents[2]
    info = write_topology_module(
        repo,
        repo / "localization/source",
        repo / "utf8",
        repo / "review-script/userscript/28-topology.js",
    )
    print(json.dumps(info))
