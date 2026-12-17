"""Extract untranslated UI rows from the unpacked game resources."""

from __future__ import annotations

import json
import re
import struct
from collections.abc import Iterator
from html.parser import HTMLParser
from pathlib import Path
from typing import Any

from compiler.packager.primitives import canonical_pointer


_DICE_OPPONENTS = ("beggarGirl", "creature", "flanker", "innkeeper", "oldMan", "redEye", "sailor")
_EXTRAS = {
    "Sorcery1/map.csv.json": "s1_stub/map.json",
    "Sorcery2/map.csv.json": "s2_stub/map.json",
    "common/dice_help.csv.json": "common/diceHelpText.json",
    "common/dice_monk.csv.json": "common/monk.json",
    **{f"Sorcery2/DiceOpponents/{name}.csv.json": f"s2_stub/{name}.json" for name in _DICE_OPPONENTS},
    "Sorcery2/savesummary.csv.json": "s2_stub/savesummary.json",
    "Sorcery2/time_rewind.csv.json": "s2_stub/timeRewind.json",
}


class _CreditBlocks(HTMLParser):
    def __init__(self, text: str) -> None:
        super().__init__(convert_charrefs=False)
        self.text = text
        self.line_offsets = [0, *(match.end() for match in re.finditer("\n", text))]
        self.open_block: tuple[str, int] | None = None
        self.blocks: list[str] = []

    def _offset(self) -> int:
        line, column = self.getpos()
        return self.line_offsets[line - 1] + column

    def handle_starttag(self, tag, attrs) -> None:
        if tag in ("h2", "h3", "p"):
            self.open_block = tag, self._offset() + len(self.get_starttag_text())

    def handle_startendtag(self, tag, attrs) -> None:
        pass

    def handle_endtag(self, tag) -> None:
        if self.open_block is not None and self.open_block[0] == tag:
            _, start = self.open_block
            value = self.text[start:self._offset()]
            if value.strip():
                self.blocks.append(value)
            self.open_block = None


def _pointer_fields(
    source_name: str, source: dict[str, Any]
) -> Iterator[tuple[tuple[str | int, ...], Any]]:
    if source_name.endswith("/map.json"):
        for location_id, location in source["locations"].items():
            yield ("locations", location_id, "descriptiveName"), location.get("descriptiveName")
    elif source_name == "common/diceHelpText.json":
        for field in ("title", "body"):
            yield (field,), source.get(field)
    elif source_name == "s2_stub/savesummary.json":
        for group, fields in (
            ("inventory-summary", ("label", "plural")),
            ("event-summary", ("event",)),
        ):
            for index, entry in enumerate(source.get(group, ())):
                for field in fields:
                    yield (group, index, field), entry.get(field)
    elif source_name == "s2_stub/timeRewind.json":
        for index, entry in enumerate(source.get("mapLocationsToRewindTo", ())):
            yield ("mapLocationsToRewindTo", index, "label"), entry.get("label")
    else:
        yield ("name",), source.get("name")
        for index, word in enumerate(source.get("thinkingWords", ())):
            yield ("thinkingWords", index), word


def _inventory_fields(
    source: dict[str, Any], part: int,
) -> Iterator[tuple[str, Any, str]]:
    categories = source["categories"]
    entries = categories.items() if isinstance(categories, dict) else enumerate(categories)
    for category_key, category in entries:
        prefix = ("categories", category_key)
        yield f"_category_{category_key}", category.get("name"), canonical_pointer((*prefix, "name"))
        for index, item in enumerate(category.get("items", ())):
            name = item.get("name")
            button = item.get("usebutton")
            item_path = (*prefix, "items", index)
            if isinstance(name, str) and isinstance(button, dict):
                pointer = canonical_pointer((*item_path, "usebutton", "label"))
                yield f"{name}_useLabel", button.get("label"), pointer
            # The order rule already has translation rows. Append the learned order.
            if name == "Spellbook" or (
                part == 2 and name == "The Order of the Lines" and item.get("variable") == "know_exact_order"
            ):
                yield name, name, canonical_pointer((*item_path, "name"))
                if isinstance(button, dict):
                    pointer = canonical_pointer((*item_path, "usebutton", "resultText"))
                    yield f"{name}_resultText", button.get("resultText"), pointer


def _write_rows(path: Path, rows: list[dict[str, Any]]) -> int:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(rows, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return len(rows)


def extract_fight_names(source_root: Path, output_dir: Path) -> dict[str, int]:
    """Write per-scene append rows and their per-volume summaries."""
    counts: dict[str, int] = {}
    for part in (1, 2):
        volume = f"Sorcery{part}"
        all_rows: list[dict[str, Any]] = []
        for path in sorted((source_root / f"s{part}" / "FightScenes").iterdir()):
            if path.suffix != ".json" or not path.is_file():
                continue
            source = json.loads(path.read_bytes())
            if not isinstance(source, dict) or not isinstance(source.get("name"), str):
                continue
            source_name = path.relative_to(source_root).as_posix()
            gender = json.dumps(source.get("gender"), ensure_ascii=False)
            proper = json.dumps(source.get("proper"), ensure_ascii=False)
            rows = []
            for field in ("name", "possessive"):
                original = source.get(field)
                if isinstance(original, str) and original.strip():
                    rows.append({
                        "key": f"{volume}.{path.stem}.{field}",
                        "original": original, "translation": "", "stage": 0,
                        "context": f"{source_name} /{field} gender={gender} proper={proper}",
                    })
            relative = f"{volume}/FightScenes/{path.stem}_names_append.csv.json"
            counts[relative] = _write_rows(output_dir / relative, rows)
            all_rows.extend(rows)
        relative = f"{volume}/fight_names_append.csv.json"
        counts[relative] = _write_rows(output_dir / relative, all_rows)
    return counts


def extract_extras(source_root: Path, output_dir: Path) -> dict[str, int]:
    """Write the ParaTranz files and return row counts by relative path."""
    counts: dict[str, int] = {}

    def write(
        relative: str, source_name: str, fields: Iterator[tuple[str, Any, str]]
    ) -> None:
        rows: dict[tuple[str, str], dict[str, Any]] = {}
        for key, original, address in fields:
            if not isinstance(original, str) or not original.strip():
                continue
            context = f"{source_name} {address}"
            identity = key, original
            if identity in rows:
                rows[identity]["context"] += "\n" + context
            else:
                rows[identity] = {
                    "key": key, "original": original, "translation": "", "stage": 0, "context": context,
                }
        counts[relative] = _write_rows(output_dir / relative, list(rows.values()))

    for route, source_name in _EXTRAS.items():
        path = source_root / source_name
        if path.name == "map.json" and not path.exists():
            continue
        source = json.loads(path.read_bytes())
        fields = ((pointer, value, pointer)
                  for tokens, value in _pointer_fields(source_name, source)
                  for pointer in (canonical_pointer(tokens),))
        write(route, source_name, fields)

    for part in (1, 2):
        source_name = f"s{part}/credits.html"
        text = (source_root / source_name).read_bytes().decode("utf-8")
        parser = _CreditBlocks(text)
        parser.feed(text)
        parser.close()
        write(f"Sorcery{part}/credits.csv.json", source_name,
              ((key, value, key) for index, value in enumerate(parser.blocks) for key in (f"block.{index:03d}",)))

    spellbook = json.loads((source_root / "common/spellBook.json").read_bytes())
    write("common/spellbook_summaries_append.csv.json", "common/spellBook.json", (
        (f"{page['name']}_summary", page["summary"], f"/pages/{index}/summary")
        for index, page in enumerate(spellbook["pages"])
        if isinstance(page.get("name"), str) and "summary" in page
    ))
    for part in (1, 2):
        source_name = f"s{part}_stub/inventory.json"
        source = json.loads((source_root / source_name).read_bytes())
        write(f"Sorcery{part}/inventory_s{part}_extras_append.csv.json", source_name, _inventory_fields(source, part))

    return counts


def list_ui_textures(source_root: Path) -> list[dict]:
    markers = ("button", "title", "label", "logo", "icon", "instruction", "menu", "flag",
               "banner", "settings", "direction", "restart", "inkle-presents", "designeddeveloped")
    records = []
    for archive in ("common", "s1", "s2"):
        directory = source_root / archive
        for texture in sorted(directory.iterdir(), key=lambda path: path.name):
            if texture.suffix.lower() != ".ktx" or not any(word in texture.stem.lower() for word in markers):
                continue
            record = {"texture": texture.relative_to(source_root).as_posix()}
            metadata = texture.with_suffix(".img")
            if metadata.is_file():
                with metadata.open("rb") as stream:
                    header = stream.read(20)
                if len(header) == 20:
                    _, width, height, pixels_w, pixels_h = struct.unpack("<5I", header)
                    record.update(img=metadata.relative_to(source_root).as_posix(),
                                  logical_width=width, logical_height=height,
                                  pixel_width=pixels_w, pixel_height=pixels_h)
            records.append(record)
    return records
