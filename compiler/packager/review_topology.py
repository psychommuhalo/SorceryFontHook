"""Generate the topology consumed by the review userscript."""

from __future__ import annotations

import argparse
import base64
import json
import re
import struct
import sys
import zlib
from collections import defaultdict
from pathlib import Path

import orjson

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from compiler.packager import locale_compiler as lc
from compiler.packager.io_utils import canonical_pointer
from compiler.packager.template_core import plan_template, template_key

_STRIP_BASE = re.compile(r"(?:\.\d+-\d+\.root[^.]*\.__body_template__|\.__template__)$")


def _leaf_stem(template_key: str) -> str:
    stem = _STRIP_BASE.sub("", template_key)
    parts = stem.split(".")
    if len(parts) >= 2 and parts[0] in {"s1", "s2", "s3", "s4"}:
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
        return ["$", node] if node else None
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
        return ["S", *items] if len(items) > 1 else next(iter(items), None)
    if type(node) is dict:
        if "condition" in node:
            branches = [
                _encode_ast(node.get(key), f"{path}/{key}", leaves, windows, full_base, leaf_base)
                for key in ("then", "otherwise") if key == "then" or key in node
            ]
            return ["?", *branches] if root_slot or any(branch is not None for branch in branches) else None
        for op, tag in (("cycle", "C"), ("random", "R"), ("sequence", "Q")):
            if op in node:
                arms = [_encode_ast(arm, f"{path}/{op}/{idx}", leaves, windows, full_base, leaf_base)
                        for idx, arm in enumerate(node[op])]
                return [tag, *arms]
        if node.get("tag"):
            return ["G", node["tag"][0]]
        if "buildingBlock" in node:
            return ["B", node["buildingBlock"]]
        if root_slot and node.get("doFuncs"):
            fn = node["doFuncs"][0]
            block = fn.get("buildingBlock", "")
            if block:
                return ["F", block, 1 if fn.get("params") else 0]
    return None


def _add_templates(result, entries):
    leaves, windows, templates = {}, {}, []
    for key, path, plan in entries:
        ptr = canonical_pointer(path)
        if plan is None:
            leaves[ptr] = key
        else:
            windows.setdefault(ptr, {})[plan.start] = (plan.end, key)
            templates.append((key, ptr, plan))
    for key, ptr, plan in templates:
        full_base = _STRIP_BASE.sub("", key) + "."
        leaf_base = _leaf_stem(key) + "."
        slot_asts = [
            _encode_ast(plan.target[idx], f"{ptr}/{idx}", leaves, windows, full_base, leaf_base, root_slot=True)
            for idx in plan.slots.values()
        ]
        fixed = [
            _encode_key(leaves[f"{ptr}/{i}"], full_base, leaf_base)
            for i in range(plan.start, plan.end)
            if type(plan.target[i]) is str and f"{ptr}/{i}" in leaves
        ]
        if key in result:
            raise ValueError(f"duplicate template key across routes: {key}")
        result[key] = {"s": slot_asts, "f": fixed} if fixed else slot_asts


def _route_entries(doc, adapter, lookup, rows):
    for row in rows:
        key = row["key"]
        if full_key := template_key(key):
            plan = plan_template(doc, row, full_key, adapter)
            if plan is None:
                raise ValueError(f"Source template mismatch: {key}")
            yield key, plan.path, plan
        else:
            try:
                path = lc._path(doc, adapter, key, lookup)
            except Exception:
                continue
            yield key, path, None


def build_topology_map(repo_root: Path, source_root: Path, utf8_root: Path) -> dict:
    """Build exact template-key -> slot ASTs (and fixed literal keys) map."""
    result: dict = {}
    root = utf8_root / "模版句"
    for adapter, folder, name, routes in lc._documents(repo_root):
        if adapter not in ("fight", "story"):
            continue
        doc, _ = lc.read_native_document(source_root, adapter, f"{folder}/{name}")
        lookup = list(doc["stitches"]) if adapter == "story" else None
        for route in routes:
            _add_templates(result, _route_entries(doc, adapter, lookup, lc._rows(root, route)))
    return result


_TEMPLATES_PER_SHARD = 768
_BINARY_MAGIC = b"SFT1"


def build_native_topology_map(repo_root: Path, source_root: Path, volume: int) -> dict:
    result = {}
    for adapter, member, _ in lc.native_documents(repo_root, source_root, volumes=(volume,)):
        doc, _ = lc.read_native_document(source_root, adapter, member)
        entries = lc.native_entries(doc, adapter, member=member)
        _add_templates(result, ((entry.row["key"], entry.path, entry.plan) for entry in entries))
    return result


def _member_keys(node):
    if isinstance(node, str):
        yield node
    elif node is not None:
        tag = node[0]
        if tag == "T":
            yield node[1]
        elif tag not in ("$", "G", "B", "F"):
            for child in node[1:]:
                yield from _member_keys(child)


def _member_prefix(key: str) -> str:
    parts = key.split(".", 2)
    return ".".join(parts[:2]) if len(parts) == 3 else parts[0]


def _deflate(value) -> tuple[int, bytes]:
    raw = orjson.dumps(value)
    return len(raw), zlib.compress(raw, level=9, wbits=-zlib.MAX_WBITS)


def _pack(value) -> tuple[int, str]:
    size, compressed = _deflate(value)
    return size, base64.b64encode(compressed).decode("ascii")


def _pack_topology(topology: dict, pack=_pack) -> dict:
    routes: dict[str, list] = defaultdict(list)
    # Match the UTF-16 string ordering used for forward lookups in JavaScript.
    for key in sorted(topology, key=lambda value: value.encode("utf-16-be")):
        prefix, _, suffix = key.partition(".")
        routes[prefix].append((suffix, topology[key]))

    groups = {}
    shards = []
    reverse: dict[str, list[int]] = defaultdict(list)
    for prefix, rows in routes.items():
        ids = groups[prefix] = []
        for start in range(0, len(rows), _TEMPLATES_PER_SHARD):
            part = rows[start:start + _TEMPLATES_PER_SHARD]
            shard_id = len(shards)
            ids.append(shard_id)
            shards.append((part[-1][0], *pack(part)))
            member_prefixes = set()
            for suffix, entry in part:
                key = f"{prefix}.{suffix}"
                full_base = _STRIP_BASE.sub("", key) + "."
                leaf_base = _leaf_stem(key) + "."
                slots = entry if isinstance(entry, list) else entry["s"] + entry["f"]
                for node in slots:
                    for member in _member_keys(node):
                        if member.startswith("~"):
                            member = full_base + member[1:]
                        elif member.startswith("^"):
                            member = leaf_base + member[1:]
                        member_prefixes.add(_member_prefix(member))
            for member_prefix in sorted(member_prefixes):
                reverse[member_prefix].append(shard_id)
    return {
        "templates": len(topology),
        "groups": groups,
        "shards": shards,
        "reverse": pack(dict(sorted(reverse.items()))),
    }


def write_topology_module(repo_root: Path, source_root: Path, utf8_root: Path, output_path: Path) -> dict:
    data = _pack_topology(build_topology_map(repo_root, source_root, utf8_root))

    def js(value) -> str:
        return json.dumps(value, ensure_ascii=True, separators=(",", ":"))

    # A line per shard keeps payload updates local in diffs.
    shards = "".join(f"    {js(shard)},\n" for shard in data["shards"])
    output = (
        "// sorcery-paratranz-review:module=28-topology\n"
        "// Generated by compiler/packager/review_topology.py.\n"
        "// Shards: [last key suffix, JSON bytes, base64 raw DEFLATE].\n"
        "// Reverse index: [JSON bytes, base64 raw DEFLATE].\n"
        "const SorceryReviewTopologyData = {\n"
        f"  templates: {data['templates']},\n"
        f"  groups: {js(data['groups'])},\n"
        "  shards: [\n"
        f"{shards}"
        "  ],\n"
        f"  reverse: {js(data['reverse'])},\n"
        "};\n\n"
        "if (typeof module === 'object' && module.exports) module.exports = SorceryReviewTopologyData;\n"
    )
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_text(output, encoding="utf-8", newline="\n")
    payloads = [shard[1:] for shard in data["shards"]] + [data["reverse"]]
    return {
        "templates": data["templates"],
        "shards": len(data["shards"]),
        "raw_bytes": sum(size for size, _ in payloads),
        "compressed_bytes": sum(len(base64.b64decode(payload)) for _, payload in payloads),
        "module_bytes": len(output.encode("utf-8")),
    }


def pack_volume(topology: dict, volume: int) -> bytes:
    """Pack a volume with a JSON directory and independently compressed shards."""
    data = _pack_topology(topology, _deflate)
    reverse_size, reverse = data["reverse"]
    directory = orjson.dumps({
        "volume": volume,
        "templates": data["templates"],
        "groups": data["groups"],
        "shards": [(last, size, len(payload)) for last, size, payload in data["shards"]],
        "reverse": (reverse_size, len(reverse)),
    })
    body = b"".join((_BINARY_MAGIC, struct.pack("<I", len(directory)), directory,
                     *(payload for _, _, payload in data["shards"]), reverse))
    return body + struct.pack("<I", zlib.crc32(body))


def write_volume_topologies(repo_root: Path, source_root: Path, utf8_root: Path, output_dir: Path,
                            *, native_source_root: Path | None = None, volumes=(1, 2, 3, 4)) -> dict[str, dict]:
    volumes = frozenset(volumes)
    if not volumes or volumes - {1, 2, 3, 4}:
        raise ValueError(f"Invalid topology volumes: {list(volumes)}")
    if volumes & {1, 2}:
        legacy = build_topology_map(repo_root, source_root, utf8_root)
    output = {}
    payloads = {}
    for volume in sorted(volumes):
        if volume <= 2:
            prefixes = (f"s{volume}.", f"Sorcery{volume}.")
            topology = {key: entry for key, entry in legacy.items() if key.startswith(prefixes)}
        else:
            topology = build_native_topology_map(repo_root, native_source_root or source_root, volume)
        if not topology:
            raise ValueError(f"No topology for Sorcery {volume}")
        name = f"topology-s{volume}.bin"
        payloads[name] = pack_volume(topology, volume)
        output[name] = {"templates": len(topology), "bytes": len(payloads[name])}
    output_dir.mkdir(parents=True, exist_ok=True)
    for name, payload in payloads.items():
        (output_dir / name).write_bytes(payload)
    return output


if __name__ == "__main__":
    repo = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", type=Path, default=repo / "localization/source")
    parser.add_argument("--native-source-root", type=Path)
    parser.add_argument("--write-js", type=Path, help="Write the S1/S2 topology module")
    parser.add_argument("--output", type=Path, help="Directory for binary volumes")
    parser.add_argument("--volumes", type=lambda value: tuple(map(int, value.split(","))),
                        help="Comma-separated binary volumes, e.g. 3,4 (default: 1,2,3,4)")
    options = parser.parse_args()
    if not options.output and (options.volumes or not options.write_js):
        parser.error("Specify --write-js or use --output for binary volumes")
    info = {}
    if options.output:
        info = write_volume_topologies(repo, options.source_root, repo / "utf8", options.output,
                                       native_source_root=options.native_source_root,
                                       volumes=options.volumes or (1, 2, 3, 4))
    if options.write_js:
        info[options.write_js.name] = write_topology_module(repo, options.source_root, repo / "utf8", options.write_js)
    print(orjson.dumps(info).decode())
