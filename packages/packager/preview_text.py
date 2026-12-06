"""Runtime-equivalent boundary cleanup and deterministic preview diagnostics."""

from __future__ import annotations

from dataclasses import dataclass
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
_MAX_RULE_BYTES = 4096
_MAX_REPLACEMENTS = 96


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
    """Load the explicit developer INI with the native parser's strict schema."""

    selected = PUNCTUATION_RULES_PATH if path is None else Path(path)
    try:
        if not selected.is_file() or selected.is_symlink():
            raise _invalid(selected)
        raw = selected.read_bytes()
        if not raw or len(raw) > 65536:
            raise _invalid(selected)
        text = raw.decode("utf-8-sig")
        if "\0" in text:
            raise _invalid(selected)
        unified = any(line.strip() in ('[punctuation]', '[punctuation_replace]')
                      for line in text.splitlines())
        if not unified and len(raw) > _MAX_RULE_BYTES:
            raise _invalid(selected)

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
            names = ({'[punctuation]': 'settings', '[punctuation_replace]': 'replace'}
                     if unified else {'[settings]': 'settings', '[replace]': 'replace'})
            if content in names:
                candidate = names[content]
                if candidate in sections:
                    raise _invalid(selected)
                sections.add(candidate)
                section = candidate
                continue
            if unified and content.startswith('[') and content.endswith(']'):
                section = None
                continue
            if unified and section is None:
                continue
            if section is None or content.startswith("[") or content.endswith("]"):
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
                or len(replacements) == _MAX_REPLACEMENTS
            ):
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
    text: str, index: int, source: str, ignore_spaces_between: bool
) -> int | None:
    cursor = index
    for part, expected in enumerate(source):
        if ignore_spaces_between and part:
            while cursor < len(text) and text[cursor] in " \t":
                cursor += 1
        if cursor == len(text) or text[cursor] != expected:
            return None
        cursor += 1
    return cursor


def _punctuation_pass(text: str, rules: PunctuationRules) -> tuple[str, bool]:
    output: list[str] = []
    index = 0
    changed = False
    while index < len(text):
        for source, target in rules.replacements:
            end = _match_rule(text, index, source, rules.ignore_spaces_between)
            if end is None:
                continue
            output.append(target)
            index = end
            changed = True
            break
        else:
            output.append(text[index])
            index += 1
    return "".join(output), changed


def apply_punctuation_rules(text: str, rules: PunctuationRules) -> str:
    """Apply one root-level rule-table invocation with native pass semantics."""

    if not rules.enabled or (rules.cjk_only and not _has_cjk_context(text)):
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
    index = 0
    while index < len(text):
        for source, unused_target in rules.replacements:
            end = _match_rule(text, index, source, rules.ignore_spaces_between)
            if end is not None:
                duplicate_punctuation.append(text[index:end])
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
