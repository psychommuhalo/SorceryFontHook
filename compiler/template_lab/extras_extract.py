"""Extract untranslated UI rows from the unpacked game resources."""

from __future__ import annotations

import json
import re
import struct
import zlib
from collections.abc import Iterator
from html.parser import HTMLParser
from pathlib import Path
from typing import Any

from compiler.packager.apply import read_obb_index
from compiler.packager.primitives import canonical_pointer
from compiler.packager.template_core import TOKEN


_STUB_ROUTES = {
    "map.json": "map.csv.json",
    "savesummary.json": "savesummary.csv.json",
    "timeRewind.json": "time_rewind.csv.json",
}


def _obb_members(path: Path, suffixes: tuple[str, ...]) -> tuple[int, dict[str, bytes]]:
    entries = read_obb_index(path)
    files = {}
    with path.open("rb") as stream:
        for entry in entries:
            if not entry.name.endswith(suffixes):
                continue
            stream.seek(entry.data_offset)
            data = stream.read(entry.packed_size)
            try:
                if entry.compressed:
                    data = zlib.decompress(data)
            except zlib.error as error:
                raise ValueError(f"{path}:{entry.name}: {error}") from error
            if len(data) != entry.original_size:
                raise ValueError(f"{path}:{entry.name}: OBB size mismatch")
            files[entry.name] = data
    return len(entries), files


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


def _map_fields(source, prefix=()):
    for location_id, location in source.get("locations", {}).items():
        for field in ("descriptiveName", "ancientDescriptiveName"):
            yield (*prefix, "locations", location_id, field), location.get(field)
    for name, submap in source.get("submaps", {}).items():
        yield from _map_fields(submap, (*prefix, "submaps", name))


def _is_dice(source: Any) -> bool:
    return (isinstance(source, dict) and isinstance(source.get("name"), str)
            and (isinstance(source.get("thinkingWords"), list) or source.keys() == {"name"}))


def _pointer_fields(filename: str, source: dict[str, Any]) -> Iterator[tuple[tuple[str | int, ...], Any]]:
    if filename == "map.json":
        yield from _map_fields(source)
    elif filename == "diceHelpText.json":
        for field in ("title", "body"):
            yield (field,), source.get(field)
    elif filename == "savesummary.json":
        for group, fields in (
            ("inventory-summary", ("label", "plural")),
            ("event-summary", ("event", "counterEvent")),
        ):
            for index, entry in enumerate(source.get(group, ())):
                for field in fields:
                    yield (group, index, field), entry.get(field)
    elif filename == "timeRewind.json":
        for index, entry in enumerate(source.get("mapLocationsToRewindTo", ())):
            yield ("mapLocationsToRewindTo", index, "label"), entry.get("label")
    elif filename == "monk.json" or _is_dice(source):
        yield ("name",), source.get("name")
        for index, word in enumerate(source.get("thinkingWords", ())):
            yield ("thinkingWords", index), word


def _inventory_fields(source: dict[str, Any]):
    categories = source["categories"]
    entries = categories.items() if isinstance(categories, dict) else enumerate(categories)
    for category_key, category in entries:
        prefix = ("categories", category_key)
        yield f"_category_{category_key}", category.get("name"), (*prefix, "name")
        for index, item in enumerate(category.get("items", ())):
            name = item.get("name")
            item_path = (*prefix, "items", index)
            if not isinstance(name, str):
                continue
            yield name, name, (*item_path, "name")
            yield f"{name}_plural", item.get("plural"), (*item_path, "plural")
            button = item.get("usebutton")
            if isinstance(button, dict):
                yield f"{name}_useLabel", button.get("label"), (*item_path, "usebutton", "label")
                yield f"{name}_resultText", button.get("resultText"), (*item_path, "usebutton", "resultText")


def _missing_inventory_fields(inventory, known):
    from compiler.packager.locale_compiler import _catalog

    # Legacy names resolve to the first item. Later copies need their own pointer.
    catalog = _catalog(inventory) if isinstance(inventory["categories"], dict) else {}
    for key, value, tokens in _inventory_fields(inventory):
        address = canonical_pointer(tokens)
        if catalog.get(key) != list(tokens):
            key = address
        if (key, value) not in known and (address, value) not in known:
            yield key, value, address


def _write_rows(path: Path, rows: list[dict[str, Any]]) -> int:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(rows, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return len(rows)


def extract_fight_names(source_root: Path, output_dir: Path, *, obb_dir: Path | None = None) -> dict[str, int]:
    """Write per-scene append rows and their per-volume summaries."""
    counts: dict[str, int] = {}
    for part in (1, 2):
        volume = f"Sorcery{part}"
        all_rows: list[dict[str, Any]] = []
        if obb_dir is None:
            directory = source_root / f"s{part}" / "FightScenes"
            files = {f"FightScenes/{p.name}": p.read_bytes() for p in directory.iterdir()
                     if p.is_file() and p.suffix == ".json"}
        else:
            _, files = _obb_members(obb_dir / f"s{part}.obb", (".json",))
        for name in sorted(files):
            path = Path(name)
            if path.parent != Path("FightScenes"):
                continue
            source = json.loads(files[name])
            if not isinstance(source, dict) or not isinstance(source.get("name"), str):
                continue
            source_name = f"s{part}/{name}"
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


def extract_extras(
    source_root: Path, output_dir: Path, *, volumes=(1, 2, 3, 4), obb_dir: Path | None = None,
) -> dict[str, int]:
    """Write the ParaTranz files and return row counts by relative path."""
    counts: dict[str, int] = {}

    def write(
        relative: str, source_name: str, fields: Iterator[tuple[str, Any, str]], *,
        label: str | None = None, markers: dict[str, int] | None = None,
    ) -> None:
        rows: dict[tuple[str, str], dict[str, Any]] = {}
        for key, original, address in fields:
            if not isinstance(original, str) or not original.strip():
                continue
            context = f"{label} / {address.rsplit('/', 1)[-1]}" if label else f"{source_name} {address}"
            if markers and address in markers:
                context = f"{relative.split('/')[0]} lighthouse {markers[address]}"
            if label:
                context = context.encode()[:40].decode(errors="ignore")
            identity = key, original
            if identity in rows:
                rows[identity]["context"] += "\n" + context
            else:
                rows[identity] = {
                    "key": key, "original": original, "translation": "", "stage": 0, "context": context,
                }
        counts[relative] = _write_rows(output_dir / relative, list(rows.values()))

    def pointers(fields):
        return ((address, value, address) for tokens, value in fields for address in (canonical_pointer(tokens),))

    common_names = ("diceHelpText.json", "monk.json", "spellBook.json")
    if obb_dir and (obb_dir / "common.obb").is_file():
        _, common = _obb_members(obb_dir / "common.obb", common_names)
    else:
        common = {name: path.read_bytes() for name in common_names
                  if (path := source_root / "common" / name).is_file()}
    for filename, route in (("diceHelpText.json", "dice_help"), ("monk.json", "dice_monk")):
        if filename in common:
            write(f"common/{route}.csv.json", f"common/{filename}",
                  pointers(_pointer_fields(filename, json.loads(common[filename]))))

    if "spellBook.json" in common:
        spellbook = json.loads(common["spellBook.json"])
        write("common/spellbook_summaries_append.csv.json", "common/spellBook.json", (
            (f"{page['name']}_summary", page["summary"], f"/pages/{index}/summary")
            for index, page in enumerate(spellbook["pages"])
            if isinstance(page.get("name"), str) and "summary" in page
        ))

    for part in volumes:
        stub = f"s{part}_stub"
        volume = f"Sorcery{part}"
        if obb_dir is None:
            files = {path.name: path.read_bytes() for path in sorted((source_root / stub).glob("*.json"))}
        else:
            _, files = _obb_members(obb_dir / f"{stub}.obb", (".json",))
        if not files and part > 2 and volumes == (1, 2, 3, 4):
            continue  # Existing source trees can contain just the first two volumes.
        if not files:
            raise ValueError(f"Missing extras sources for {volume}: {obb_dir or source_root}")
        documents = {name: json.loads(data) for name, data in files.items() if "/" not in name}
        lighthouse_locations = {entry["location"]: entry["index"] for entry in documents.get("lighthouses.json", ())}
        for filename, source in sorted(documents.items()):
            if filename in _STUB_ROUTES:
                route = _STUB_ROUTES[filename]
            elif _is_dice(source):
                route = f"DiceOpponents/{Path(filename).stem}.csv.json"
            else:
                continue
            # Lighthouse locations are references to labels in the map, so emit each label once.
            markers = {canonical_pointer(("locations", location, field)): index
                       for location, index in lighthouse_locations.items()
                       for field in ("descriptiveName", "ancientDescriptiveName")} if filename == "map.json" else None
            label = f"{volume} {Path(filename).stem}" if filename in _STUB_ROUTES else f"{volume} dice {Path(filename).stem}"
            write(f"{volume}/{route}", f"{stub}/{filename}", pointers(_pointer_fields(filename, source)),
                  label=label if part > 2 else None, markers=markers)

        if inventory := documents.get("inventory.json"):
            filename = f"inventory_s{part}"
            if part <= 2:
                # Append fields absent from the established catalog, including physical variants.
                from compiler.packager.locale_compiler import _rows

                root = Path(__file__).resolve().parents[2] / "utf8" / "模版句"
                known = {(row["key"], row["original"]) for row in _rows(root, f"{volume}/{filename}.csv.json")}
                fields = _missing_inventory_fields(inventory, known)
                filename += "_extras_append"
            else:
                fields = pointers((tokens, value) for _, value, tokens in _inventory_fields(inventory))
            write(f"{volume}/{filename}.csv.json", f"{stub}/inventory.json", fields,
                  label=f"{volume} inventory" if part > 2 else None)

        source_name = f"s{part}/credits.html"
        path = source_root / source_name
        if path.is_file():
            parser = _CreditBlocks(path.read_bytes().decode("utf-8"))
            parser.feed(parser.text)
            parser.close()
            write(f"{volume}/credits.csv.json", source_name,
                  ((key, value, key) for index, value in enumerate(parser.blocks) for key in (f"block.{index:03d}",)),
                  label=f"{volume} credits" if part > 2 else None)

    return counts


def _has_words(value):
    return any(char.isalpha() for char in re.sub(r"<[^>]*>", "", TOKEN.sub("", value)))


def _string_leaves(value, path=()):
    if isinstance(value, dict):
        children = value.items()
    elif isinstance(value, list):
        children = enumerate(value)
    else:
        if isinstance(value, str) and _has_words(value):
            yield path, value
        return
    for key, child in children:
        yield from _string_leaves(child, (*path, key))


_STORY_TEXT = {"content", "option", "text", "then", "otherwise", "default", "cycle", "random", "sequence"}
_STORY_DATA = {"action", "buildingBlock", "condition", "divert", "doFuncs", "func", "get", "linkPath",
               "params", "return", "set", "tag", "variables"}
_FIGHT_TEXT = {"name", "possessive", "situationContent", "damageCaused", "monstersPlan",
               "weakeningText", "failingText", "endText"}


def _story_visible(path, text, dice):
    if path[0] not in {"stitches", "buildingBlocks"}:
        return False
    # The element after a knot table is its user-defined name, not an AST field.
    fields = [token for index, token in enumerate(path[2:], 2)
              if isinstance(token, str) and path[index - 1] != "stitches"]
    if fields[-2:] == ["userInfo", "message"]:
        return True  # Tweet/share text is passed to the player-facing share flow.
    if fields and (fields[-1] == "default" and text in {"true", "false"}
                   or fields[-1] == "option" and path[1] in dice):
        return False
    return not fields or fields[-1] in _STORY_TEXT and _STORY_DATA.isdisjoint(fields)


def _audit_candidates(name, adapter, doc, dice):
    if adapter == "html":
        return doc
    if adapter == "story":
        return {canonical_pointer(path): text for path, text in _string_leaves(doc) if _story_visible(path, text, dice)}
    if adapter == "fight":
        return {canonical_pointer(path): text for path, text in _string_leaves(doc)
                if path[0] in _FIGHT_TEXT and (len(path) == 1 or _STORY_DATA.isdisjoint(path[1:]))}
    fields = ((path, value) for _, value, path in _inventory_fields(doc)) if name == "inventory.json" else _pointer_fields(name, doc)
    return {canonical_pointer(path): value for path, value in fields if isinstance(value, str) and value.strip()}


def _audit_source_path(doc, adapter, row, lookup):
    from compiler.packager.locale_compiler import _path
    from compiler.packager.template_core import at, plan_template, template_key

    if key := template_key(row["key"]):
        plan = plan_template(doc, row, key, adapter)
        if plan is None:
            raise ValueError("模板窗口原文不符")
        return (f"{canonical_pointer(plan.path)}@{plan.start}:{plan.end}",
                tuple(canonical_pointer((*plan.path, index)) for index in range(plan.start, plan.end)
                      if isinstance(plan.target[index], str)))
    path = _path(doc, adapter, row["key"], lookup)
    if at(doc, path) != row["original"]:
        raise ValueError(f"{canonical_pointer(path)} 原文不符")
    address = canonical_pointer(path)
    return address, (address,)


def audit_s12_coverage(repo_root: Path, obb_dir: Path, translations_root: Path, output: Path) -> dict[str, int]:
    """Compare the four S1/S2 archives against the current authoritative routes by physical address."""
    from compiler.packager.locale_compiler import _catalog, _dice_knots, _documents, _rows, _story

    routes = {(folder, name): (adapter, paths) for adapter, folder, name, paths in _documents(repo_root)}
    archives = ("s1_stub", "s1", "s2_stub", "s2")
    totals = []
    unregistered_stories = []
    missing = []
    untranslated = []
    suspicious = []
    translated = 0
    candidates = 0
    for archive in archives:
        file = obb_dir / f"{archive}.obb"
        count, members = _obb_members(file, (".json", ".html", ".inkcontent"))
        totals.append((file.name, count, len(members)))
        for name, data in sorted(members.items()):
            member = f"{archive}.obb/{name}"
            if name.endswith(".inkcontent"):
                continue  # Expanded through the corresponding indexed story.
            adapter, paths = routes.get((archive, name), ("json", ()))
            if adapter == "html":
                parser = _CreditBlocks(data.decode("utf-8"))
                parser.feed(parser.text)
                parser.close()
                doc = {f"block.{index:03d}": text for index, text in enumerate(parser.blocks)}
            else:
                doc = json.loads(data)
                if not paths and isinstance(doc, dict) and "stitches" in doc:
                    unregistered_stories.append(member)
                    continue
                if adapter == "story":
                    _story(doc, members[name.removesuffix(".json") + ".inkcontent"])

            dice = _dice_knots(doc["stitches"]) if adapter == "story" else set()
            expected = _audit_candidates(name, adapter, doc, dice)
            candidates += len(expected)
            covered = set()
            active = set()
            lookup = list(doc["stitches"]) if adapter == "story" else _catalog(doc) if paths and adapter != "html" else None
            for route in paths:
                for row in _rows(translations_root, route):
                    key = row["key"]
                    try:
                        if adapter == "html":
                            if doc[key] != row["original"]:
                                raise ValueError("HTML 原文不符")
                            address, leaves = key, (key,)
                        else:
                            address, leaves = _audit_source_path(doc, adapter, row, lookup)
                    except (KeyError, IndexError, ValueError, TypeError, StopIteration) as error:
                        suspicious.append((member, key, row["original"], f"{route} · {error}"))
                        continue
                    if not leaves:
                        continue  # A placeholder-only container has no literal span to count.
                    prefix = address.split("/")
                    is_dice_option = (len(prefix) > 2 and prefix[1] == "stitches" and prefix[2] in dice
                                      and address.endswith("/option"))
                    if is_dice_option:
                        suspicious.append((member, address, row["original"], f"{route} · 骰子内部选项，编译器跳过"))
                    elif not any(leaf in expected for leaf in leaves) and _has_words(row["original"]):
                        suspicious.append((member, address, row["original"], f"{route} · 未识别为可见字段"))
                    covered.update(leaves)
                    template = "@" in address
                    if not is_dice_option and row["stage"] >= int(template or adapter == "html") and row["translation"].strip():
                        active.update(leaves)

            for address, text in expected.items():
                if address in active:
                    translated += 1
                elif address in covered:
                    untranslated.append((member, address, text, "已收录，缺有效译文"))
                else:
                    missing.append((member, address, text, "权威路由缺少该位置"))

    def code(value):
        value = str(value).replace("\r", "\\r").replace("\n", "\\n")
        backtick = chr(96)
        fence = backtick * (1 + max((len(run) for run in re.findall(backtick + "+", value)), default=0))
        return f"{fence} {value} {fence}"

    def section(title, findings):
        lines = [f"\n## {title}（{len(findings)}）\n\n"]
        for member, address, text, reason in findings:
            lines.append(f"- {code(member)} {code(address)} {code(text)} · {code(reason)}\n")
        if not findings:
            lines.append("无。\n")
        return "".join(lines)

    lines = ["# S1/S2 OBB 文本覆盖审计\n\n",
             "从四个 OBB 读取原始成员，以剧情索引展开后的物理位置、战斗 AST、背包与其他显示字段核对权威路由。"
             "模板按可定位的字面片段计数，分支叶子单独匹配。同文异址分别列出。"
             "战斗采用 situationContent。动态 tag 由运行时替换，音效、资源路径、变量和跳转 ID 按内部数据处理。"
             "扫描范围是四个分卷 OBB。\n\n",
             "| OBB | 成员数 | 文本成员 |\n| --- | ---: | ---: |\n"]
    lines.extend(f"| {code(name)} | {count} | {text_count} |\n" for name, count, text_count in totals)
    lines.append(f"\n共核对 {candidates} 个显示位置，其中 {translated} 个有可参与编译的非空译文，{len(untranslated)} 个已有行但缺有效译文，"
                 f"{len(missing)} 个缺行。另列 {len(suspicious)} 条疑似误扫。\n\n")
    lines.extend(f"- {code(member)} 是同包内未注册的剧情副本，显示位置按编译配置登记的运行时成员计数。\n"
                 for member in unregistered_stories)
    lines.extend((section("漏收位置", missing), section("已有行但缺有效译文", untranslated),
                  section("疑似误扫或定位偏差", suspicious)))
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("".join(lines), encoding="utf-8")
    return dict(archives=len(archives), candidates=candidates, translated=translated, missing=len(missing),
                untranslated=len(untranslated), suspicious=len(suspicious))


def list_ui_textures(source_root: Path) -> list[dict]:
    markers = ("button", "title", "label", "logo", "icon", "instruction", "menu", "flag",
               "banner", "settings", "direction", "restart", "inkle-presents", "designeddeveloped")
    records = []
    for directory in sorted(source_root.iterdir(), key=lambda path: path.name):
        if not directory.is_dir():
            continue
        for texture in sorted(directory.iterdir(), key=lambda path: path.name):
            if (texture.suffix.lower() != ".ktx" or not any(word in texture.stem.lower() for word in markers)
                    or not texture.is_file()):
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
