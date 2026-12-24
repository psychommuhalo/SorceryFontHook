"""Generate the synchronous ground-truth topology module for the review userscript."""

from __future__ import annotations

import base64
import json
import re
import sys
from collections import Counter, defaultdict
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


_LEAF_SEG_MAP = {
    "otherwise": "else",
    "sequence": "seq",
    "cycle": "cyc",
    "random": "rand",
}


def _shard_id_of(key: str) -> str:
    if key.startswith("s2.buildingBlocks."):
        return "s2b"
    if key.startswith("s2.stitches."):
        c = key[12:13].lower()
        if c <= "g":
            return "s2a"
        if c <= "o":
            return "s2h"
        if c == "p":
            return "s2p"
        return "s2r"
    if key.startswith("Sorcery2.Sorcery2."):
        return "s2c"
    if key.startswith("Sorcery2."):
        return "f2"
    if key.startswith("s1."):
        return "s1"
    if key.startswith("Sorcery1.Sorcery1_Localization."):
        return "s1c"
    if key.startswith("Sorcery1."):
        return "f1"
    raise ValueError(f"unsupported template key shard: {key}")


def _decode_encoded_key(encoded: str, full_base: str, leaf_base: str) -> str:
    if encoded.startswith("~"):
        return full_base + encoded[1:]
    if encoded.startswith("^"):
        return leaf_base + encoded[1:]
    return encoded


def _leaf_stem_v2(template_key: str) -> str:
    stem = _STRIP_BASE.sub("", template_key)
    parts = stem.split(".")
    if len(parts) >= 2:
        p0 = parts[0]
        body = None
        if p0 in ("s1", "s2"):
            body = parts[1:]
        elif p0 == "Sorcery2" and len(parts) >= 3 and parts[1] == "Sorcery2":
            body = parts[2:]
        elif p0 == "Sorcery1" and len(parts) >= 3 and parts[1] == "Sorcery1_Localization":
            body = parts[2:]
        if body:
            if body[0] == "buildingBlocks":
                return "BB." + ".".join(_LEAF_SEG_MAP.get(p, p) for p in body[1:])
            if body[0] == "stitches":
                return ".".join(
                    _LEAF_SEG_MAP.get(p, p) for p in body[1:] if p not in ("stitches", "content")
                )
    return stem


def _prefix2(key: str) -> str:
    i = key.find(".")
    if i < 0:
        return key
    j = key.find(".", i + 1)
    return key[:j] if j >= 0 else key[:i]


def _hash_prefix2(text: str) -> tuple[int, int]:
    h1 = 2166136261
    h2 = 0x9E3779B9
    for ch in text:
        c = ord(ch)
        h1 = ((h1 ^ c) * 16777619) & 0xFFFFFFFF
        h2 = ((h2 ^ (c + 31)) * 2246822519) & 0xFFFFFFFF
    h1 = (h1 ^ (h1 >> 16)) & 0xFFFFFFFF
    h2 = ((h2 ^ (h2 >> 16)) | 1) & 0xFFFFFFFF
    return h1, h2


def _put_uvarint(buf: bytearray, n: int) -> None:
    while n >= 0x80:
        buf.append((n & 0x7F) | 0x80)
        n >>= 7
    buf.append(n)


def _put_str(buf: bytearray, s: str) -> None:
    raw = s.encode("utf-8")
    _put_uvarint(buf, len(raw))
    buf.extend(raw)


def _lzfast_compress(data: bytes) -> bytes:
    """Byte-aligned LZ77 compressor (1-byte near offset, 2-byte far offset).

    Token format:
      0x00..0x3f: literal run of (b + 1) bytes (1..64)
      0x40..0x7f: near match (1-byte offset 1..255), len = (b & 0x3f) + 3
                  (if b == 0x7f: append extra bytes while == 255 -> 66+)
      0x80..0xff: far match (2-byte LE offset 1..65535), len = (b & 0x7f) + 3
                  (if b == 0xff: append extra bytes while == 255 -> 130+)
    """
    n = len(data)
    if n == 0:
        return b""
    out = bytearray()
    chains: dict[bytes, list[int]] = {}
    i = 0
    lit_start = 0
    limit = n - 3

    def flush_lits(end: int) -> None:
        nonlocal lit_start
        p = lit_start
        while p < end:
            chunk = min(end - p, 64)
            out.append(chunk - 1)
            out.extend(data[p:p + chunk])
            p += chunk
        lit_start = end

    def best_match(pos: int) -> tuple[int, int, int]:
        if pos > limit:
            return 0, 0, 0
        cands = chains.get(data[pos:pos + 3])
        if not cands:
            return 0, 0, 0
        best_s = 0
        best_l = 0
        best_o = 0
        for c in reversed(cands[-64:]):
            off = pos - c
            if off > 65535:
                break
            cost = 2 if off <= 255 else 3
            if (
                best_l >= 3
                and pos + best_l < n
                and data[c + best_l] != data[pos + best_l]
                and cost >= (2 if best_o <= 255 else 3)
            ):
                continue
            length = 3
            max_l = min(n - pos, 512)
            while length < max_l and data[c + length] == data[pos + length]:
                length += 1
            score = length - cost
            if score > best_s or (score == best_s and length > best_l):
                best_s = score
                best_l = length
                best_o = off
                if length >= 256:
                    break
        return best_s, best_l, best_o

    def add_pos(pos: int) -> None:
        if pos <= limit:
            h = data[pos:pos + 3]
            lst = chains.get(h)
            if lst is None:
                chains[h] = [pos]
            else:
                lst.append(pos)
                if len(lst) > 128:
                    del lst[:64]

    while i <= limit:
        score, ml, mo = best_match(i)
        if score >= 1:
            add_pos(i)
            score2, _, _ = best_match(i + 1)
            if score2 > score + 1:
                i += 1
                continue
            flush_lits(i)
            if mo <= 255 and ml <= 65:
                out.append(0x40 | (ml - 3))
                out.append(mo)
            elif mo <= 255:
                out.append(0x7F)
                out.append(mo)
                rem = ml - 66
                while rem >= 255:
                    out.append(255)
                    rem -= 255
                out.append(rem)
            elif ml <= 129:
                out.append(0x80 | (ml - 3))
                out.append(mo & 255)
                out.append(mo >> 8)
            else:
                out.append(0xFF)
                out.append(mo & 255)
                out.append(mo >> 8)
                rem = ml - 130
                while rem >= 255:
                    out.append(255)
                    rem -= 255
                out.append(rem)
            for k in range(i + 1, i + ml):
                add_pos(k)
            i += ml
            lit_start = i
        else:
            add_pos(i)
            i += 1
    flush_lits(n)
    return bytes(out)


def _encode_shards(topology: dict) -> tuple[dict[str, dict], int, int]:
    """Encode topology map into independent binary + LZfast shards with Bloom filters."""
    canonical: dict[str, dict[str, tuple[list, list]]] = defaultdict(dict)
    for key, val in topology.items():
        fb = _STRIP_BASE.sub("", key) + "."
        old_lb = _leaf_stem(key) + "."

        def expand(node):
            if node is None:
                return None
            if type(node) is str:
                return _decode_encoded_key(node, fb, old_lb)
            tag = node[0]
            if tag in ("$", "G", "B", "F"):
                return node
            if tag == "T":
                return ["T", _decode_encoded_key(node[1], fb, old_lb)]
            return [tag, *[expand(c) for c in node[1:]]]

        slots = val if type(val) is list else val["s"]
        fixed = [] if type(val) is list else val["f"]
        canonical[_shard_id_of(key)][key] = (
            [expand(s) for s in slots],
            [_decode_encoded_key(f, fb, old_lb) for f in fixed],
        )

    preferred_affixes = {
        "s2b": ("s2.buildingBlocks.", ".__body_template__"),
        "s2a": ("s2.stitches.", ".__body_template__"),
        "s2h": ("s2.stitches.", ".__body_template__"),
        "s2p": ("s2.stitches.", ".__body_template__"),
        "s2r": ("s2.stitches.", ".__body_template__"),
        "s2c": ("Sorcery2.Sorcery2.", ".__template__"),
        "f2": ("Sorcery2.", ".__template__"),
        "s1": ("s1.", ".__body_template__"),
        "s1c": ("Sorcery1.Sorcery1_Localization.", ".__template__"),
        "f1": ("Sorcery1.", ".__template__"),
    }

    shards_out: dict[str, dict] = {}
    total_raw = 0
    total_comp = 0

    for sid in sorted(canonical):
        entries = canonical[sid]
        raw_keys = list(entries)
        cand_pre, cand_suf = preferred_affixes.get(sid, ("", ""))
        pre = cand_pre if cand_pre and all(k.startswith(cand_pre) for k in raw_keys) else ""
        suf = cand_suf if cand_suf and all(k.endswith(cand_suf) and len(k) >= len(pre) + len(cand_suf) for k in raw_keys) else ""
        keys = sorted(raw_keys, key=lambda k: k[len(pre):len(k) - len(suf) if suf else len(k)])
        sub_keys = [k[len(pre):len(k) - len(suf) if suf else len(k)] for k in keys]
        key_to_idx = {k: i for i, k in enumerate(keys)}

        pool_freq: Counter[str] = Counter()
        member_p2: set[str] = set()

        def scan_member(full: str, fb: str, lb: str) -> None:
            member_p2.add(_prefix2(full))
            if full.startswith(fb):
                pool_freq[full[len(fb):]] += 1
            elif full.startswith(lb):
                pool_freq[full[len(lb):]] += 1

        def scan_ast(node, fb: str, lb: str) -> None:
            if node is None:
                return
            if type(node) is str:
                scan_member(node, fb, lb)
                return
            tag = node[0]
            if tag == "T":
                member_p2.add(_prefix2(node[1]))
                if node[1] not in key_to_idx:
                    if node[1].startswith(fb):
                        pool_freq[node[1][len(fb):]] += 1
                    elif node[1].startswith(lb):
                        pool_freq[node[1][len(lb):]] += 1
            elif tag in ("$", "G", "B", "F"):
                pool_freq[node[1]] += 1
            else:
                for child in node[1:]:
                    scan_ast(child, fb, lb)

        for k in keys:
            fb = _STRIP_BASE.sub("", k) + "."
            lb = _leaf_stem_v2(k) + "."
            slots, fixed = entries[k]
            for s in slots:
                scan_ast(s, fb, lb)
            for f in fixed:
                scan_member(f, fb, lb)

        pool = [s for s, _ in pool_freq.most_common()]
        for s in pool:
            if "\0" in s:
                raise ValueError(f"NUL character in pool string: {s!r}")
        for s in sub_keys:
            if "\0" in s:
                raise ValueError(f"NUL character in template key: {s!r}")
        pool_idx = {s: i for i, s in enumerate(pool)}

        pool_bytes = "\0".join(pool).encode("utf-8")
        keys_bytes = "\0".join(sub_keys).encode("utf-8")
        len_buf = bytearray()
        body_buf = bytearray()

        def enc_key_ref(buf: bytearray, full: str, fb: str, lb: str, op_base: int) -> None:
            if full.startswith(fb):
                buf.append(op_base)
                _put_uvarint(buf, pool_idx[full[len(fb):]])
            elif full.startswith(lb):
                buf.append(op_base + 1)
                _put_uvarint(buf, pool_idx[full[len(lb):]])
            else:
                buf.append(op_base + 2)
                _put_str(buf, full)

        def enc_ast(buf: bytearray, node, fb: str, lb: str) -> None:
            if node is None:
                buf.append(0)
                return
            if type(node) is str:
                enc_key_ref(buf, node, fb, lb, 1)
                return
            tag = node[0]
            if tag == "T":
                idx = key_to_idx.get(node[1])
                if idx is not None:
                    buf.append(4)
                    _put_uvarint(buf, idx)
                else:
                    buf.append(5)
                    _put_str(buf, node[1])
            elif tag == "$":
                buf.append(6)
                _put_uvarint(buf, pool_idx[node[1]])
            elif tag == "G":
                buf.append(7)
                _put_uvarint(buf, pool_idx[node[1]])
            elif tag == "B":
                buf.append(8)
                _put_uvarint(buf, pool_idx[node[1]])
            elif tag == "F":
                buf.append(10 if node[2] else 9)
                _put_uvarint(buf, pool_idx[node[1]])
            elif tag == "?":
                if len(node) == 2:
                    buf.append(11)
                    enc_ast(buf, node[1], fb, lb)
                else:
                    buf.append(12)
                    enc_ast(buf, node[1], fb, lb)
                    enc_ast(buf, node[2], fb, lb)
            else:
                buf.append({"S": 13, "C": 14, "R": 15, "Q": 16}[tag])
                _put_uvarint(buf, len(node) - 1)
                for child in node[1:]:
                    enc_ast(buf, child, fb, lb)

        for k in keys:
            fb = _STRIP_BASE.sub("", k) + "."
            lb = _leaf_stem_v2(k) + "."
            slots, fixed = entries[k]
            b0 = len(body_buf)
            _put_uvarint(body_buf, len(slots))
            for s in slots:
                enc_ast(body_buf, s, fb, lb)
            for f in fixed:
                enc_key_ref(body_buf, f, fb, lb, 17)
            _put_uvarint(len_buf, len(body_buf) - b0)

        has_non_ascii = any(b >= 128 for b in pool_bytes) or any(b >= 128 for b in keys_bytes)
        if not has_non_ascii:
            for k in keys:
                slots, fixed = entries[k]
                def _has_hi(node) -> bool:
                    if node is None:
                        return False
                    if type(node) is str:
                        return not node.isascii()
                    tag = node[0]
                    if tag in ("$", "G", "B", "F", "T"):
                        return not node[1].isascii()
                    return any(_has_hi(c) for c in node[1:])
                if any(_has_hi(s) for s in slots) or any(not f.isascii() for f in fixed):
                    has_non_ascii = True
                    break
        raw = bytearray([1 if has_non_ascii else 0])
        _put_uvarint(raw, len(keys))
        _put_uvarint(raw, len(pool_bytes))
        _put_uvarint(raw, len(keys_bytes))
        raw.extend(pool_bytes)
        raw.extend(keys_bytes)
        raw.extend(len_buf)
        raw.extend(body_buf)

        comp = _lzfast_compress(bytes(raw))
        total_raw += len(raw)
        total_comp += len(comp)

        bits = 64
        while bits < len(member_p2) * 16:
            bits <<= 1
        mask = bits - 1
        bloom = bytearray(bits >> 3)
        for p2 in member_p2:
            h1, h2 = _hash_prefix2(p2)
            for k in range(4):
                idx = (h1 + k * h2) & mask
                bloom[idx >> 3] |= 1 << (idx & 7)

        shards_out[sid] = {
            "p": base64.b64encode(comp).decode("ascii"),
            "n": len(raw),
            "c": len(keys),
            "a": pre,
            "z": suf,
            "b": base64.b64encode(bytes(bloom)).decode("ascii"),
            "m": mask,
        }

    return shards_out, total_raw, total_comp


_MODULE_TEMPLATE = r'''// sorcery-paratranz-review:module=28-topology
// Compiled ground-truth Ink AST topology for Sorcery 1&2 ParaTranz templates.
// Sharded binary + byte-aligned LZ format: synchronously decoded per shard on
// first use with zero JSON.parse, zero network, and zero external files.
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

  const SHARDS = __SHARDS__;
  const SHARD_IDS = Object.keys(SHARDS);
  const TOTAL_TEMPLATES = __TOTAL_TEMPLATES__;
  const TOTAL_PACKED_CHARS = __TOTAL_PACKED_CHARS__;
  const STRIP_BASE_RE = /(?:\.\d+-\d+\.root[^.]*\.__body_template__|\.__template__)$/;

  function shardIdOf(key) {
    if (typeof key !== 'string' || key.length < 4) return null;
    const c0 = key.charCodeAt(0);
    if (c0 === 115) { // 's'
      const c1 = key.charCodeAt(1);
      if (key.charCodeAt(2) !== 46) return null;
      if (c1 === 50) { // 's2.'
        if (key.startsWith('s2.stitches.')) {
          const ch = key.charCodeAt(12) | 32;
          if (ch <= 103) return 's2a'; // <= 'g'
          if (ch <= 111) return 's2h'; // <= 'o'
          return ch === 112 ? 's2p' : 's2r'; // 'p' vs > 'p'
        }
        if (key.startsWith('s2.buildingBlocks.')) return 's2b';
        return 's2a';
      }
      if (c1 === 49) return 's1';
      return null;
    }
    if (c0 === 83) { // 'S'
      if (key.startsWith('Sorcery2.')) {
        return key.startsWith('Sorcery2.Sorcery2.') ? 's2c' : 'f2';
      }
      if (key.startsWith('Sorcery1.')) {
        return key.startsWith('Sorcery1.Sorcery1_Localization.') ? 's1c' : 'f1';
      }
    }
    return null;
  }

  const B64_LUT = new Int8Array(128).fill(-1);
  for (let i = 0; i < 64; i++) {
    B64_LUT['ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/'.charCodeAt(i)] = i;
  }

  function decodeBase64(b64) {
    let end = b64.length;
    if (end & 3) throw new Error('invalid base64 length');
    while (end > 0 && b64.charCodeAt(end - 1) === 61) end--;
    const out = new Uint8Array((end * 3) >>> 2);
    let o = 0, i = 0;
    const full = end & ~3;
    for (; i < full; i += 4) {
      const c0 = b64.charCodeAt(i), c1 = b64.charCodeAt(i + 1),
            c2 = b64.charCodeAt(i + 2), c3 = b64.charCodeAt(i + 3);
      if ((c0 | c1 | c2 | c3) >= 128) throw new Error('invalid base64');
      const a = B64_LUT[c0], b = B64_LUT[c1], c = B64_LUT[c2], d = B64_LUT[c3];
      if ((a | b | c | d) < 0) throw new Error('invalid base64');
      const n = (a << 18) | (b << 12) | (c << 6) | d;
      out[o++] = (n >>> 16) & 255;
      out[o++] = (n >>> 8) & 255;
      out[o++] = n & 255;
    }
    if (i < end) {
      const rem = end - i;
      if (rem < 2) throw new Error('invalid base64');
      const c0 = b64.charCodeAt(i), c1 = b64.charCodeAt(i + 1);
      const c2 = rem === 3 ? b64.charCodeAt(i + 2) : 65;
      if ((c0 | c1 | c2) >= 128) throw new Error('invalid base64');
      const a = B64_LUT[c0], b = B64_LUT[c1], c = rem === 3 ? B64_LUT[c2] : 0;
      if ((a | b | c) < 0) throw new Error('invalid base64');
      const n = (a << 18) | (b << 12) | (c << 6);
      out[o++] = (n >>> 16) & 255;
      if (rem === 3) out[o++] = (n >>> 8) & 255;
    }
    return out;
  }

  function decodeB64Fast(b64) {
    if (typeof Buffer === 'function') return Buffer.from(b64, 'base64');
    if (typeof Uint8Array.fromBase64 === 'function') return Uint8Array.fromBase64(b64);
    if (typeof atob === 'function') {
      const bin = atob(b64);
      const len = bin.length;
      const out = new Uint8Array(len);
      for (let i = 0; i < len; i++) out[i] = bin.charCodeAt(i);
      return out;
    }
    return decodeBase64(b64);
  }

  function unlzfast(src, outLen) {
    const out = new Uint8Array(outLen);
    const n = src.length;
    let i = 0, o = 0;
    while (i < n) {
      const b = src[i++];
      if (b < 0x40) {
        const len = b + 1;
        if (i + len > n || o + len > outLen) throw new Error('corrupt lz literal');
        if (len >= 16) {
          out.set(src.subarray(i, i + len), o);
          i += len; o += len;
        } else {
          const end = o + len;
          while (o < end) out[o++] = src[i++];
        }
      } else {
        let off, len;
        if (b < 0x80) {
          if (i >= n) throw new Error('unexpected EOF');
          off = src[i++];
          len = (b & 0x3f) + 3;
          if (b === 0x7f) {
            let x;
            do {
              if (i >= n) throw new Error('unexpected EOF');
              x = src[i++]; len += x;
            } while (x === 255);
          }
        } else {
          if (i + 2 > n) throw new Error('unexpected EOF');
          off = src[i] | (src[i + 1] << 8);
          i += 2;
          len = (b & 0x7f) + 3;
          if (b === 0xff) {
            let x;
            do {
              if (i >= n) throw new Error('unexpected EOF');
              x = src[i++]; len += x;
            } while (x === 255);
          }
        }
        if (off === 0 || off > o || o + len > outLen) throw new Error('corrupt lz match');
        let s = o - off;
        if (len >= 32 && off >= len) {
          out.copyWithin(o, s, s + len);
          o += len;
        } else {
          const end = o + len;
          while (o < end) out[o++] = out[s++];
        }
      }
    }
    if (o !== outLen) throw new Error('truncated lz stream');
    return out;
  }

  let latin1Decoder = null;
  let utf8Decoder = null;
  let asciiChunkBuf = null;

  function decodeUtf8Pure(bytes, start, end) {
    let out = '';
    for (let i = start; i < end;) {
      const b0 = bytes[i++];
      if (b0 < 0x80) {
        out += String.fromCharCode(b0);
      } else if (b0 < 0xe0) {
        out += String.fromCharCode(((b0 & 0x1f) << 6) | (bytes[i++] & 0x3f));
      } else if (b0 < 0xf0) {
        out += String.fromCharCode(((b0 & 0x0f) << 12) | ((bytes[i++] & 0x3f) << 6) | (bytes[i++] & 0x3f));
      } else {
        const cp = (((b0 & 0x07) << 18) | ((bytes[i++] & 0x3f) << 12)
          | ((bytes[i++] & 0x3f) << 6) | (bytes[i++] & 0x3f)) - 0x10000;
        out += String.fromCharCode(0xd800 + (cp >> 10), 0xdc00 + (cp & 0x3ff));
      }
    }
    return out;
  }

  function decodeRange(bytes, start, end, isUtf8) {
    const len = end - start;
    if (len <= 0) return '';
    if (!isUtf8) {
      if (typeof Buffer === 'function') {
        return Buffer.from(bytes.buffer, bytes.byteOffset + start, len).toString('latin1');
      }
      if (typeof TextDecoder === 'function') {
        if (!latin1Decoder) latin1Decoder = new TextDecoder('latin1');
        return latin1Decoder.decode(bytes.subarray(start, end));
      }
      if (!asciiChunkBuf) asciiChunkBuf = new Array(1024).fill(0);
      const tmp = asciiChunkBuf;
      const parts = [];
      let i = start;
      while (i + 1024 <= end) {
        for (let j = 0; j < 1024; j++) tmp[j] = bytes[i + j];
        parts.push(String.fromCharCode.apply(null, tmp));
        i += 1024;
      }
      if (i < end) {
        const rem = end - i;
        const tail = new Array(rem);
        for (let j = 0; j < rem; j++) tail[j] = bytes[i + j];
        parts.push(String.fromCharCode.apply(null, tail));
      }
      return parts.length === 1 ? parts[0] : parts.join('');
    }
    if (typeof Buffer === 'function') {
      return Buffer.from(bytes.buffer, bytes.byteOffset + start, len).toString('utf8');
    }
    if (typeof TextDecoder === 'function') {
      if (!utf8Decoder) utf8Decoder = new TextDecoder('utf-8');
      return utf8Decoder.decode(bytes.subarray(start, end));
    }
    return decodeUtf8Pure(bytes, start, end);
  }

  function decodeInline(shard, start, len) {
    if (!shard.isUtf8) {
      let ba = shard.bodyAscii;
      if (ba === null) {
        ba = decodeRange(shard.bytes, shard.bodyBase, shard.bytes.length, false);
        shard.bodyAscii = ba;
      }
      const rel = start - shard.bodyBase;
      return ba.slice(rel, rel + len);
    }
    return decodeRange(shard.bytes, start, start + len, true);
  }

  function stripBaseFromSub(pre, sub, suf) {
    if (suf === '.__template__') return pre + sub;
    if (suf === '.__body_template__') {
      const r = sub.lastIndexOf('.root');
      if (r > 0 && sub.indexOf('.', r + 5) < 0) {
        const d = sub.lastIndexOf('.', r - 1);
        if (d > 0) {
          let dash = -1, ok = true;
          for (let i = d + 1; i < r; i++) {
            const c = sub.charCodeAt(i);
            if (c === 45) { if (dash >= 0) { ok = false; break; } dash = i; }
            else if (c < 48 || c > 57) { ok = false; break; }
          }
          if (ok && dash > d + 1 && dash < r - 1) return pre + sub.slice(0, d);
        }
      }
    }
    return (pre + sub + suf).replace(STRIP_BASE_RE, '');
  }

  function cleanSegments(rest, stripStitchContent) {
    let dot = rest.indexOf('.');
    if (dot < 0) {
      if (stripStitchContent && (rest === 'stitches' || rest === 'content')) return '';
      if (rest === 'otherwise') return 'else';
      if (rest === 'sequence') return 'seq';
      if (rest === 'cycle') return 'cyc';
      if (rest === 'random') return 'rand';
      return rest;
    }
    let out = '', start = 0;
    const len = rest.length;
    while (start <= len) {
      const end = dot < 0 ? len : dot;
      const segLen = end - start;
      let seg = null;
      if (segLen === 9 && rest.startsWith('otherwise', start)) seg = 'else';
      else if (segLen === 8) {
        if (stripStitchContent && rest.startsWith('stitches', start)) seg = '';
        else if (rest.startsWith('sequence', start)) seg = 'seq';
      } else if (segLen === 7 && stripStitchContent && rest.startsWith('content', start)) seg = '';
      else if (segLen === 6 && rest.startsWith('random', start)) seg = 'rand';
      else if (segLen === 5 && rest.startsWith('cycle', start)) seg = 'cyc';
      if (seg === null) seg = rest.slice(start, end);
      if (seg) out = out ? out + '.' + seg : seg;
      if (dot < 0) break;
      start = dot + 1;
      dot = rest.indexOf('.', start);
    }
    return out;
  }

  function leafStemOf(stem) {
    let rest = null, isBB = false;
    const c0 = stem.charCodeAt(0);
    if (c0 === 115) {
      if (stem.startsWith('s2.stitches.')) rest = stem.slice(12);
      else if (stem.startsWith('s2.buildingBlocks.')) { rest = stem.slice(18); isBB = true; }
      else if (stem.startsWith('s1.stitches.')) rest = stem.slice(12);
      else if (stem.startsWith('s1.buildingBlocks.')) { rest = stem.slice(18); isBB = true; }
    } else if (c0 === 83) {
      if (stem.startsWith('Sorcery2.Sorcery2.buildingBlocks.')) { rest = stem.slice(33); isBB = true; }
      else if (stem.startsWith('Sorcery2.Sorcery2.stitches.')) rest = stem.slice(27);
      else if (stem.startsWith('Sorcery1.Sorcery1_Localization.buildingBlocks.')) { rest = stem.slice(46); isBB = true; }
      else if (stem.startsWith('Sorcery1.Sorcery1_Localization.stitches.')) rest = stem.slice(40);
    }
    if (rest === null) return stem;
    return isBB ? 'BB.' + cleanSegments(rest, false) : cleanSegments(rest, true);
  }

  const loadedShards = Object.create(null);
  const bloomCache = Object.create(null);
  const keysCache = new Map();
  const membersCache = new Map();
  const expandedCache = new Map();

  function ensureShard(sid) {
    let shard = loadedShards[sid];
    if (shard) return shard;
    const def = SHARDS[sid];
    if (!def) return null;
    const comp = decodeB64Fast(def.p);
    const bytes = unlzfast(comp, def.n);
    const isUtf8 = (bytes[0] & 1) !== 0;
    let p = 1;
    let b, v, sh;
    // keyCount
    b = bytes[p++];
    if (b < 128) v = b; else { v = b & 127; sh = 7; while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; } v |= b << sh; }
    const keyCount = v;
    // poolByteLen
    b = bytes[p++];
    if (b < 128) v = b; else { v = b & 127; sh = 7; while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; } v |= b << sh; }
    const poolByteLen = v;
    // keysByteLen
    b = bytes[p++];
    if (b < 128) v = b; else { v = b & 127; sh = 7; while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; } v |= b << sh; }
    const keysByteLen = v;

    const pool = poolByteLen ? decodeRange(bytes, p, p + poolByteLen, isUtf8).split('\0') : [];
    p += poolByteLen;
    const subKeys = keyCount ? decodeRange(bytes, p, p + keysByteLen, isUtf8).split('\0') : [];
    p += keysByteLen;

    const offsets = new Int32Array(keyCount + 1);
    let off = 0;
    for (let i = 0; i < keyCount; i++) {
      offsets[i] = off;
      b = bytes[p++];
      if (b < 128) off += b;
      else {
        v = b & 127; sh = 7;
        while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; }
        off += v | (b << sh);
      }
    }
    offsets[keyCount] = off;
    const bodyBase = p;
    for (let i = 0; i <= keyCount; i++) offsets[i] += bodyBase;

    shard = {
      id: sid,
      bytes,
      bodyBase,
      bodyAscii: null,
      isUtf8,
      pool,
      subKeys,
      fullKeys: new Array(keyCount),
      offsets,
      keyCount,
      pre: def.a,
      suf: def.z,
      preLen: def.a.length,
      sufLen: def.z.length,
      lookups: 0,
      keyMap: null,
      litNodes: null,
      tagNodes: null,
      bbNodes: null,
      fn0Nodes: null,
      fn1Nodes: null,
      ownersByKey: null,
    };
    loadedShards[sid] = shard;
    return shard;
  }

  function fullKeyAt(shard, idx) {
    let k = shard.fullKeys[idx];
    if (k === undefined) {
      k = shard.pre + shard.subKeys[idx] + shard.suf;
      shard.fullKeys[idx] = k;
    }
    return k;
  }

  function findIndex(shard, key) {
    let map = shard.keyMap;
    if (map) {
      const hit = map.get(key);
      return hit === undefined ? -1 : hit;
    }
    const preLen = shard.preLen, sufLen = shard.sufLen;
    if (preLen && !key.startsWith(shard.pre)) return -1;
    if (sufLen && !key.endsWith(shard.suf)) return -1;
    if (++shard.lookups === 32) {
      const arr = shard.subKeys, pre = shard.pre, suf = shard.suf, fulls = shard.fullKeys;
      map = new Map();
      for (let i = 0, n = arr.length; i < n; i++) {
        let fk = fulls[i];
        if (fk === undefined) fulls[i] = fk = pre + arr[i] + suf;
        map.set(fk, i);
      }
      shard.keyMap = map;
      const hit = map.get(key);
      return hit === undefined ? -1 : hit;
    }
    const sub = (preLen || sufLen) ? key.slice(preLen, key.length - sufLen) : key;
    const arr = shard.subKeys;
    let lo = 0, hi = arr.length - 1;
    while (lo <= hi) {
      const mid = (lo + hi) >>> 1;
      const cur = arr[mid];
      if (cur === sub) return mid;
      if (cur < sub) lo = mid + 1;
      else hi = mid - 1;
    }
    return -1;
  }

  function keysOf(templateKey) {
    let cached = keysCache.get(templateKey);
    if (cached) return cached;
    const sid = shardIdOf(templateKey);
    if (!sid) return null;
    const shard = ensureShard(sid);
    if (!shard) return null;
    const idx = findIndex(shard, templateKey);
    if (idx < 0) return null;

    const bytes = shard.bytes, pool = shard.pool;
    let p = shard.offsets[idx];
    const end = shard.offsets[idx + 1];
    let b = bytes[p++], slotCount;
    if (b < 128) slotCount = b;
    else { let v = b & 127, sh = 7; while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; } slotCount = v | (b << sh); }

    let stem = null, fullBase = null, leafBase = null;
    const leaves = [], children = [], fixed = [];
    while (p < end) {
      const op = bytes[p++];
      if (op === 0 || op === 11 || op === 12) continue;
      let arg = bytes[p++];
      if (arg >= 128) {
        let v = arg & 127, sh = 7;
        while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; }
        arg = v | (b << sh);
      }
      if (op === 1) {
        if (fullBase === null) { stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf); fullBase = stem + '.'; }
        leaves.push(fullBase + pool[arg]);
      } else if (op === 2) {
        if (leafBase === null) {
          if (stem === null) stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf);
          leafBase = leafStemOf(stem) + '.';
        }
        leaves.push(leafBase + pool[arg]);
      } else if (op === 3) {
        leaves.push(decodeInline(shard, p, arg));
        p += arg;
      } else if (op === 4) {
        children.push(fullKeyAt(shard, arg));
      } else if (op === 5) {
        children.push(decodeInline(shard, p, arg));
        p += arg;
      } else if (op <= 16) {
        continue;
      } else if (op === 17) {
        if (fullBase === null) { stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf); fullBase = stem + '.'; }
        fixed.push(fullBase + pool[arg]);
      } else if (op === 18) {
        if (leafBase === null) {
          if (stem === null) stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf);
          leafBase = leafStemOf(stem) + '.';
        }
        fixed.push(leafBase + pool[arg]);
      } else if (op === 19) {
        fixed.push(decodeInline(shard, p, arg));
        p += arg;
      }
    }
    cached = { slotCount, leaves, children, fixed };
    keysCache.set(templateKey, cached);
    return cached;
  }

  function membersOf(templateKey) {
    const cached = membersCache.get(templateKey);
    if (cached) return cached;
    const sid = shardIdOf(templateKey);
    if (!sid) return null;
    const shard = ensureShard(sid);
    if (!shard) return null;
    const idx = findIndex(shard, templateKey);
    if (idx < 0) return null;

    const bytes = shard.bytes, pool = shard.pool;
    let p = shard.offsets[idx];
    const end = shard.offsets[idx + 1];
    if (bytes[p++] >= 128) while (bytes[p++] >= 128) {}

    let stem = null, fullBase = null, leafBase = null, b;
    const members = [];
    while (p < end) {
      const op = bytes[p++];
      if (op === 0 || op === 11 || op === 12) continue;
      let arg = bytes[p++];
      if (arg >= 128) {
        let v = arg & 127, sh = 7;
        while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; }
        arg = v | (b << sh);
      }
      if (op === 1 || op === 17) {
        if (fullBase === null) { stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf); fullBase = stem + '.'; }
        members.push(fullBase + pool[arg]);
      } else if (op === 2 || op === 18) {
        if (leafBase === null) {
          if (stem === null) stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf);
          leafBase = leafStemOf(stem) + '.';
        }
        members.push(leafBase + pool[arg]);
      } else if (op === 3 || op === 5 || op === 19) {
        members.push(decodeInline(shard, p, arg));
        p += arg;
      } else if (op === 4) {
        members.push(fullKeyAt(shard, arg));
      }
    }
    membersCache.set(templateKey, members);
    return members;
  }

  const TAG_BY_OP = { 13: 'S', 14: 'C', 15: 'R', 16: 'Q' };

  function get(templateKey) {
    let cached = expandedCache.get(templateKey);
    if (cached) return cached;
    const sid = shardIdOf(templateKey);
    if (!sid) return null;
    const shard = ensureShard(sid);
    if (!shard) return null;
    const idx = findIndex(shard, templateKey);
    if (idx < 0) return null;

    const bytes = shard.bytes, pool = shard.pool, isUtf8 = shard.isUtf8;
    let p = shard.offsets[idx];
    const end = shard.offsets[idx + 1];
    const readV = () => {
      let b = bytes[p++];
      if (b < 128) return b;
      let v = b & 127, sh = 7;
      while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; }
      return v | (b << sh);
    };
    const slotCount = readV();
    let stem = null, fullBase = null, leafBase = null;
    const getFullBase = () => {
      if (fullBase === null) { stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf); fullBase = stem + '.'; }
      return fullBase;
    };
    const getLeafBase = () => {
      if (leafBase === null) {
        if (stem === null) stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf);
        leafBase = leafStemOf(stem) + '.';
      }
      return leafBase;
    };

    const allLeaves = [];
    const allChildren = [];
    const slots = new Array(slotCount);

    const readNode = (slotLeaves, slotChildren) => {
      const op = bytes[p++];
      if (op === 0) return null;
      if (op === 1) {
        const k = getFullBase() + pool[readV()];
        slotLeaves.push(k); allLeaves.push(k);
        return k;
      }
      if (op === 2) {
        const k = getLeafBase() + pool[readV()];
        slotLeaves.push(k); allLeaves.push(k);
        return k;
      }
      if (op === 3) {
        const len = readV();
        const k = decodeInline(shard, p, len);
        p += len;
        slotLeaves.push(k); allLeaves.push(k);
        return k;
      }
      if (op === 4) {
        const k = fullKeyAt(shard, readV());
        slotChildren.push(k); allChildren.push(k);
        return ['T', k];
      }
      if (op === 5) {
        const len = readV();
        const k = decodeInline(shard, p, len);
        p += len;
        slotChildren.push(k); allChildren.push(k);
        return ['T', k];
      }
      if (op === 6) {
        const id = readV();
        const cache = shard.litNodes || (shard.litNodes = new Array(pool.length));
        return cache[id] || (cache[id] = ['$', pool[id]]);
      }
      if (op === 7) {
        const id = readV();
        const cache = shard.tagNodes || (shard.tagNodes = new Array(pool.length));
        return cache[id] || (cache[id] = ['G', pool[id]]);
      }
      if (op === 8) {
        const id = readV();
        const cache = shard.bbNodes || (shard.bbNodes = new Array(pool.length));
        return cache[id] || (cache[id] = ['B', pool[id]]);
      }
      if (op === 9) {
        const id = readV();
        const cache = shard.fn0Nodes || (shard.fn0Nodes = new Array(pool.length));
        return cache[id] || (cache[id] = ['F', pool[id], 0]);
      }
      if (op === 10) {
        const id = readV();
        const cache = shard.fn1Nodes || (shard.fn1Nodes = new Array(pool.length));
        return cache[id] || (cache[id] = ['F', pool[id], 1]);
      }
      if (op === 11) return ['?', readNode(slotLeaves, slotChildren)];
      if (op === 12) return ['?', readNode(slotLeaves, slotChildren), readNode(slotLeaves, slotChildren)];
      const n = readV();
      const arr = new Array(n + 1);
      arr[0] = TAG_BY_OP[op];
      for (let i = 1; i <= n; i++) arr[i] = readNode(slotLeaves, slotChildren);
      return arr;
    };

    for (let i = 0; i < slotCount; i++) {
      const slotLeaves = [];
      const slotChildren = [];
      const ast = readNode(slotLeaves, slotChildren);
      slots[i] = { ast, leaves: slotLeaves, children: slotChildren };
    }

    const fixed = [];
    while (p < end) {
      const op = bytes[p++];
      if (op === 17) fixed.push(getFullBase() + pool[readV()]);
      else if (op === 18) fixed.push(getLeafBase() + pool[readV()]);
      else if (op === 19) {
        const len = readV();
        fixed.push(decodeInline(shard, p, len));
        p += len;
      }
    }

    cached = { key: templateKey, slots, fixed, leaves: allLeaves, children: allChildren };
    expandedCache.set(templateKey, cached);
    return cached;
  }

  function ensureShardReverse(sid) {
    const shard = ensureShard(sid);
    if (!shard) return null;
    if (shard.ownersByKey) return shard.ownersByKey;
    const owners = new Map();
    const bytes = shard.bytes, pool = shard.pool, offsets = shard.offsets;
    const count = shard.keyCount;
    const add = (memberKey, ownerKey) => {
      const cur = owners.get(memberKey);
      if (cur === undefined) owners.set(memberKey, ownerKey);
      else if (typeof cur === 'string') { if (cur !== ownerKey) owners.set(memberKey, [cur, ownerKey]); }
      else if (!cur.includes(ownerKey)) cur.push(ownerKey);
    };

    let b;
    for (let idx = 0; idx < count; idx++) {
      const ownerKey = fullKeyAt(shard, idx);
      let p = offsets[idx];
      const end = offsets[idx + 1];
      if (bytes[p++] >= 128) while (bytes[p++] >= 128) {}
      let stem = null, fullBase = null, leafBase = null;
      while (p < end) {
        const op = bytes[p++];
        if (op === 0 || op === 11 || op === 12) continue;
        let arg = bytes[p++];
        if (arg >= 128) {
          let v = arg & 127, sh = 7;
          while ((b = bytes[p++]) >= 128) { v |= (b & 127) << sh; sh += 7; }
          arg = v | (b << sh);
        }
        if (op === 1 || op === 17) {
          if (fullBase === null) { stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf); fullBase = stem + '.'; }
          add(fullBase + pool[arg], ownerKey);
        } else if (op === 2 || op === 18) {
          if (leafBase === null) {
            if (stem === null) stem = stripBaseFromSub(shard.pre, shard.subKeys[idx], shard.suf);
            leafBase = leafStemOf(stem) + '.';
          }
          add(leafBase + pool[arg], ownerKey);
        } else if (op === 3 || op === 5 || op === 19) {
          add(decodeInline(shard, p, arg), ownerKey);
          p += arg;
        } else if (op === 4) {
          add(fullKeyAt(shard, arg), ownerKey);
        }
      }
    }
    shard.ownersByKey = owners;
    return owners;
  }

  function bloomMayContain(sid, h1, h2) {
    let bits = bloomCache[sid];
    const def = SHARDS[sid];
    if (!bits) {
      bits = decodeB64Fast(def.b);
      bloomCache[sid] = bits;
    }
    const mask = def.m;
    let idx = h1 & mask;
    if ((bits[idx >> 3] & (1 << (idx & 7))) === 0) return false;
    idx = (h1 + h2) & mask;
    if ((bits[idx >> 3] & (1 << (idx & 7))) === 0) return false;
    idx = (h1 + h2 + h2) & mask;
    if ((bits[idx >> 3] & (1 << (idx & 7))) === 0) return false;
    idx = (h1 + h2 + h2 + h2) & mask;
    return (bits[idx >> 3] & (1 << (idx & 7))) !== 0;
  }

  function ownersOf(key) {
    if (!key || typeof key !== 'string') return null;
    if ((key.endsWith('.__body_template__') || key.endsWith('.__template__')) && !shardIdOf(key)) return null;
    const i = key.indexOf('.');
    let p2;
    if (i < 0) p2 = key;
    else {
      const j = key.indexOf('.', i + 1);
      p2 = j >= 0 ? key.slice(0, j) : key.slice(0, i);
    }
    let h1 = 2166136261, h2 = 0x9e3779b9;
    for (let k = 0; k < p2.length; k++) {
      const c = p2.charCodeAt(k);
      h1 = Math.imul(h1 ^ c, 16777619) >>> 0;
      h2 = Math.imul(h2 ^ (c + 31), 2246822519) >>> 0;
    }
    h1 = (h1 ^ (h1 >>> 16)) >>> 0;
    h2 = ((h2 ^ (h2 >>> 16)) | 1) >>> 0;

    let result = null;
    let copied = false;
    for (let s = 0; s < SHARD_IDS.length; s++) {
      const sid = SHARD_IDS[s];
      if (!bloomMayContain(sid, h1, h2)) continue;
      const map = ensureShardReverse(sid);
      let hit = map.get(key);
      if (hit === undefined) continue;
      if (typeof hit === 'string') {
        hit = [hit];
        map.set(key, hit);
      }
      if (result === null) {
        result = hit;
      } else {
        if (!copied) { result = result.slice(); copied = true; }
        for (let m = 0; m < hit.length; m++) {
          if (!result.includes(hit[m])) result.push(hit[m]);
        }
      }
    }
    return result;
  }

  return {
    has(key) {
      const sid = shardIdOf(key);
      if (!sid) return false;
      const shard = ensureShard(sid);
      return shard ? findIndex(shard, key) >= 0 : false;
    },
    get,
    keysOf,
    ownersOf,
    childrenOf(key) {
      const info = keysOf(key);
      return info && info.children.length ? info.children : null;
    },
    membersOf,
    stats() { return { templates: TOTAL_TEMPLATES, packedChars: TOTAL_PACKED_CHARS }; },
  };
});
'''


def write_topology_module(repo_root: Path, source_root: Path, utf8_root: Path, output_path: Path) -> dict:
    topology = build_topology_map(repo_root, source_root, utf8_root)
    shards, total_raw, total_comp = _encode_shards(topology)
    packed_chars = sum(len(info["p"]) for info in shards.values())
    shards_js = json.dumps(shards, ensure_ascii=False, separators=(",", ":"), sort_keys=True)
    output = (
        _MODULE_TEMPLATE
        .replace("__SHARDS__", shards_js)
        .replace("__TOTAL_TEMPLATES__", str(len(topology)))
        .replace("__TOTAL_PACKED_CHARS__", str(packed_chars))
    )
    output_path.write_text(output, encoding="utf-8", newline="\n")
    return {
        "templates": len(topology),
        "shards": len(shards),
        "raw_bytes": total_raw,
        "compressed_bytes": total_comp,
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
