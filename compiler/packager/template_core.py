"""Plan Sorcery template windows using the same source for compilation and review."""

import re
from collections import Counter
from dataclasses import dataclass


RENDER_KEYS = frozenset({"tag", "cycle", "random", "sequence"})
CONDITION_BRANCHES = ("then", "otherwise")
TOKEN = re.compile(r"⟦[^⟦⟧]+⟧")
_BODY_SUFFIX = ".__body_template__"
_CLIPPED_BODY = re.compile(r"(s[12]\.(?:stitches|buildingBlocks)\..+?\.\d+-\d+)(?:\..*)?")
ALIASES = {"cyc": "cycle", "seq": "sequence", "else": "otherwise", "opt": "option"}
_HAN = re.compile(r"[㐀-䶿一-鿿豈-﫿]")
_CJK = re.compile(r"[㐀-䶿一-鿿豈-﫿　-〿！-＠［-｀｛-･]")
_LATIN = re.compile(r"[A-Za-z]")
_ASCII_WORD = re.compile(r"[A-Za-z0-9]")
_TAG = re.compile(r"<[^>]*>")
_STYLE = re.compile(r"</?(?:i|b|u|em|strong|font|span|color)(?=[\s/>])")
_MARKUP_TOKEN = re.compile(r"""</?[a-zA-Z](?:[^'"<>]|'[^']*'|"[^"]*")*>|[ \t\xa0]""")
_SPACE_NEIGHBOR = re.compile(r"[㐀-䶿一-鿿豈-﫿。！？，、；：“”‘’（）《》【】—…]")
_QA_MARKUP = re.compile(r"<[^>]*>|\[[^\[\]]*\]|\b[A-Z]{3}\b", re.ASCII)
_ROMAN = re.compile(r"[IVXLCDM]+")
# AST tags name substitutions such as PLAYER TEXT and the monster.
_VISIBLE_LEAF_KEYS = (RENDER_KEYS - {"tag"}) | set(CONDITION_BRANCHES) | {"content", "option", "options"}


@dataclass
class TemplatePlan:
    path: list
    target: list
    start: int
    end: int
    slots: dict[str, int]
    silent: dict[str | None, list[int]]
    body: bool


def _clipped_body(key):
    if len(key) != 255 or not (match := _CLIPPED_BODY.fullmatch(key)):
        return None
    branches = [part for part in match[1].split(".") if part in CONDITION_BRANCHES]
    full = f"{match[1]}.{'-'.join(['root', *branches])}{_BODY_SUFFIX}"
    return full if len(full) > 255 and full.startswith(key) else None


def template_key(key):
    if key.endswith((".__template__", _BODY_SUFFIX)):
        return key
    return _clipped_body(key)


def _window(original, target, start, end):
    slots, silent = {}, {}
    last = None
    for i in range(start, end):
        node = target[i]
        if type(node) is str:
            if not original.startswith(node):
                return None
            original = original[len(node):]
            continue
        token = TOKEN.match(original)
        if type(node) is dict and node.keys() == {"doFuncs"}:
            calls = node["doFuncs"]
            block = calls[0].get("buildingBlock", "") if calls else ""
            name = re.sub(r"[^A-Za-z0-9]", "", block)
            if not name or not token or token[0][1:].partition(":")[0].casefold() != name.casefold():
                silent.setdefault(last, []).append(i)
                continue
        elif type(node) is dict and "condition" in node and not _may_render(node):
            silent.setdefault(last, []).append(i)
            continue
        if not token or token[0] in slots:
            return None
        last = token[0]
        slots[last] = i
        original = original[token.end():]
    return (slots, silent) if not original else None


def dot_path(adapter, key):
    parts = key.removesuffix(".__template__").split(".")[2:]
    if adapter == "story" and parts[0] == "json":
        parts.pop(0)
    return [part if i and parts[i - 1] == "stitches" else ALIASES.get(part, part)
            for i, part in enumerate(parts)]


def at(node, path):
    for key in path:
        node = node[int(key) if type(node) is list else key]
    return node


def plan_template(doc, row, key, adapter):
    body = key.endswith(_BODY_SUFFIX)
    if body:
        parts = key.split(".")
        path = parts[1:-3]
        start, end = map(int, parts[-3].split("-"))
    else:
        path = dot_path(adapter, key)
    target = at(doc, path)
    if not body:
        start, end = 0, len(target)
    layout = _window(row["original"], target, start, end)
    if layout is None:
        return None
    slots, silent = layout
    return TemplatePlan(path, target, start, end, slots, silent, body)


def split_translation(text, slots):
    tokens = TOKEN.findall(text)
    literals = TOKEN.split(text)
    occurrences = Counter(tokens)
    issues = []
    if missing := [token for token in slots if token not in occurrences]:
        issues.append(dict(kind="missing_slots", missing=missing))
    unknown = [token for token in occurrences if token not in slots]
    duplicate = [token for token, count in occurrences.items() if count > 1]
    stray_brackets = any("⟦" in text or "⟧" in text for text in literals)
    if unknown or duplicate or stray_brackets:
        issues.append(dict(kind="invalid_slots", unknown=unknown, duplicate=duplicate,
                           stray_brackets=stray_brackets))
    return tokens, literals, issues


def _render_values(node):
    if "condition" in node:
        return (node.get(branch) for branch in CONDITION_BRANCHES)
    return (node[key] for key in RENDER_KEYS if key in node)


def _may_render(node):
    if type(node) is str:
        return bool(node)
    if type(node) is list:
        return any(map(_may_render, node))
    if type(node) is dict:
        return "buildingBlock" in node or any(map(_may_render, _render_values(node)))
    return False


def visible_text(node):
    if type(node) is str:
        yield _TAG.sub("", node)
    elif type(node) is list:
        for item in node:
            yield from visible_text(item)
    elif type(node) is dict:
        for child in _render_values(node):
            yield from visible_text(child)


def chinese(node):
    text = "".join(visible_text(node))
    return bool(_CJK.search(text)) and not _ASCII_WORD.search(text)


def clean_fragment(text, *, after_slot=False, before_slot=False):
    """Remove one gap at a Chinese style or slot boundary, keeping markup verbatim."""
    if not (" " in text or "\t" in text or "\xa0" in text) or not (after_slot or before_slot or "<" in text):
        return text
    styles = {}
    spaces = []
    for match in _MARKUP_TOKEN.finditer(text):
        start, end = match.span()
        if match[0].isspace():
            spaces.append(start)
        elif _STYLE.match(match[0]):
            styles[start] = end
    ends = {end: start for start, end in styles.items()}
    parts = []
    kept = 0
    for index in spaces:
        left, right = index, index + 1
        while left in ends:
            left = ends[left]
        while right in styles:
            right = styles[right]
        at_slot = (after_slot and left == 0) or (before_slot and right == len(text))
        if not at_slot and left == index and right == index + 1:
            continue
        if left and not _SPACE_NEIGHBOR.match(text[left - 1]):
            continue
        if right < len(text) and not _SPACE_NEIGHBOR.match(text[right]):
            continue
        if left or right < len(text):
            parts.append(text[kept:index])
            kept = index + 1
    if not parts:
        return text
    parts.append(text[kept:])
    return "".join(parts)


def mixed_english(text):
    text = _TAG.sub("", TOKEN.sub("", text))
    return bool(_HAN.search(text) and _LATIN.search(text))


def _qa_text(text):
    return _QA_MARKUP.sub("", TOKEN.sub("", text))


def has_han(text):
    return bool(_HAN.search(_qa_text(text)))


def mixed_story_english(text):
    text = _qa_text(text)
    return bool(_HAN.search(text) and _LATIN.search(text))


def untranslated_english(text):
    text = _qa_text(text).strip()
    return bool(_LATIN.search(text) and not _HAN.search(text) and not _ROMAN.fullmatch(text))


def has_untranslated_leaf(node):
    if type(node) is str:
        return untranslated_english(node)
    if type(node) is list:
        return any(map(has_untranslated_leaf, node))
    if type(node) is dict:
        return any(has_untranslated_leaf(value) for field, value in node.items() if field in _VISIBLE_LEAF_KEYS)
    return False
