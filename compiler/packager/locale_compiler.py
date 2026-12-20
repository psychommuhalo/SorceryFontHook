"""Compile Sorcery source documents and their translation routes in one pass."""
import base64
import gzip
import re
import subprocess
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from html.parser import HTMLParser
from pathlib import Path

import orjson

from .ast_schema import RENDER_KEYS
from .primitives import canonical_pointer, _pointer_tokens
from .ui_strings import compile_ui_strings


@dataclass
class CompiledLocale:
    members: dict[str, bytes]
    ui_strings_tsv: bytes
    ui_strings_json: bytes
    font_coverage_txt: bytes
    summary: dict


_TOKEN = re.compile(r"⟦[^⟦⟧]+⟧")
_ALIASES = {"cyc": "cycle", "seq": "sequence", "else": "otherwise", "opt": "option"}
_EFFECTS = {"divert", "action", "option", "linkPath", "doFuncs", "flagName", "set"}

def _rows(root, route, review=False):
    file = root / route
    files = [file] if file.is_file() else sorted(file.parent.glob(file.stem + ".__ptpart-*-of-*.json"))
    if not files:
        raise FileNotFoundError(file)
    for i, part in enumerate(files, 1):
        if part != file and part.name != f"{file.stem}.__ptpart-{i:03}-of-{len(files):03}.json":
            raise ValueError(f"Incomplete translation route: {route}")
        rows = orjson.loads(part.read_bytes())
        for row in rows:
            if not review:
                row.pop("context", None)
            yield row

def _story(main, ink):
    indexed = main.pop("indexed-content")
    stitches = {}
    for name, span in indexed["ranges"].items():
        start, length = map(int, span.split())
        stitches[name] = orjson.loads(ink[start:start + length])
    main["stitches"] = stitches
    return indexed

def _encode_story(main, indexed):
    ink = bytearray()
    for name, stitch in main.pop("stitches").items():
        data = orjson.dumps(stitch)
        indexed["ranges"][name] = f"{len(ink)} {len(data)}"
        ink.extend(data)
    main["indexed-content"] = indexed
    return orjson.dumps(main), bytes(ink)

def _nested_dicts(node):
    if type(node) is dict:
        yield node
        for child in node.values():
            yield from _nested_dicts(child)
    elif type(node) is list:
        for child in node:
            yield from _nested_dicts(child)

def _target_knot(link):
    if type(link) is str and link.startswith(":"):
        return link[1:].partition(":")[0]

def _dice_knots(stitches):
    seeds = {"how_to_play_dice", "default_dice_play"}
    outcomes = set()
    for node in _nested_dicts(list(stitches.values())):
        if node.get("action") != "Dice":
            continue
        links = node.get("userInfo", {}).get("links", {})
        for field in ("firstBid", "defaultLines"):
            seeds.update(_target_knot(link) for link in links.get(field, {}).values())
        outcomes.update(_target_knot(links.get(field)) for field in ("win", "lose"))
    internal = (seeds & stitches.keys()) - outcomes
    pending = deque(internal)
    while pending:
        for node in _nested_dicts(stitches[pending.popleft()]):
            for field in ("linkPath", "divert"):
                target = _target_knot(node.get(field))
                if target in stitches and target not in outcomes and target not in internal:
                    internal.add(target)
                    pending.append(target)
    return internal

def _walk(node, parts, path):
    steps = iter(parts)
    for raw in steps:
        key = _ALIASES.get(raw, raw)
        if type(node) is list:
            key = int(key)
        elif key not in node:
            if raw.isdecimal():
                node = node["content"]
                path.append("content")
                key = int(raw)
            elif key == "map" and "userInfo" in node:
                index = int(next(steps))
                path.extend(("userInfo", "options", index))
                node = node["userInfo"]["options"][index]
                key = "option"
            else:
                node = node["stitches"]
                path.append("stitches")
                key = raw
        path.append(key)
        node = node[key]
    return path

def _story_path(doc, names, key):
    if key.startswith("L") and key[1].isdigit():
        number, _, rest = key.partition("_")
        name = names[int(number[1:])]
        node = doc["stitches"][name]
        path = ["stitches", name]
        if type(node) is dict and "stitches" in node:
            candidate = rest
            while candidate and candidate not in node["stitches"]:
                candidate = candidate.rpartition("_")[0]
            if candidate:
                path.extend(("stitches", candidate))
                node = node["stitches"][candidate]
                rest = rest[len(candidate) + 1:]
        return _walk(node, rest.split("_") if rest else (), path)
    head, *parts = re.findall(r"[^.\[\]]+", key)
    if head in ("BB", "buildingBlocks"):
        return _walk(doc["buildingBlocks"], parts, ["buildingBlocks"])
    return _walk(doc["stitches"][head], parts, ["stitches", head])

def _catalog(doc):
    paths = {}
    if "pages" in doc:
        for index, page in enumerate(doc["pages"]):
            name = page["name"]
            for suffix, field in (("", "description"), ("_summary", "summary"), ("_requirements", "requirements")):
                paths[name + suffix] = ["pages", index, "bodyText" if name == "preface" else field]
    if "categories" in doc:
        for category, group in doc["categories"].items():
            base = ["categories", category]
            paths["_category_" + category] = base + ["name"]
            for i, item in enumerate(group["items"]):
                start = base + ["items", i]
                name = item["name"]
                paths.setdefault(name, start + ["name"])
                paths.setdefault(name + "_plural", start + ["plural"])
                paths.setdefault(name + "_resultText", start + ["usebutton", "resultText"])
                paths.setdefault(name + "_useLabel", start + ["usebutton", "label"])
    return paths

def _path(doc, adapter, key, lookup):
    if key.startswith("/"):
        return list(_pointer_tokens(key))
    if adapter == "fight" or key.endswith(".__template__"):
        parts = key.removesuffix(".__template__").split(".")[2:]
        if adapter == "story" and parts[0] == "json":
            parts.pop(0)
        return [s if i and parts[i-1] == "stitches" else _ALIASES.get(s, s) for i, s in enumerate(parts)]
    if adapter == "story":
        return _story_path(doc, lookup, key)
    if "spirits" in doc:
        return ["spirits", key.removesuffix("_name")]
    return lookup[key]

def _at(node, path):
    for key in path:
        node = node[int(key) if type(node) is list else key]
    return node

def _has_effect(node):
    if type(node) is dict:
        return not _EFFECTS.isdisjoint(node) or any(map(_has_effect, node.values()))
    return type(node) is list and any(map(_has_effect, node))

def _pure(node):
    if type(node) is str:
        return True
    if type(node) is list:
        return all(map(_pure, node))
    if type(node) is not dict:
        return False
    if "condition" in node:
        return (type(node["condition"]) is str and node.keys() <= {"condition", "then", "otherwise"}
                and _pure(node["then"]) and _pure(node.get("otherwise", "")))
    return len(node) == 1 and next(iter(node)) in RENDER_KEYS and _pure(next(iter(node.values())))

def _window(row, target, start, end, review):
    text = row["original"]
    slots, silent = {}, {}
    last = None
    for i in range(start, end):
        node = target[i]
        if type(node) is str:
            if not text.startswith(node):
                return
            text = text[len(node):]
            continue
        token = _TOKEN.match(text)
        if review and not token and "condition" in node:
            continue
        if type(node) is dict and node.keys() == {"doFuncs"}:
            block = node["doFuncs"][0].get("buildingBlock", "")
            if token and token[0][1:].split(":")[0].lower() == block.replace("_", "").lower():
                last = token[0]
                slots[last] = i
                text = text[token.end():]
                continue
            silent.setdefault(last, []).append(i)
            continue
        if not token:
            return
        last = token[0]
        slots[last] = i
        text = text[token.end():]
    if not text:
        return slots, silent

def _project(target, start, end, slots, literals):
    writes = []
    for stop, text in zip((*slots.values(), end), literals):
        pending = []
        space = False
        for i in range(start, stop + 1):
            if i == stop:
                cut = len(text)
            else:
                value = target[i]
                if type(value) is not str:
                    continue
                if not value.strip():
                    space = True
                    continue
                if not re.fullmatch(r"(?:<br>)+", value):
                    pending.append(i)
                    continue
                cut = text.find(value)
                if cut < 0:
                    return False
            if cut and not pending and not (space and not text[:cut].strip()):
                return False
            for j in pending:
                writes.append((j, text[:cut] if j == pending[0] else ""))
            pending.clear()
            if i < stop:
                text = text[cut + len(value):]
        start = stop + 1
    for i, text in writes:
        target[i] = text
    return True

def _rewrite(target, start, end, slots, silent, text, body):
    tokens = _TOKEN.findall(text)
    literals = _TOKEN.split(text)
    if (len(set(tokens)) != len(tokens) or not slots.keys() >= set(tokens)
            or any("⟦" in s or "⟧" in s for s in literals)):
        return
    if body and tokens == list(slots) and _project(target, start, end, slots, literals):
        return
    anchors = {None: list(silent.get(None, ()))}
    last = None
    for token in slots:
        if token in tokens:
            last = token
            anchors[last] = []
        anchors[last].extend(silent.get(token, ()))
    order = anchors[None].copy()
    parts = [*order, literals[0]]
    for token, literal in zip(tokens, literals[1:]):
        indices = [slots[token], *anchors[token]]
        order.extend(indices)
        parts.extend((*indices, literal))
    if body:
        effects = [i for i in range(start, end) if _has_effect(target[i])]
        if [i for i in order if i in effects] != effects:
            return
    target[start:end] = [target[x] if type(x) is int else x for x in parts if x != ""]

def _template(doc, row, adapter, *, review=False):
    key = row["key"]
    body = key.endswith(".__body_template__")
    if body:
        parts = key.split(".")
        path = parts[1:-3]
        start, end = map(int, parts[-3].split("-"))
        target = _at(doc, path)
        layout = _window(row, target, start, end, review)
        if layout is None:
            return
        slots, silent = layout
    else:
        path = _path(doc, adapter, key, None)
        target = _at(doc, path)
        tokens = _TOKEN.findall(row["original"])
        indices = [i for i, item in enumerate(target) if type(item) is not str]
        if len(indices) != len(tokens):
            raise ValueError(f"Slot mismatch: {key}")
        slots, silent = dict(zip(tokens, indices)), {}
        start, end = 0, len(target)
    return path, target, start, end, slots, silent, body


_CJK = re.compile(r"[㐀-䶿一-鿿豈-﫿　-〿！-＠［-｀｛-･]")
_LATIN = re.compile("[A-Za-z0-9]")
_TAG = re.compile("<[^>]*>")

def _chinese(node):
    if type(node) is str:
        text = _TAG.sub("", node)
        return _CJK.search(text) and not _LATIN.search(text)
    if type(node) in (dict, list):
        text = "".join(_strings(node))
        return _CJK.search(text) and not _LATIN.search(text)
    return False

def _strings(node):
    if type(node) is str:
        yield _TAG.sub("", node)
    elif type(node) in (dict, list):
        for item in node.values() if type(node) is dict else node:
            yield from _strings(item)

def _glue(node, spaces):
    if type(node) is dict:
        for child in node.values():
            if type(child) in (dict, list):
                _glue(child, spaces)
    elif type(node) is list:
        for i in range(len(node) - 1, -1, -1):
            child = node[i]
            if type(child) in (dict, list):
                _glue(child, spaces)
            elif (type(child) is str and child and not child.strip(" \t") and 0 < i < len(node)-1
                  and i not in spaces.get(id(node), ()) and _chinese(node[i-1]) and _chinese(node[i+1])):
                if any(j > i for j in spaces.get(id(node), ())):
                    node[i] = ""
                else:
                    del node[i]

def _clipped_body(key):
    if len(key) != 255:
        return None
    match = re.fullmatch(r"(s[12]\.(?:stitches|buildingBlocks)\..+?\.\d+-\d+)(?:\..*)?", key)
    if not match:
        return None
    branches = [part for part in match[1].split(".") if part in ("then", "otherwise")]
    full = f"{match[1]}.{'-'.join(['root', *branches])}.__body_template__"
    return full if len(full) > 255 and full.startswith(key) else None

def _render(doc, adapter, rows):
    lookup = list(doc["stitches"]) if adapter == "story" else _catalog(doc)
    dice_knots = _dice_knots(doc["stitches"]) if adapter == "story" else set()
    plans = []
    writes = []
    spaces = {}
    for row in rows:
        key, text, stage = row["key"], row["translation"], row["stage"]
        full = _clipped_body(key)
        if full or key.endswith((".__template__", ".__body_template__")):
            if stage > 0 and text:
                plan = _template(doc, {**row, "key": full} if full else row, adapter)
                if plan is not None:
                    plans.append((*plan, text))
            continue
        if not stage and not text or stage < 0 or ("spirits" in doc and key.endswith("_name")):
            continue
        path = _path(doc, adapter, key, lookup)
        target = _at(doc, path[:-1])
        field = int(path[-1]) if type(target) is list else path[-1]
        if target[field] != row["original"]:
            raise ValueError(f"Source mismatch: {key}")
        if dice_knots and field == "option" and path[0] == "stitches" and path[1] in dice_knots:
            continue
        if text == " ":
            parent = doc
            for part in path:
                if type(parent) is list:
                    part = int(part)
                    spaces.setdefault(id(parent), set()).add(part)
                parent = parent[part]
        if text != " " and text.isspace():
            text = ""
        writes.append((target, field, text))
        if adapter == "fight" and field in ("name", "possessive") and text.strip() and text != target[field]:
            doc["proper"] = True
    for target, field, text in writes:
        target[field] = text
    replaced = set()
    for path, target, start, end, slots, silent, body, text in sorted(
            plans, key=lambda p: (p[6], -len(p[0]), -p[2])):
        if body and id(target) in replaced:
            continue
        if not body:
            if not _pure(target):
                continue
            replaced.add(id(target))
        _rewrite(target, start, end, slots, silent, text, body)
    if plans or writes:
        _glue(doc, spaces)


class _HtmlBlockParser(HTMLParser):
    def __init__(self, text: str) -> None:
        super().__init__(convert_charrefs=False)
        self.text = text
        self.line_offsets = [0, *(match.end() for match in re.finditer("\n", text))]
        self.open_block: tuple[str, int] | None = None
        self.blocks: dict[str, tuple[int, int]] = {}

    def text_offset(self) -> int:
        line, column = self.getpos()
        return self.line_offsets[line - 1] + column

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        if tag in ("h2", "h3", "p"):
            self.open_block = tag, self.text_offset() + len(self.get_starttag_text())

    def handle_startendtag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        pass

    def handle_endtag(self, tag: str) -> None:
        if self.open_block is None or self.open_block[0] != tag:
            return
        _, start = self.open_block
        end = self.text_offset()
        if self.text[start:end].strip():
            self.blocks[f"block.{len(self.blocks):03d}"] = (start, end)
        self.open_block = None

def _credits(source, rows):
    text = source.decode()
    parser = _HtmlBlockParser(text)
    parser.feed(text)
    parser.close()
    by_key = {row["key"]: row for row in rows}
    for key, (start, end) in reversed(parser.blocks.items()):
        row = by_key[key]
        if row["original"] != text[start:end]:
            raise ValueError(f"Source mismatch: {key}")
        if row["stage"] > 0:
            text = text[:start] + row["translation"] + text[end:]
    return text.encode()

def _tsv(rows, spirits, *, include_json=False):
    tables, rejected = compile_ui_strings(rows, spirit_rows=spirits)
    if rejected:
        raise ValueError(rejected)
    def escape(text):
        return text.replace("\\", "\\\\").replace("\t", "\\t").replace("\n", "\\n").replace("\r", "\\r")
    tsv = "".join(f"{kind}\t{escape(key)}\t{escape(value)}\n" for kind in ("exact", "format")
                  for key, value in tables[kind].items()).encode()
    return (tsv, orjson.dumps({"schema": "sorcery-ui-strings/v1", **tables})) if include_json else tsv

def _documents(repo_root):
    config = orjson.loads((repo_root / "config/sources.json").read_bytes())
    docs = config["documents"]
    paths = config["translation_paths"]
    for index, (first, adapter, container, name) in enumerate(docs):
        stop = docs[index + 1][0] if index + 1 < len(docs) else len(paths)
        yield adapter, config["containers"][container], name, paths[first:stop]

def _compile(source, root, spec, review):
    adapter, folder, name, routes = spec
    if review and adapter not in ("fight", "story"):
        return {}
    if adapter == "story":
        name = name.replace("Reference.json", ".json")
    member = folder + "/" + name
    data = (source / member).read_bytes()
    groups = {route: list(_rows(root, route, review)) for route in routes}
    rows = [row for group in groups.values() for row in group]
    texts = [row["translation"] for row in rows]
    if adapter == "html":
        return {member: _credits(data, rows)}, texts, []
    doc = orjson.loads(data)
    if adapter == "story":
        ink = member.replace(".json", ".inkcontent")
        indexed = _story(doc, (source / ink).read_bytes())
    if review:
        return {route: _topology(doc, adapter, group) for route, group in groups.items()}
    _render(doc, adapter, rows)
    if adapter == "story":
        main, body = _encode_story(doc, indexed)
        return {member: main, ink: body}, texts, []
    return {member: orjson.dumps(doc)}, texts, rows if name == "spirits.json" else []


def compile_locale(repo_root: Path, source_root: Path, utf8_root: Path) -> CompiledLocale:
    members, characters, spirits = {}, set(), []
    root = utf8_root / "模版句"
    docs = list(_documents(repo_root))
    with ThreadPoolExecutor(max_workers=4) as pool:
        jobs = [pool.submit(_compile, source_root, root, spec, False) for spec in docs]
        ui = list(_rows(root, "common/native_ui.json"))
        for job in jobs:
            files, texts, names = job.result()
            members.update(files)
            characters.update(_TOKEN.sub("", "".join(texts)))
            spirits.extend(names)
    tsv, ui_json = _tsv(ui, spirits, include_json=True)
    for row in ui:
        if row["stage"] > 0:
            characters.update(row["translation"])
    characters.difference_update("\n\r\t")
    coverage = ("".join(sorted(characters)) + "\n").encode()
    summary = dict(documents=len(docs), members=len(members), ui=tsv.count(b"\n"), characters=len(characters))
    return CompiledLocale(members, tsv, ui_json, coverage, summary)

def _slot_op(node, then_count):
    if "condition" in node:
        return f"cond:{then_count}" + ("" if node.get("otherwise") else "?")
    if "tag" in node:
        return "tag:" + node["tag"][0]
    if "buildingBlock" in node:
        return "bb:" + node["buildingBlock"]
    return {"cycle": "cyc", "random": "rnd", "sequence": "seq", "doFuncs": "doFuncs"}[next(iter(node))]

def _topology(doc, adapter, rows):
    lookup = list(doc["stitches"]) if adapter == "story" else None
    windows, templates, leaves = {}, {}, {}
    for row in rows:
        key = row["key"]
        if not key.endswith((".__template__", ".__body_template__")):
            if len(key) < 250:
                leaves[canonical_pointer(_path(doc, adapter, key, lookup))] = key
            continue
        plan = _template(doc, row, adapter, review=True)
        if plan:
            path, target, start, end, slots, _, _ = plan
            pointer = canonical_pointer(path)
            windows.setdefault(pointer, {})[start] = end, key
            templates[key] = [(token, target[i], f"{pointer}/{i}") for token, i in slots.items()]

    def refs(node, path):
        if path in leaves:
            yield leaves[path]
        elif type(node) is dict:
            for field, value in node.items():
                yield from refs(value, f"{path}/{field}")
        elif type(node) is list:
            nested = windows.get(path, {})
            i = 0
            while i < len(node):
                if i in nested:
                    i, child = nested[i]
                    yield child
                else:
                    yield from refs(node[i], f"{path}/{i}")
                    i += 1

    for slots in templates.values():
        for index, (token, node, path) in enumerate(slots):
            count = len(list(refs(node.get("then"), path + "/then"))) if "condition" in node else 0
            slots[index] = token, _slot_op(node, count), list(refs(node, path))
    return rows, templates


def build_topology_delta(source_root: Path, utf8_root: Path) -> bytes:
    repo = Path(__file__).resolve().parents[2]
    routes = {}
    for spec in _documents(repo):
        routes.update(_compile(source_root, utf8_root / "模版句", spec, True))
    # Compare against the exact inference used by the installed script.
    script = """
const { indexRows } = require('./25-routes.js');
const { deriveOp } = require('./30-sentences.js');
const routes = JSON.parse(require('fs').readFileSync(0, 'utf8'));
const d = {};
for (const [route, [rows, templates]] of Object.entries(routes)) {
  const index = indexRows(rows, route);
  for (const [key, slots] of Object.entries(templates)) {
    const base = key.slice(0, key.lastIndexOf('.') + 1);
    const entries = [];
    slots.forEach(([token, op, keys], i) => {
      const children = index.directChildrenByOwnerSlot.get(key)?.get(token) || [];
      if (children.length !== keys.length || keys.some((k, j) => children[j].key !== k)) {
        entries.push([i, op, keys.map(k => k.startsWith(base) ? '~' + k.slice(base.length) : k)]);
      } else if (deriveOp(index.get(key), token, children) !== op) entries.push([i, op]);
    });
    if (entries.length) (d[route] ||= {})[key] = entries;
  }
}
process.stdout.write(JSON.stringify({ v: 3, d }));
"""
    result = subprocess.run(["node", "-e", script], cwd=repo / "review-script/userscript",
                            input=orjson.dumps(routes), stdout=subprocess.PIPE, check=True)
    return gzip.compress(result.stdout, compresslevel=9, mtime=0)


def write_topology_delta_module(source_root: Path, utf8_root: Path, output_path: Path):
    packed = base64.b64encode(build_topology_delta(source_root, utf8_root)).decode()
    module = """// sorcery-paratranz-review:module=28-topology-delta
(function (ns) {
  'use strict';
  const packed = '%s';
  let pending;
  async function unpack() {
    const raw = atob(packed);
    const bytes = new Uint8Array(raw.length);
    for (let i = 0; i < raw.length; i++) bytes[i] = raw.charCodeAt(i);
    const stream = new DecompressionStream('gzip');
    const writer = stream.writable.getWriter();
    const reader = stream.readable.getReader();
    const writing = writer.write(bytes).then(() => writer.close());
    const decoder = new TextDecoder();
    let text = '';
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      text += decoder.decode(value, { stream: true });
    }
    await writing;
    return JSON.parse(text + decoder.decode());
  }
  ns.topologyDelta = { load: () => pending ||= unpack() };
})(globalThis.SorceryParaTranz ||= {});
"""
    output_path.write_text(module % packed, encoding="utf-8", newline="\n")
