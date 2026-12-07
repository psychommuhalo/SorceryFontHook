"""Build a deterministic BMP character file from localization translations."""

from __future__ import annotations

import argparse
import json
import re
from pathlib import Path


_IGNORED = {"\t", "\n", "\r"}
_TEMPLATE_TOKEN = re.compile(r"⟦[^⟦⟧]*⟧")
_TEMPLATE_SUFFIXES = (".__template__", ".__body_template__", ".__postpositive_template__")


def _translation_strings(value):
    if isinstance(value, dict):
        translation = value.get("translation")
        if isinstance(translation, str):
            key = value.get("key")
            yield (
                _TEMPLATE_TOKEN.sub("", translation)
                if isinstance(key, str)
                and key.endswith(_TEMPLATE_SUFFIXES)
                else translation
            )
        for child in value.values():
            yield from _translation_strings(child)
    elif isinstance(value, list):
        for child in value:
            yield from _translation_strings(child)


def _validate_character(character: str, source: Path) -> None:
    codepoint = ord(character)
    if codepoint > 0xFFFF:
        raise ValueError(f"{source}: U+{codepoint:X} is outside the BMP")
    if 0xD800 <= codepoint <= 0xDFFF:
        raise ValueError(f"{source}: U+{codepoint:04X} is a surrogate")
    if codepoint == 0 or codepoint < 0x20 or 0x7F <= codepoint <= 0x9F:
        raise ValueError(f"{source}: U+{codepoint:04X} is a control character")


def collect_row_characters(rows) -> set[str]:
    characters = set()
    for row in rows:
        text = row.translation
        if row.key.endswith(_TEMPLATE_SUFFIXES):
            text = _TEMPLATE_TOKEN.sub("", text)
        for character in set(text) - _IGNORED - characters:
            _validate_character(character, row.relative_path)
            characters.add(character)
    if not characters:
        raise ValueError("localization translations contain no effective characters")
    return characters


def collect_translation_characters(localization_root: Path) -> str:
    root = Path(localization_root)
    if not root.is_dir():
        raise ValueError(f"localization root is not a directory: {root}")
    paths = sorted(
        root.rglob("*.json"),
        key=lambda path: path.relative_to(root).as_posix(),
    )
    if not paths:
        raise ValueError(f"no JSON localization files found in {root}")
    characters: list[str] = []
    seen: set[str] = set()
    for path in paths:
        data = json.loads(path.read_text(encoding="utf-8", errors="strict"))
        for translation in _translation_strings(data):
            for character in translation:
                if character in _IGNORED or character in seen:
                    continue
                _validate_character(character, path)
                seen.add(character)
                characters.append(character)
    if not characters:
        raise ValueError("localization translations contain no effective characters")
    return "".join(characters)


def write_charset(localization_root: Path, output_path: Path) -> int:
    characters = collect_translation_characters(localization_root)
    output = Path(output_path)
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("w", encoding="utf-8", newline="\n") as stream:
        stream.write(characters)
        stream.write("\n")
    return len(characters)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Collect BMP characters from JSON translation fields"
    )
    parser.add_argument("--localization-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()
    try:
        count = write_charset(options.localization_root, options.output)
    except (OSError, UnicodeError, ValueError, json.JSONDecodeError) as error:
        parser.error(str(error))
    print(f"wrote {count} characters to {options.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
