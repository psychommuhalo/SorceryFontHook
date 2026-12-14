"""Extract untranslated UI rows from the unpacked game resources."""

from __future__ import annotations

import json
import struct
from collections.abc import Iterator
from pathlib import Path
from typing import Any

from packages.packager.core import (
    _EXTRA_JSON_DOCUMENTS,
    _document_for,
    _read_json,
    _read_source_document,
    canonical_pointer,
)


def _pointer_fields(
    document_id: str, source: dict[str, Any]
) -> Iterator[tuple[tuple[str | int, ...], Any]]:
    if document_id in ("s1-map", "s2-map"):
        for location_id, location in source["locations"].items():
            yield ("locations", location_id, "descriptiveName"), location.get("descriptiveName")
    elif document_id == "common-dice-help":
        for field in ("title", "body"):
            yield (field,), source.get(field)
    elif document_id == "s2-savesummary":
        for group, fields in (
            ("inventory-summary", ("label", "plural")),
            ("event-summary", ("event",)),
        ):
            for index, entry in enumerate(source.get(group, ())):
                for field in fields:
                    yield (group, index, field), entry.get(field)
    elif document_id == "s2-time-rewind":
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
            source = _read_json(path)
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

    for route, spec in _EXTRA_JSON_DOCUMENTS.items():
        if spec.id in ("s1-map", "s2-map") and not (source_root / spec.source_tree / spec.relative_path).exists():
            continue
        _, source = _read_source_document(source_root, spec)
        fields = ((pointer, value, pointer)
                  for path, value in _pointer_fields(spec.id, source)
                  for pointer in (canonical_pointer(path),))
        write(route, f"{spec.source_tree}/{spec.relative_path}", fields)

    for part in (1, 2):
        route = f"Sorcery{part}/credits.csv.json"
        spec = _document_for(route)
        _, source = _read_source_document(source_root, spec)
        write(route, f"{spec.source_tree}/{spec.relative_path}",
              ((key, value, key) for key, value in source.items()))

    _, spellbook = _read_source_document(source_root, _document_for("common/spellbook.csv.json"))
    write("common/spellbook_summaries_append.csv.json", "common/spellBook.json", (
        (f"{page['name']}_summary", page["summary"], f"/pages/{index}/summary")
        for index, page in enumerate(spellbook["pages"])
        if isinstance(page.get("name"), str) and "summary" in page
    ))
    for part in (1, 2):
        route = f"Sorcery{part}/inventory_s{part}.csv.json"
        spec = _document_for(route)
        _, source = _read_source_document(source_root, spec)
        write(route.replace(".csv.json", "_extras_append.csv.json"),
              f"{spec.source_tree}/{spec.relative_path}", _inventory_fields(source, part))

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
