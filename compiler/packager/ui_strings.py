"""Compile translated native UI strings without changing the formatter ABI."""

import re
from collections.abc import Iterable, Mapping
from typing import Any


_FORMAT_SPEC = re.compile(
    r"%(?:([1-9][0-9]*)\$)?([-+ #0']*)([0-9]*)(\.[0-9]*)?"
    r"(hh|ll|[hlz])?([@diuoxXfFeEgGaAcsp])"
)


def has_format_arguments(text: str) -> bool:
    for percent in re.finditer(r"%%|%", text):
        if percent[0] == "%%":
            continue
        spec = _FORMAT_SPEC.match(text, percent.start())
        if spec and (spec[6] not in "@csp" or not spec[2].strip("-")):
            return True
    return False


def _format_arguments(text: str) -> list[tuple[str | None, str]]:
    arguments = []
    for percent in re.finditer(r"%%|%", text):
        if percent[0] == "%%":
            continue
        match = _FORMAT_SPEC.match(text, percent.start())
        if not match:
            raise ValueError("invalid or unsupported format specifier")
        position, flags, _, _, length, conversion = match.groups()
        if conversion in "@csp" and flags.strip("-"):
            raise ValueError("invalid flags on a non-numeric format argument")
        if length and conversion not in "diuoxX":
            if length != "l" or conversion not in "fFeEgGaAcs":
                raise ValueError("invalid length modifier")
        arguments.append((position, (length or "") + conversion))

    positions = {position for position, _ in arguments}
    if positions and positions != {None}:
        expected = {str(index) for index in range(1, len(positions) + 1)}
        if positions != expected:
            raise ValueError("invalid positional format argument indices")
        types_by_position = dict(arguments)
        if any(types_by_position[position] != kind for position, kind in arguments):
            raise ValueError("conflicting types for a positional format argument")
    return arguments


PRONOUN_PREFIX = "combat.pronoun."
_TSV_ESCAPE = str.maketrans({"\\": "\\\\", "\t": "\\t", "\n": "\\n", "\r": "\\r"})


def combat_pronouns_tsv(rows: Iterable[Mapping[str, Any]]) -> bytes:
    lines = ["gender\tword\ttranslation\n"]
    for row in rows:
        key = row["key"]
        if not key.startswith(PRONOUN_PREFIX) or row["stage"] <= 0:
            continue
        gender, _, word = key[len(PRONOUN_PREFIX):].partition(".")
        translation = row["translation"].strip()
        if not translation:
            continue
        if (gender not in {"neuter", "male", "female", "plural"}
                or word not in {"he", "his", "he's", "him", "himself"}
                or any(c in translation for c in "\t\r\n\0")):
            raise ValueError(f"Invalid combat pronoun: {key}")
        lines.append(f"{gender}\t{word}\t{translation}\n")
    return "".join(lines).encode()


def compile_ui_strings(
    rows: Iterable[Mapping[str, Any]],
    *,
    spirit_rows: Iterable[Mapping[str, Any]] = (),
) -> tuple[bytes, list[dict[str, str]]]:
    exact, formats = {}, {}
    rejected = []
    for row in rows:
        key, original, translation = row["key"], row["original"], row["translation"]
        if row["stage"] <= 0 or key.startswith(PRONOUN_PREFIX):
            continue
        text = translation.strip()
        if not text or text == original.strip():
            continue
        if not original or "\0" in original or "\0" in translation:
            rejected.append({"key": key, "reason": "empty original or embedded NUL"})
            continue
        if key.startswith("ui.fmt.") or has_format_arguments(original):
            try:
                arguments = _format_arguments(original)
                if not arguments or arguments != _format_arguments(translation):
                    raise ValueError("format argument types or positions differ from original")
            except ValueError as exc:
                rejected.append({"key": key, "reason": str(exc)})
                continue
            formats[original] = translation
        else:
            exact[original] = translation

    for row in spirit_rows:
        if not row["key"].endswith("_name") or row["stage"] <= 0:
            continue
        original, translation = row["original"], row["translation"]
        text = translation.strip()
        if not original or not text or text == original.strip() or "\0" in original or "\0" in translation:
            continue
        exact.setdefault(original, translation)
        exact.setdefault(original.upper(), translation)

    lines = (f"{kind}\t{key.translate(_TSV_ESCAPE)}\t{value.translate(_TSV_ESCAPE)}\n"
             for kind, table in (("exact", exact), ("format", formats))
             for key, value in table.items())
    return "".join(lines).encode(), rejected
