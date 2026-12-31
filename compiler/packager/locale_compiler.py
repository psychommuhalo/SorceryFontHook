"""Compile Sorcery source documents and their translation routes in one pass."""
import re
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from hashlib import blake2s
from html.parser import HTMLParser
from pathlib import Path

import orjson

from .ast_schema import CONDITION_BRANCHES, RENDER_KEYS
from .primitives import _pointer_tokens, canonical_pointer
from .template_core import (
    ALIASES, TOKEN, TemplatePlan, at, chinese, clean_fragment, dot_path, has_han, has_untranslated_leaf,
    mixed_english, mixed_story_english, plan_template, split_translation, template_key,
    untranslated_english, visible_text,
)
from .ui_strings import combat_pronouns_tsv, compile_ui_strings


@dataclass
class CompiledLocale:
    members: dict[str, bytes]
    ui_strings_tsv: bytes
    ui_strings_json: bytes
    font_coverage_txt: bytes
    summary: dict
    qa_report: dict


@dataclass(frozen=True)
class NativeEntry:
    row: dict
    path: tuple[str | int, ...]
    start: int
    end: int
    plan: TemplatePlan | None


_FIGHT_SECTIONS = ("opening", "playerLeads", "monsterLeads", "playerDefends", "damageCaused", "monstersPlan")
_FIGHT_TEXT = ("weakeningText", "failingText", "endText")
_PLAY_KINDS = ("strong", "weak", "dodge", "defend")
_STORY_BREAK = re.compile(r"(?:\s*<br\s*/?>\s*)+", re.IGNORECASE)
_MARKUP = re.compile(r"<[^>]*>")


def _native_entry(member, path, original, context, plan=None):
    start, end = (plan.start, plan.end) if plan else (0, 1)
    prefix = "/" + member
    pointer = prefix + canonical_pointer(path)
    if len(pointer.encode()) > 160:
        digest = blake2s(pointer.encode(), digest_size=12).hexdigest()
        readable = pointer.encode()[:134].decode(errors="ignore").rpartition("/")[0]
        pointer = f"{readable or prefix}/~h{digest}"
    key = f"{pointer}@{start}:{end}"
    row = dict(key=key, original=original, translation="", stage=0,
               context=context.encode()[:40].decode(errors="ignore"))
    return NativeEntry(row, path, start, end, plan)


def _visible_literal(value):
    return bool(_MARKUP.sub("", value).strip())


def _native_slot(node):
    if type(node) is list:
        return "Branch" if any(_native_slot(child) or type(child) is str and _visible_literal(child)
                               for child in node) else None
    if type(node) is not dict:
        return None
    if "condition" in node:
        return "Condition" if any(_native_slot(node.get(key)) or
                                  type(node.get(key)) is str and _visible_literal(node[key])
                                  for key in CONDITION_BRANCHES) else None
    if block := node.get("buildingBlock"):
        return re.sub(r"[^A-Za-z0-9]", "", block)[:36].capitalize() or "Block"
    for field in ("tag", "sequence", "cycle", "random"):
        if field in node:
            if field == "tag" and node[field] and type(node[field][0]) is str:
                return re.sub(r"[^A-Za-z0-9]", "", node[field][0])[:36] or "Tag"
            return field.capitalize()
    return None


def _native_body(node, path, context, member, *, story=False, after=None):
    if type(node) is str:
        if _visible_literal(node):
            yield _native_entry(member, path, node, context)
    elif type(node) is dict:
        yield from _native_children(node, path, context, member, story=story)
        if after:
            yield from after(node)
    elif type(node) is list:
        index = 0
        while index < len(node):
            start = index
            slots, literals, children = {}, [], []
            while index < len(node):
                child = node[index]
                if type(child) is str and not (story and _STORY_BREAK.fullmatch(child)):
                    literals.append(child)
                elif name := _native_slot(child):
                    token = f"⟦{name}:{len(slots) + 1:02}⟧"
                    slots[token] = index
                    literals.append(token)
                    children.append(index)
                else:
                    break
                index += 1
            if index - start > 1 and any(type(item) is str and _visible_literal(item) for item in node[start:index]):
                plan = TemplatePlan(list(path), node, start, index, slots, {}, True)
                yield _native_entry(member, path, "".join(literals), context, plan)
                for child in children:
                    yield from _native_children(node[child], (*path, child), context, member, story=story)
            else:
                index = max(start + 1, index)
                for child in range(start, index):
                    yield from _native_children(node[child], (*path, child), context, member, story=story)
            if after:
                yield from after(node[start:index])


def _native_children(node, path, context, member, *, story):
    if type(node) is dict:
        if "option" in node:
            context = "Story choice text / " + context.partition(" / ")[2]
        for field in (*CONDITION_BRANCHES, "option", "options", "content"):
            if field in node:
                yield from _native_body(node[field], (*path, field), context, member, story=story)
        for field in ("sequence", "cycle", "random"):
            for i, arm in enumerate(node.get(field, ())):
                yield from _native_body(arm, (*path, field, i), context, member, story=story)
        if node.get("action") == "Map":
            yield from _native_body(node.get("userInfo", {}).get("options"),
                                    (*path, "userInfo", "options"), context, member, story=story)
    else:
        yield from _native_body(node, path, context, member, story=story)


def _story_links(node):
    if type(node) is list:
        for child in node:
            yield from _story_links(child)
    elif type(node) is dict and "debugOnlyOption" not in node:
        for field in ("divert", "linkPath"):
            value = node.get(field)
            if type(value) is str:
                yield value
        for field in (*CONDITION_BRANCHES, "sequence", "cycle", "random", "options", "content"):
            child = node.get(field)
            condition = node.get("condition")
            if (field == "then" and type(condition) is dict and condition.get("func") == "FlagIsSet" and
                    condition.get("params") in (["DEBUG"], ["DEBUG_TELEPORTERS"])):
                continue
            yield from _story_links(child)
        info = node.get("userInfo")
        if type(info) is dict:
            yield from _story_links(info.get("options"))
            for field in ("win", "lose", "fail", "done"):
                if type(info.get(field)) is str:
                    yield info[field]
            yield from info.get("spells", {}).values()


def _story_segments(knot, name, entry):
    base = ("stitches", name)
    children = knot.get("stitches", {}) if type(knot) is dict else {}
    if not children or type(knot) is dict and "content" in knot:
        path = (*base, "content") if type(knot) is dict and "content" in knot else base
        yield path, knot["content"] if path != base else knot
    if not children:
        return
    order = [entry or knot.get("initial"), *children]
    pending = list(reversed(order))
    visited = set()
    while pending:
        child = pending.pop()
        if child not in children or child in visited:
            continue
        visited.add(child)
        node = children[child]
        path = (*base, "stitches", child)
        if type(node) is dict and "content" in node:
            node = node["content"]
            path = (*path, "content")
        yield path, node
        targets = [link.removeprefix(f":{name}:") for link in _story_links(node)]
        pending.extend(reversed(targets))


def _story_blocks(node, blocks):
    for child in _nested_dicts(node):
        name = child.get("buildingBlock")
        if type(name) is str and name in blocks:
            yield name


def _native_story(doc, member):
    knots, blocks = doc["stitches"], doc.get("buildingBlocks", {})
    owners = {name: set() for name in blocks}
    dependencies = {name: tuple(_story_blocks(node, blocks)) for name, node in blocks.items()}
    for name, knot in knots.items():
        pending = list(_story_blocks(knot, blocks))
        while pending:
            block = pending.pop()
            if name not in owners[block]:
                owners[block].add(name)
                pending.extend(dependencies[block])

    used_blocks = set()

    def emit_block(block, owner):
        if block in used_blocks:
            return
        used_blocks.add(block)
        yield from _native_body(blocks[block], ("buildingBlocks", block),
                                f"Story building block / {block}", member, story=True,
                                after=lambda nodes: nearby(nodes, owner))

    def nearby(nodes, owner):
        for block in _story_blocks(nodes, blocks):
            if owners[block] == {owner}:
                yield from emit_block(block, owner)

    pending = [(name, None) for name in reversed(knots)]
    initial, _, segment = doc.get("initial", "start").lstrip(":").partition(":")
    pending.append((initial, segment))
    visited = set()
    while pending:
        name, entry = pending.pop()
        if name not in knots or name in visited:
            continue
        visited.add(name)
        outgoing = []
        for path, node in _story_segments(knots[name], name, entry):
            label = "/".join(str(p) for p in path if p not in ("stitches", "content"))
            yield from _native_body(node, path, f"Story narrative line / {label}", member, story=True,
                                    after=lambda nodes: nearby(nodes, name))
            for link in _story_links(node):
                if link.startswith(":"):
                    target, _, child = link[1:].partition(":")
                    if target != name:
                        outgoing.append((target, child))
        pending.extend(reversed(outgoing))
    for block in blocks:
        yield from emit_block(block, None)


def _native_fight(doc, member):
    def lines(node, path, context):
        if type(node) is list:
            for index, item in enumerate(node):
                yield from _native_body(item, (*path, index), context, member)
        else:
            yield from _native_body(node, path, context, member)

    for name in ("name", "possessive"):
        yield from _native_body(doc.get(name), (name,), f"Combat opponent name / {name}", member)
    for name in _FIGHT_SECTIONS:
        if type(doc.get("situationContent")) is dict:
            path = ("situationContent", name)
            section = doc["situationContent"].get(name)
        else:
            path = (name,)
            section = doc.get(name)
        if type(section) is not dict:
            yield from _native_body(section, path, f"Combat narrative / {name}", member)
            continue
        yield from lines(section.get("formatStrings"), (*path, "formatStrings"), f"Combat format / {name}")
        plays = section.get("plays", section)
        plays_path = (*path, "plays") if plays is not section else path
        for field in ("playerLines", "monsterLines"):
            group = plays.get(field)
            context = f"Combat {field} / {name}"
            if type(group) is dict:
                for kind in _PLAY_KINDS:
                    yield from lines(group.get(kind), (*plays_path, field, kind), context)
            else:
                yield from lines(group, (*plays_path, field), context)
    for name in _FIGHT_TEXT:
        context = f"Combat result text / {name}"
        value = doc.get(name)
        if type(value) is dict:
            for field, child in value.items():
                yield from _native_body(child, (name, field), context, member)
        else:
            yield from _native_body(value, (name,), context, member)


def native_entries(doc, adapter, *, member):
    """Yield ordered native rows with exact leaf addresses or half-open AST windows."""
    if adapter == "story":
        entries = _native_story(doc, member)
    elif adapter == "fight":
        entries = _native_fight(doc, member)
    else:
        raise ValueError(f"Unknown native Ink adapter: {adapter}")
    keys = set()
    for entry in entries:
        key = entry.row["key"]
        if len(key.encode()) > 180 or key in keys:
            raise ValueError(f"Invalid or duplicate native Ink key: {key}")
        keys.add(key)
        yield entry


def resolve_native_key(doc, adapter, key, *, member):
    for entry in native_entries(doc, adapter, member=member):
        if entry.row["key"] == key:
            return entry
    raise KeyError(key)
_EFFECTS = {"divert", "action", "option", "linkPath", "doFuncs", "flagName", "set"}

def _rows(root, route):
    file = root / route
    files = [file] if file.is_file() else sorted(file.parent.glob(file.stem + ".__ptpart-*-of-*.json"))
    if not files:
        raise FileNotFoundError(file)
    for i, part in enumerate(files, 1):
        if part != file and part.name != f"{file.stem}.__ptpart-{i:03}-of-{len(files):03}.json":
            raise ValueError(f"Incomplete translation route: {route}")
        rows = orjson.loads(part.read_bytes())
        for row in rows:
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
        key = ALIASES.get(raw, raw)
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
        return dot_path(adapter, key)
    if adapter == "story":
        return _story_path(doc, lookup, key)
    if "spirits" in doc:
        return ["spirits", key.removesuffix("_name")]
    return lookup[key]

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

def _keep_translated_literals(plan, tokens, literals):
    # Keep each literal with its preceding slot when the translated template moves slots.
    english = {previous: index for index, (previous, text) in enumerate(zip((None, *tokens), literals))
               if untranslated_english(text)}
    if not english:
        return literals
    literals = literals.copy()
    start = plan.start
    for previous, stop in zip((None, *plan.slots), (*plan.slots.values(), plan.end)):
        if previous in english:
            leaves = [item for item in plan.target[start:stop] if type(item) is str]
            existing = "".join(leaves)
            # A translated single space is an explicit deletion. Keep that gap empty too.
            if has_han(existing) or (leaves and not existing):
                literals[english[previous]] = existing
        start = stop + 1
    return literals


def _rewrite(plan, tokens, literals, *, has_effect=_has_effect):
    target, start, end = plan.target, plan.start, plan.end
    slots, silent, body = plan.slots, plan.silent, plan.body
    slot_nodes = {token: target[slots[token]] for token in tokens}
    literals = _keep_translated_literals(plan, tokens, literals)
    if body and tokens == list(slots) and _project(target, start, end, slots, literals):
        return slot_nodes
    order = list(silent.get(None, ()))
    parts = [*order, literals[0]]
    for token, literal in zip(tokens, literals[1:]):
        indices = [slots[token], *silent.get(token, ())]
        order.extend(indices)
        parts.extend((*indices, literal))
    if body:
        original_order = sorted(order)
        for position, index in enumerate(original_order):
            if has_effect(target[index]) and (order[position] != index or
                                              set(order[:position]) != set(original_order[:position])):
                return None
    target[start:end] = [target[x] if type(x) is int else x for x in parts if x != ""]
    return slot_nodes


def _mixed_issue(adapter, text):
    if adapter == "fight" and mixed_english(text):
        return dict(kind="mixed_fight_english")
    if adapter == "story" and mixed_story_english(text):
        return dict(kind="mixed_story_english")


def _report_untranslated_leaves(rewritten, report):
    # The slot nodes survive the rewrite and carry any later nested edits.
    for row, slot_nodes in rewritten:
        if slots := [token for token, node in slot_nodes.items() if has_untranslated_leaf(node)]:
            report(row, dict(kind="untranslated_template_leaf", slots=slots))


_SLOTS = RENDER_KEYS | {"buildingBlock", "condition"}
_SUBSTITUTIONS = {"buildingBlock", "tag"}
_TEXT_FIELDS = {*CONDITION_BRANCHES, "content", "option", *_FIGHT_TEXT}


def _slot(node, keys=_SLOTS):
    return type(node) is dict and not keys.isdisjoint(node)


def _translated_slot(node):
    if not _slot(node):
        return False
    if _slot(node, _SUBSTITUTIONS):
        return True
    # A mixed set of arms still needs clean Chinese joins. Leave English-only slots alone.
    return not has_untranslated_leaf(node) or any(map(has_han, visible_text(node)))


def _word_edge(node, *, end):
    if type(node) is not str:
        return False
    text = _MARKUP.sub("", node).strip()
    edge = text[-1:] if end else text[:1]
    return edge.isascii() and edge.isalnum()


def _glue(node, *, alternatives=False):
    if type(node) is dict:
        for key, child in node.items():
            if key in ("tag", "condition", "params", "doFuncs", "linkPath", "divert"):
                continue
            if type(child) in (dict, list):
                _glue(child, alternatives=key in RENDER_KEYS)
            elif key in _TEXT_FIELDS and type(child) is str:
                node[key] = clean_fragment(child)
    elif type(node) is list:
        has_chinese = None
        for i in range(len(node) - 1, -1, -1):
            child = node[i]
            if type(child) in (dict, list):
                _glue(child)
                continue
            if type(child) is not str or not child:
                continue
            if alternatives:
                node[i] = clean_fragment(child)
                continue
            left = node[i - 1] if i else None
            right = node[i + 1] if i + 1 < len(node) else None
            if child.strip(" \t\xa0"):
                after = child[0].isspace() and _translated_slot(left)
                before = child[-1].isspace() and _translated_slot(right)
                node[i] = clean_fragment(child, after_slot=after, before_slot=before)
            elif _slot(left, _SUBSTITUTIONS) or _slot(right, _SUBSTITUTIONS):
                if has_chinese is None:
                    has_chinese = any(map(has_han, visible_text(node)))
                if has_chinese and not _word_edge(left, end=True) and not _word_edge(right, end=False):
                    del node[i]
            elif len(child) == 1 and chinese(left) and chinese(right):
                del node[i]


def _render(doc, adapter, rows, *, member=None):
    lookup = list(doc["stitches"]) if adapter == "story" else _catalog(doc)
    dice_knots = _dice_knots(doc["stitches"]) if adapter == "story" else set()
    plans = []
    writes = []
    issues = []

    def report(row, issue):
        issues.append(dict(member=member, route=row.get("route"), key=row["key"], **issue))

    for row in rows:
        key, text, stage = row["key"], row["translation"], row["stage"]
        if full_key := template_key(key):
            if stage > 0 and text:
                plan = plan_template(doc, row, full_key, adapter)
                if plan is None:
                    raise ValueError(f"Source template mismatch: {key}")
                tokens, literals, slot_issues = split_translation(text, plan.slots)
                for issue in slot_issues:
                    report(row, issue)
                if issue := _mixed_issue(adapter, text):
                    report(row, issue)
                if untranslated_english(text):
                    report(row, dict(kind="untranslated_template"))
                elif not slot_issues:
                    plans.append((plan, row, tokens, literals))
            continue
        if not stage and not text or stage < 0 or ("spirits" in doc and key.endswith("_name")):
            continue
        path = _path(doc, adapter, key, lookup)
        target = at(doc, path[:-1])
        field = int(path[-1]) if type(target) is list else path[-1]
        if target[field] != row["original"]:
            raise ValueError(f"Source mismatch: {key}")
        if dice_knots and field == "option" and path[0] == "stitches" and path[1] in dice_knots:
            continue
        if stage > 0 and (issue := _mixed_issue(adapter, text)):
            report(row, issue)
        if text.isspace():
            text = ""
        writes.append((target, field, text))
        if adapter == "fight" and field in ("name", "possessive") and text.strip() and text != target[field]:
            doc["proper"] = True
    for target, field, text in writes:
        target[field] = text
    replaced, rewritten = set(), []
    for plan, row, tokens, literals in sorted(
            plans, key=lambda entry: (entry[0].body, -len(entry[0].path), -entry[0].start)):
        target_id = id(plan.target)
        if plan.body and target_id in replaced:
            continue
        if ((not plan.body and not _pure(plan.target)) or
                (slot_nodes := _rewrite(plan, tokens, literals)) is None):
            report(row, dict(kind="effect_conflict"))
            continue
        if slot_nodes and has_han(row["translation"]):
            rewritten.append((row, slot_nodes))
        if not plan.body:
            replaced.add(target_id)
    if adapter in ("story", "fight") and (plans or writes):
        _glue(doc)
    _report_untranslated_leaves(rewritten, report)
    return issues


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

def _source_config(repo_root):
    return orjson.loads((repo_root / "config/sources.json").read_bytes())


def _documents(repo_root, *, config=None):
    if config is None:
        config = _source_config(repo_root)
    docs = config["documents"]
    paths = config["translation_paths"]
    for index, (first, adapter, container, name) in enumerate(docs):
        stop = docs[index + 1][0] if index + 1 < len(docs) else len(paths)
        yield adapter, config["containers"][container], name, paths[first:stop]

def native_documents(repo_root: Path, source_root: Path, *, volumes=(3, 4), kinds=("story", "fight")):
    """Yield (adapter, source member, translation route) for the chosen native volumes."""
    config = _source_config(repo_root)["native_volumes"]
    kinds = frozenset(kinds)
    if not kinds or kinds - {"story", "fight"}:
        raise ValueError(f"Invalid native Ink document kinds: {sorted(kinds)}")
    for volume in dict.fromkeys(volumes):
        if str(volume) not in config:
            raise ValueError(f"Unsupported native Ink volume: {volume}")
        spec = config[str(volume)]
        route = spec["routes"]
        if "story" in kinds:
            member = spec["story"]
            yield "story", member, f"{route}/{Path(member).name}"
        if "fight" in kinds:
            fights = source_root / spec["fights"]
            if not fights.is_dir():
                raise FileNotFoundError(fights)
            for file in sorted(fights.glob("*.json")):
                if file.name != "combat-ai-defs.json":
                    yield "fight", f"{spec['fights']}/{file.name}", f"{route}/FightScenes/{file.name}"


def read_native_document(source_root: Path, adapter, member):
    """Read an original native document, expanding indexed story content."""
    source = source_root / member
    doc = orjson.loads(source.read_bytes())
    indexed = _story(doc, source.with_suffix(".inkcontent").read_bytes()) if adapter == "story" else None
    return doc, indexed


def _native_effect(node):
    if type(node) is dict:
        return ("buildingBlock" in node or type(node.get("condition")) is dict or
                not _EFFECTS.isdisjoint(node) or any(map(_native_effect, node.values())))
    return type(node) is list and any(map(_native_effect, node))


def _render_native(doc, adapter, rows, *, member, route):
    entries = {entry.row["key"]: entry for entry in native_entries(doc, adapter, member=member)}
    issues, writes, plans = [], [], []
    seen = set()

    def report(key, issue):
        issues.append(dict(member=member, route=route, key=key, **issue))

    for row in rows:
        key, text, stage = row["key"], row["translation"], row["stage"]
        entry = entries.get(key)
        if entry is None or entry.row["original"] != row["original"] or key in seen:
            raise ValueError(f"Source mismatch or duplicate row: {route}: {key}")
        seen.add(key)
        if stage < 0 or stage == 0 and not text:
            continue
        if entry.plan is not None:
            if not text:
                continue
            tokens, literals, slot_issues = split_translation(text, entry.plan.slots)
            for issue in slot_issues:
                report(key, issue)
            if stage > 0 and untranslated_english(text):
                report(key, dict(kind="untranslated_template"))
            elif not slot_issues:
                plans.append((entry, row, tokens, literals))
        else:
            target = at(doc, entry.path[:-1])
            field = entry.path[-1]
            writes.append((target, field, "" if text.isspace() else text))
            if adapter == "fight" and entry.path in (("name",), ("possessive",)) and text.strip() and text != target[field]:
                doc["proper"] = True
        if stage > 0 and (issue := _mixed_issue(adapter, text)):
            report(key, issue)

    for target, field, text in writes:
        target[field] = text
    rewritten = []
    for entry, row, tokens, literals in sorted(plans, key=lambda item: (-len(item[0].path), -item[0].start)):
        slot_nodes = _rewrite(entry.plan, tokens, literals, has_effect=_native_effect)
        if slot_nodes is None:
            report(row["key"], dict(kind="effect_conflict"))
        elif slot_nodes and row["stage"] > 0 and has_han(row["translation"]):
            rewritten.append((row["key"], slot_nodes))
    if writes or plans:
        _glue(doc)
    _report_untranslated_leaves(rewritten, report)
    return issues


def _compile_native(source_root, native_root, spec):
    adapter, member, route = spec
    doc, indexed = read_native_document(source_root, adapter, member)
    rows = list(_rows(native_root, route))
    issues = _render_native(doc, adapter, rows, member=member, route=route)
    texts = [row["translation"] for row in rows]
    if adapter == "story":
        main, body = _encode_story(doc, indexed)
        return {member: main, Path(member).with_suffix(".inkcontent").as_posix(): body}, texts, [], issues
    return {member: orjson.dumps(doc)}, texts, [], issues


def _compile(source, root, spec):
    adapter, folder, name, routes = spec
    member = folder + "/" + name
    data = (source / member).read_bytes()
    rows = [dict(row, route=route) for route in routes for row in _rows(root, route)]
    texts = [row["translation"] for row in rows]
    if adapter == "html":
        return {member: _credits(data, rows)}, texts, [], []
    doc = orjson.loads(data)
    if adapter == "story":
        ink = Path(member).with_suffix(".inkcontent").as_posix()
        indexed = _story(doc, (source / ink).read_bytes())
    issues = _render(doc, adapter, rows, member=member)
    if adapter == "story":
        main, body = _encode_story(doc, indexed)
        return {member: main, ink: body}, texts, [], issues
    return {member: orjson.dumps(doc)}, texts, rows if name == "spirits.json" else [], issues


def compile_locale(repo_root: Path, source_root: Path, utf8_root: Path, *,
                   volumes=None, native_root: Path | None = None) -> CompiledLocale:
    members, characters, spirits, issues = {}, set(), [], []
    root = utf8_root / "模版句"
    config = _source_config(repo_root)
    selected = frozenset(config["volumes"] if volumes is None else volumes)
    containers = set(config["containers"])
    legacy_volumes = {volume for volume in selected if {f"s{volume}", f"s{volume}_stub"} & containers}
    native_volumes = sorted(selected - legacy_volumes)
    if not selected or any(str(volume) not in config.get("native_volumes", {}) for volume in native_volumes):
        raise ValueError(f"Unsupported locale volumes: {sorted(selected)}")
    legacy_folders = containers & {f"s{volume}{suffix}" for volume in legacy_volumes for suffix in ("", "_stub")}
    docs = ([spec for spec in _documents(repo_root, config=config) if spec[1] in legacy_folders | {"common"}]
            if legacy_volumes else [])
    native = list(native_documents(repo_root, source_root, volumes=native_volumes)) if native_volumes else []
    ui_route = "common/native_ui.json"
    with ThreadPoolExecutor(max_workers=4) as pool:
        jobs = [pool.submit(_compile, source_root, root, spec) for spec in docs]
        jobs.extend(pool.submit(_compile_native, source_root, native_root or root, spec) for spec in native)
        try:
            ui = list(_rows(root, ui_route))
        except FileNotFoundError:
            if legacy_volumes:
                raise
            ui = []
        for job in jobs:
            files, texts, names, findings = job.result()
            members.update(files)
            characters.update(TOKEN.sub("", "".join(texts)))
            spirits.extend(names)
            issues.extend(findings)
    tsv, ui_json = _tsv(ui, spirits, include_json=True)
    for row in ui:
        if row["stage"] > 0:
            characters.update(row["translation"])
    characters.difference_update("\n\r\t")
    coverage = ("".join(sorted(characters)) + "\n").encode()
    summary = dict(documents=len(docs) + len(native), members=len(members), ui=tsv.count(b"\n"), characters=len(characters))
    members["combat-pronouns.tsv"] = combat_pronouns_tsv(ui)
    qa_report = dict(schema="sorcery-locale-qa/v1", issues=issues)
    return CompiledLocale(members, tsv, ui_json, coverage, summary, qa_report)
