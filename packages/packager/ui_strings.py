"""Compile translated native UI strings without changing the formatter ABI."""

import re
from collections.abc import Iterable, Mapping
from typing import Any

from packages.packager.core import effective_text_stage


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


def compile_ui_strings(
    rows: Iterable[Mapping[str, Any]],
    *,
    preview_templates: bool = False,
    spirit_rows: Iterable[Mapping[str, Any]] = (),
) -> tuple[dict, list[dict[str, str]]]:
    dictionary = {"schema": "sorcery-ui-strings/v1", "exact": {}, "format": {}}
    rejected = []
    for row in rows:
        key, original, translation, stage = (
            row["key"], row["original"], row["translation"], row["stage"]
        )
        if type(stage) is not int or stage < 0 or (stage == 0 and not preview_templates):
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
            dictionary["format"][original] = translation
        else:
            dictionary["exact"][original] = translation

    exact = dictionary["exact"]
    for row in spirit_rows:
        if not row["key"].endswith("_name"):
            continue
        original, translation, stage = row["original"], row["translation"], row["stage"]
        if type(stage) is not int or effective_text_stage(translation, stage) <= 0:
            continue
        text = translation.strip()
        if not original or not text or text == original.strip():
            continue
        if "\0" in original or "\0" in translation:
            continue
        exact.setdefault(original, translation)
        exact.setdefault(original.upper(), translation)
    return dictionary, rejected
