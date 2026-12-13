"""Runtime-equivalent boundary cleanup and deterministic preview diagnostics."""

from __future__ import annotations

from dataclasses import dataclass
from functools import lru_cache
import logging
from pathlib import Path
import re
from typing import Iterable


PUNCTUATION_RULES_PATH = (
    Path(__file__).resolve().parents[2] / "config" / "SorceryFontHook.release.ini"
)
_ASCII_WORD = re.compile(r"[A-Za-z]+(?:['’-][A-Za-z]+)*")
_CJK_SPACING = re.compile(
    r"(?=([\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff][ \t]+"
    r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]))"
)
_MAX_REPLACEMENTS = 192
_LOGGER = logging.getLogger(__name__)
_PUNCTUATION_SPACES = " \t\u3000\u00A0"
_INLINE_TAGS = frozenset({"i", "b", "u", "em", "strong", "font", "span", "color"})
_TAG_START = re.compile(r"<(?=[A-Za-z/])")
_TAG = re.compile(r"""</?([^\s/>]*)[^>"']*(?:(?:"[^"]*"|'[^']*')[^>"']*)*>""")
_CROSS_TAG_MARKS = frozenset(",、，.。!！?？:：;；”—’…")


@dataclass(frozen=True)
class PunctuationRules:
    enabled: bool
    max_passes: int
    cjk_only: bool
    ignore_spaces_between: bool
    repeat_until_stable: bool
    remove_cjk_interword_spaces: bool
    replacements: tuple[tuple[str, str], ...]


def _invalid(path: Path) -> ValueError:
    return ValueError(f"punctuation rules are missing or invalid: {path}")


def _parse_on_off(value: str) -> bool:
    if value == "on":
        return True
    if value == "off":
        return False
    raise ValueError


def _valid_rule_text(value: str, minimum: int) -> bool:
    return (
        minimum <= len(value) <= 8
        and all(0 < ord(character) <= 0xFFFF for character in value)
    )


def load_punctuation_rules(path: Path | None = None) -> PunctuationRules:
    """Read the release INI, an explicit file, or an installed hook directory."""

    selected = PUNCTUATION_RULES_PATH if path is None else Path(path)
    if selected.is_dir():
        player = selected / "mods/SorceryFontHook.ini"
        selected = player if player.exists() else selected / "defaults/mods/SorceryFontHook.ini"
    try:
        if not selected.is_file() or selected.is_symlink():
            raise _invalid(selected)
        raw = selected.read_bytes()
        if not raw or len(raw) > 65536:
            raise _invalid(selected)
        text = raw.decode("utf-8-sig")
        if "\0" in text:
            raise _invalid(selected)
        names = {"[punctuation]": "settings", "[punctuation_replace]": "replace"}
        section: str | None = None
        sections: set[str] = set()
        settings: dict[str, object] = {
            "remove_cjk_interword_spaces": True,
        }
        seen_settings: set[str] = set()
        required = {
            "enabled",
            "max_passes",
            "cjk_only",
            "ignore_spaces_between",
            "repeat_until_stable",
        }
        allowed = required | {"remove_cjk_interword_spaces"}
        replacements: list[tuple[str, str]] = []
        sources: set[str] = set()

        for raw_line in text.split("\n"):
            if raw_line.endswith("\r"):
                raw_line = raw_line[:-1]
            content = raw_line.strip(" \t")
            if (
                not content
                or content.startswith(";")
                or content.startswith("#")
                or content.startswith("//")
            ):
                continue
            if content in names:
                candidate = names[content]
                if candidate in sections:
                    raise _invalid(selected)
                sections.add(candidate)
                section = candidate
                continue
            if content.startswith('[') and content.endswith(']'):
                section = None
                continue
            if section is None:
                continue
            if content.startswith("[") or content.endswith("]"):
                raise _invalid(selected)
            key, separator, value = content.partition("=")
            key = key.strip(" \t")
            value = value.strip(" \t")
            if not separator or not key or not value:
                raise _invalid(selected)

            if section == "settings":
                if key not in allowed or key in seen_settings:
                    raise _invalid(selected)
                seen_settings.add(key)
                if key == "max_passes":
                    if not value.isascii() or not value.isdecimal():
                        raise _invalid(selected)
                    parsed = int(value)
                    if parsed <= 0 or parsed > 64:
                        raise _invalid(selected)
                    settings[key] = parsed
                else:
                    settings[key] = _parse_on_off(value)
                continue

            source = key[1:] if key.startswith(r"\;") else key
            if (
                not _valid_rule_text(source, 2)
                or not _valid_rule_text(value, 1)
                or len(value) > len(source)
                or source == value
                or source in sources
            ):
                raise _invalid(selected)
            if len(replacements) == _MAX_REPLACEMENTS:
                _LOGGER.warning("punctuation rules exceed limit %d: %s", _MAX_REPLACEMENTS, selected)
                raise _invalid(selected)
            sources.add(source)
            replacements.append((source, value))

        if sections != {"settings", "replace"} or not required.issubset(seen_settings):
            raise _invalid(selected)
        if not replacements:
            raise _invalid(selected)
        return PunctuationRules(
            enabled=bool(settings["enabled"]),
            max_passes=int(settings["max_passes"]),
            cjk_only=bool(settings["cjk_only"]),
            ignore_spaces_between=bool(settings["ignore_spaces_between"]),
            repeat_until_stable=bool(settings["repeat_until_stable"]),
            remove_cjk_interword_spaces=bool(
                settings["remove_cjk_interword_spaces"]
            ),
            replacements=tuple(replacements),
        )
    except (OSError, UnicodeError, ValueError) as error:
        if isinstance(error, ValueError) and str(error).startswith("punctuation rules"):
            raise
        raise _invalid(selected) from error


def _is_cjk_ideograph(character: str) -> bool:
    value = ord(character)
    return (
        0x3400 <= value <= 0x4DBF
        or 0x4E00 <= value <= 0x9FFF
        or 0xF900 <= value <= 0xFAFF
    )


def _has_cjk_context(text: str) -> bool:
    return any(
        0x2E80 <= ord(character) <= 0x9FFF
        or 0xF900 <= ord(character) <= 0xFAFF
        or 0xFF00 <= ord(character) <= 0xFFEF
        for character in text
    )


def compose_runtime_fragments(
    fragments: Iterable[str], rules: PunctuationRules
) -> str:
    """Join fragments while removing only CJK glue whitespace at each seam."""

    output = ""
    for fragment in fragments:
        if not isinstance(fragment, str):
            raise ValueError("runtime preview fragment must be a string")
        if rules.enabled and rules.remove_cjk_interword_spaces and output and fragment:
            left = len(output)
            while left and output[left - 1] in " \t":
                left -= 1
            right = 0
            while right < len(fragment) and fragment[right] in " \t":
                right += 1
            if (
                left
                and right < len(fragment)
                and _is_cjk_ideograph(output[left - 1])
                and _is_cjk_ideograph(fragment[right])
            ):
                output = output[:left]
                fragment = fragment[right:]
        output += fragment
    return output


def _match_rule(
    text: list[str], index: int, source: str, ignore_spaces_between: bool,
    inline_tags: set[int],
) -> int | None:
    cursor = index
    cross_tags = inline_tags and all(character in _CROSS_TAG_MARKS for character in source)
    for part, expected in enumerate(source):
        if part:
            while cursor < len(text) and (
                (cross_tags and cursor in inline_tags)
                or (ignore_spaces_between and len(text[cursor]) == 1
                    and text[cursor] in _PUNCTUATION_SPACES)
            ):
                cursor += 1
        if cursor == len(text) or text[cursor] != expected:
            return None
        cursor += 1
    return cursor


@lru_cache(maxsize=8)
def _rules_by_first_character(
    replacements: tuple[tuple[str, str], ...],
) -> dict[str, list[tuple[str, str]]]:
    buckets: dict[str, list[tuple[str, str]]] = {}
    for source, target in replacements:
        buckets.setdefault(source[0], []).append((source, target))
    return buckets


def _punctuation_tokens(text: str) -> tuple[list[str], set[int]]:
    characters: list[str] = []
    inline_tags: set[int] = set()
    previous = 0
    while (start := _TAG_START.search(text, previous)) is not None:
        tag = _TAG.match(text, start.start())
        if tag is None:
            return [text], set()
        characters.extend(text[previous : tag.start()])
        if tag[1] in _INLINE_TAGS:
            inline_tags.add(len(characters))
        characters.append(tag[0])
        previous = tag.end()
    characters.extend(text[previous:])
    return characters, inline_tags


def _punctuation_pass(text: str, rules: PunctuationRules) -> tuple[str, bool]:
    characters, inline_tags = _punctuation_tokens(text)
    output: list[str] = []
    index = 0
    changed = False
    buckets = _rules_by_first_character(rules.replacements)
    while index < len(characters):
        for source, target in buckets.get(characters[index], ()):
            end = _match_rule(characters, index, source, rules.ignore_spaces_between, inline_tags)
            if end is None:
                continue
            if inline_tags:
                remaining = iter(target)
                for cursor in range(index, end):
                    output.append(characters[cursor] if cursor in inline_tags else next(remaining, ""))
            else:
                output.append(target)
            index = end
            changed = True
            break
        else:
            output.append(characters[index])
            index += 1
    return "".join(output), changed


def apply_punctuation_rules(text: str, rules: PunctuationRules) -> str:
    """Apply one root-level rule-table invocation with native pass semantics."""

    if not rules.enabled or (rules.cjk_only and not _has_cjk_context(_TAG.sub("", text))):
        return text
    seen = {text}
    current = text
    for pass_index in range(rules.max_passes):
        repaired, changed = _punctuation_pass(current, rules)
        if not changed:
            return current
        if not rules.repeat_until_stable:
            return repaired
        if repaired in seen:
            raise ValueError("punctuation rules do not converge")
        seen.add(repaired)
        current = repaired
        if pass_index + 1 == rules.max_passes:
            raise ValueError("punctuation rules exceed max_passes")
    return current


def _residual_tokens(text: str) -> tuple[list[str], list[tuple[int, int]]]:
    tokens: list[str] = []
    spans: list[tuple[int, int]] = []
    index = 0
    while index < len(text):
        opener = text.find("⟦", index)
        closer = text.find("⟧", index)
        if opener < 0 and closer < 0:
            break
        if closer >= 0 and (opener < 0 or closer < opener):
            tokens.append("⟧")
            spans.append((closer, closer + 1))
            index = closer + 1
            continue
        assert opener >= 0
        closer = text.find("⟧", opener + 1)
        nested = text.find("⟦", opener + 1, closer if closer >= 0 else len(text))
        if nested >= 0:
            end = nested
        elif closer >= 0:
            end = closer + 1
        else:
            end = len(text)
        tokens.append(text[opener:end])
        spans.append((opener, end))
        index = end
    return tokens, spans


def diagnose_preview_text(text: str, rules: PunctuationRules) -> dict[str, list[str]]:
    """Return stable occurrence-ordered diagnostics for one rendered preview."""

    residual_token, token_spans = _residual_tokens(text)
    visible = list(text)
    for start, end in token_spans:
        visible[start:end] = " " * (end - start)
    residual_english = _ASCII_WORD.findall("".join(visible))
    abnormal_cjk_spacing = [match.group(1) for match in _CJK_SPACING.finditer(text)]

    duplicate_punctuation: list[str] = []
    characters, inline_tags = _punctuation_tokens(text)
    buckets = _rules_by_first_character(rules.replacements)
    index = 0
    while index < len(characters):
        for source, _ in buckets.get(characters[index], ()):
            end = _match_rule(characters, index, source, rules.ignore_spaces_between, inline_tags)
            if end is not None:
                duplicate_punctuation.append("".join(characters[index:end]))
                index = end
                break
        else:
            index += 1

    return {
        "residual_english": residual_english,
        "abnormal_cjk_spacing": abnormal_cjk_spacing,
        "duplicate_punctuation": duplicate_punctuation,
        "residual_token": residual_token,
    }


__all__ = [
    "PUNCTUATION_RULES_PATH",
    "PunctuationRules",
    "apply_punctuation_rules",
    "compose_runtime_fragments",
    "diagnose_preview_text",
    "load_punctuation_rules",
]
