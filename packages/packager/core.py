from __future__ import annotations

import hashlib
import json
import re
import struct
import zlib
from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import dataclass
from functools import lru_cache
from html.parser import HTMLParser
from pathlib import Path, PurePosixPath
from typing import Any, Sequence

from .primitives import ImportValidationError, _pointer_tokens, _sha_bytes, _sha_text, canonical_pointer, resolve_pointer


SCHEMA = "sorcery-localization-import-manifest/v1"
EXPORTER_VERSION = "sorcery-legacy-key-resolver/1"
_ROW_FIELDS = {"key", "original", "translation", "stage", "context"}
_REQUIRED_ROW_FIELDS = {"key", "original", "translation", "stage"}
_HEX64 = re.compile(r"[0-9a-f]{64}\Z")
_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]*\Z")
_STITCH_INDEX_CACHE: dict[int, tuple[dict[str, Any], dict[str, list[tuple[tuple[str | int, ...], Any]]]]] = {}
_DELETE_WHITESPACE = frozenset(
    "\u0009\u000a\u000b\u000c\u000d\u0020\u0085\u00a0\u1680"
    "\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a"
    "\u2028\u2029\u202f\u205f\u3000"
)
_SYNTHETIC_TEMPLATE_SUFFIXES = (
    ".__template__",
    ".__body_template__",
    ".__postpositive_template__",
)


def _is_synthetic_template_key(key: str) -> bool:
    """Identify exporter rows that do not address a source string directly."""

    return key.endswith(_SYNTHETIC_TEMPLATE_SUFFIXES)


@dataclass(frozen=True)
class TranslationRow:
    relative_path: str
    key: str
    original: str
    translation: str
    stage: int
    context: str | None = None

    @property
    def identity(self) -> tuple[str, str]:
        """Legacy v1 key identity retained for apply/external compatibility."""
        return self.relative_path, self.key

    @property
    def exact_identity(self) -> tuple[str, str, str]:
        return self.relative_path, self.key, self.original


@dataclass(frozen=True)
class TranslationSnapshot:
    rows: tuple[TranslationRow, ...]
    relative_paths: tuple[str, ...]
    canonical_sha256: str


@dataclass(frozen=True)
class ValidationResult:
    row_count: int
    document_count: int
    container_count: int


@dataclass(frozen=True)
class _DocumentSpec:
    id: str
    container: str
    source_tree: str
    relative_path: str
    adapter: str
    derived_main: str | None = None
    derived_inkcontent: str | None = None


@dataclass(frozen=True)
class _ObbEntry:
    name: str
    packed_size: int
    original_size: int
    compressed: bool


def _parse_obb_index(data: bytes, label: str) -> dict[str, _ObbEntry]:
    """Read the AP_Pack table once and return current entry policies.

    The OBB digest is deliberately not used here as a compatibility gate.  The
    table and entry payloads are the live contract for the current game build.
    """
    if len(data) < 16 or data[:8] != b"AP_Pack!":
        raise ImportValidationError(f"invalid AP_Pack OBB: {label}")
    declared_size, table_offset = struct.unpack_from("<II", data, 8)
    if declared_size != len(data) or not 16 <= table_offset <= len(data):
        raise ImportValidationError(f"invalid AP_Pack header: {label}")
    if (len(data) - table_offset) % 20:
        raise ImportValidationError(f"invalid AP_Pack file table: {label}")
    entries: dict[str, _ObbEntry] = {}
    for offset in range(table_offset, len(data), 20):
        name_offset, name_size, data_offset, packed_size, original_size = struct.unpack_from(
            "<IIIII", data, offset
        )
        if name_offset + name_size > table_offset or data_offset + packed_size > len(data):
            raise ImportValidationError(f"AP_Pack entry exceeds file bounds: {label}")
        try:
            name = data[name_offset : name_offset + name_size].decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ImportValidationError(f"AP_Pack entry name is not UTF-8: {label}") from exc
        path = PurePosixPath(name)
        if not name or path.is_absolute() or any(part in ("", ".", "..") for part in path.parts):
            raise ImportValidationError(f"unsafe AP_Pack entry: {name!r}")
        if name in entries:
            raise ImportValidationError(f"duplicate AP_Pack entry: {name!r}")
        payload = data[data_offset : data_offset + packed_size]
        if packed_size != original_size:
            try:
                decoded = zlib.decompress(payload)
            except zlib.error as exc:
                raise ImportValidationError(f"invalid compressed AP_Pack entry: {name!r}") from exc
            if len(decoded) != original_size:
                raise ImportValidationError(f"AP_Pack entry size mismatch: {name!r}")
        elif packed_size != len(payload):
            raise ImportValidationError(f"AP_Pack entry size mismatch: {name!r}")
        entries[name] = _ObbEntry(name, packed_size, original_size, packed_size != original_size)
    return entries


def _reject_constant(value: str) -> None:
    raise ImportValidationError(f"non-finite JSON number is not allowed: {value}")


def _unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ImportValidationError(f"duplicate JSON object member: {key}")
        result[key] = value
    return result


def _parse_json_bytes(data: bytes, label: str) -> Any:
    if data.startswith(b"\xef\xbb\xbf"):
        raise ImportValidationError(f"UTF-8 BOM is not allowed: {label}")
    try:
        text = data.decode("utf-8", errors="strict")
    except UnicodeDecodeError as exc:
        raise ImportValidationError(f"invalid UTF-8: {label}: {exc}") from exc
    try:
        return json.loads(
            text,
            object_pairs_hook=_unique_object,
            parse_constant=_reject_constant,
        )
    except ImportValidationError:
        raise
    except (json.JSONDecodeError, UnicodeError) as exc:
        raise ImportValidationError(f"invalid JSON: {label}: {exc}") from exc


def _read_json(path: Path) -> Any:
    try:
        return _parse_json_bytes(path.read_bytes(), str(path))
    except OSError as exc:
        raise ImportValidationError(f"cannot read {path}: {exc}") from exc


def _safe_relative(path: Path, root: Path) -> str:
    try:
        relative = path.relative_to(root)
    except ValueError as exc:
        raise ImportValidationError(f"path escapes root: {path}") from exc
    parts = relative.parts
    if not parts or any(part in ("", ".", "..") for part in parts):
        raise ImportValidationError(f"unsafe relative path: {relative}")
    return PurePosixPath(*parts).as_posix()


def _validate_relative_text(value: str, label: str) -> None:
    if not value or "\\" in value or re.match(r"^[A-Za-z]:", value):
        raise ImportValidationError(f"unsafe {label}: {value!r}")


def effective_text_stage(value: str, stage: int) -> int:
    return 1 if stage == 0 and value == " " else stage


def normalize_translation(value: str, stage: int) -> str:
    """Retain legacy v1 normalization; snapshots enforce strict three-state input."""
    if stage > 0 and value not in ("", " ") and all(character in _DELETE_WHITESPACE for character in value):
        return ""
    return value




def canonical_render_document_id(document_id: str) -> str:
    """Normalize registry document names at the render-inventory boundary."""

    if not isinstance(document_id, str) or not document_id:
        raise ValueError("render document id must be a non-empty string")
    return {"s1-reference": "s1", "s2-reference": "s2"}.get(document_id, document_id)
def _load_translation_rows(
    root: Path, *, allow_published_whitespace: bool = False
) -> list[TranslationRow]:
    root = root.resolve(strict=True)
    paths = sorted(root.rglob("*.json"), key=lambda path: _safe_relative(path, root))
    case_paths: dict[str, str] = {}
    rows: list[TranslationRow] = []
    identities: set[tuple[str, str, str]] = set()
    for path in paths:
        relative = _safe_relative(path, root)
        folded = relative.casefold()
        if folded in case_paths and case_paths[folded] != relative:
            raise ImportValidationError(f"case-colliding translation paths: {case_paths[folded]} and {relative}")
        case_paths[folded] = relative
        value = _read_json(path)
        if not isinstance(value, list):
            raise ImportValidationError(f"translation root must be an array: {relative}")
        for index, raw in enumerate(value):
            label = f"{relative}[{index}]"
            if not isinstance(raw, dict):
                raise ImportValidationError(f"translation row must be an object: {label}")
            unknown = set(raw) - _ROW_FIELDS
            missing = _REQUIRED_ROW_FIELDS - set(raw)
            if unknown:
                raise ImportValidationError(f"unknown fields in {label}: {sorted(unknown)}")
            if missing:
                raise ImportValidationError(f"missing fields in {label}: {sorted(missing)}")
            for field in ("key", "original", "translation"):
                if not isinstance(raw[field], str):
                    raise ImportValidationError(f"{field} must be a string: {label}")
            if isinstance(raw["stage"], bool) or not isinstance(raw["stage"], int):
                raise ImportValidationError(f"stage must be an integer: {label}")
            if "context" in raw and not isinstance(raw["context"], str):
                raise ImportValidationError(f"context must be a string: {label}")
            key = raw["key"]
            identity = (relative, key, raw["original"])
            if identity in identities:
                raise ImportValidationError(
                    f"duplicate translation identity: {relative}::{key}::{raw['original']!r}"
                )
            identities.add(identity)
            translation = raw["translation"]
            if not allow_published_whitespace:
                translation = normalize_translation(translation, raw["stage"])
            rows.append(
                TranslationRow(
                    relative,
                    key,
                    raw["original"],
                    translation,
                    raw["stage"],
                    raw.get("context"),
                )
            )
    return sorted(rows, key=lambda row: row.exact_identity)


def load_translation_rows(root: Path) -> list[TranslationRow]:
    return _load_translation_rows(root)


def _snapshot_digest(rows: Sequence[TranslationRow], relative_paths: Sequence[str]) -> str:
    payload = {
        "relative_paths": list(relative_paths),
        "rows": [
            {
                "relative_path": row.relative_path,
                "key": row.key,
                "original": row.original,
                "translation": row.translation,
                "stage": row.stage,
                "context": row.context,
            }
            for row in rows
        ],
    }
    encoded = json.dumps(
        payload, ensure_ascii=False, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def _translation_snapshot(
    root: Path,
    *,
    allowlist: Sequence[str],
    allow_published_whitespace: bool,
) -> TranslationSnapshot:
    root = root.resolve(strict=True)
    expected = tuple(sorted(allowlist))
    if len(expected) != len(set(expected)):
        raise ImportValidationError("duplicate path in translation allowlist")
    for relative in expected:
        _validate_relative_text(relative, "translation allowlist path")
        path = PurePosixPath(relative)
        if path.is_absolute() or any(part in ("", ".", "..") for part in path.parts):
            raise ImportValidationError(f"unsafe translation allowlist path: {relative!r}")
    actual = tuple(
        sorted(_safe_relative(path, root) for path in root.rglob("*.json"))
    )
    missing = sorted(set(expected) - set(actual))
    extra = sorted(set(actual) - set(expected))
    if missing:
        raise ImportValidationError(f"missing JSON translation files: {missing}")
    if extra:
        raise ImportValidationError(f"extra JSON translation files: {extra}")
    rows = tuple(_load_translation_rows(root, allow_published_whitespace=True))
    if not allow_published_whitespace:
        ambiguous = next(
            (
                row
                for row in rows
                if row.stage > 0
                and row.translation != normalize_translation(row.translation, row.stage)
            ),
            None,
        )
        if ambiguous is not None:
            raise ImportValidationError(
                "published pure whitespace is not an explicit deletion: "
                f"{ambiguous.relative_path}::{ambiguous.key}"
            )
    return TranslationSnapshot(rows, expected, _snapshot_digest(rows, expected))


def load_translation_snapshot(
    root: Path, *, allowlist: Sequence[str]
) -> TranslationSnapshot:
    return _translation_snapshot(
        root, allowlist=allowlist, allow_published_whitespace=False
    )


_DICE_OPPONENTS = ("beggarGirl", "creature", "flanker", "innkeeper", "oldMan", "redEye", "sailor")
_EXTRA_JSON_DOCUMENTS = {
    "Sorcery1/map.csv.json": _DocumentSpec("s1-map", "s1-story", "s1_stub", "map.json", "json-pointer"),
    "Sorcery2/map.csv.json": _DocumentSpec("s2-map", "s2-story", "s2_stub", "map.json", "json-pointer"),
    "common/dice_help.csv.json": _DocumentSpec(
        "common-dice-help", "common", "common", "diceHelpText.json", "json-pointer"
    ),
    "common/dice_monk.csv.json": _DocumentSpec(
        "common-dice-monk", "common", "common", "monk.json", "json-pointer"
    ),
    **{
        f"Sorcery2/DiceOpponents/{name}.csv.json": _DocumentSpec(
            f"s2-dice-{name}", "s2-story", "s2_stub", f"{name}.json", "json-pointer"
        )
        for name in _DICE_OPPONENTS
    },
    "Sorcery2/savesummary.csv.json": _DocumentSpec(
        "s2-savesummary", "s2-story", "s2_stub", "savesummary.json", "json-pointer"
    ),
    "Sorcery2/time_rewind.csv.json": _DocumentSpec(
        "s2-time-rewind", "s2-story", "s2_stub", "timeRewind.json", "json-pointer"
    ),
}


@lru_cache(maxsize=256)
def _document_for(relative: str) -> _DocumentSpec:
    if relative == "common/spellbook.csv.json":
        return _DocumentSpec("common-spellbook", "common", "common", "spellBook.json", "spellbook")
    if relative == "common/spirits.csv.json":
        return _DocumentSpec("common-spirits", "common", "common", "spirits.json", "keyed-catalog")
    fight = re.fullmatch(r"Sorcery([12])/FightScenes/(.+)_extract\.csv\.json", relative)
    if fight:
        part, name = fight.groups()
        return _DocumentSpec(
            f"s{part}-fight-{name}", f"s{part}-data", f"s{part}", f"FightScenes/{name}.json", "fight-scenes"
        )
    inventory = re.fullmatch(r"Sorcery([12])/inventory_s[12]\.csv\.json", relative)
    if inventory:
        part = inventory.group(1)
        return _DocumentSpec(f"s{part}-inventory", f"s{part}-story", f"s{part}_stub", "inventory.json", "keyed-catalog")
    if relative in _EXTRA_JSON_DOCUMENTS:
        return _EXTRA_JSON_DOCUMENTS[relative]
    credits = re.fullmatch(r"Sorcery([12])/credits\.csv\.json", relative)
    if credits:
        part = credits.group(1)
        return _DocumentSpec(f"s{part}-credits", f"s{part}-data", f"s{part}", "credits.html", "html-blocks")
    story = re.fullmatch(r"Sorcery([12])/.+\.json", relative)
    if story:
        part = story.group(1)
        return _DocumentSpec(
            f"s{part}-reference",
            f"s{part}-story",
            f"s{part}_stub",
            f"Sorcery{part}Reference.json",
            "story-reference",
            f"Sorcery{part}.json",
            f"Sorcery{part}.inkcontent",
        )
    raise ImportValidationError(f"unsupported translation file: {relative}")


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


def _html_blocks(text: str) -> dict[str, tuple[int, int]]:
    parser = _HtmlBlockParser(text)
    parser.feed(text)
    parser.close()
    return parser.blocks


_SOURCE_DOCUMENTS: ContextVar[dict[tuple[Path, _DocumentSpec], tuple[bytes, Any]] | None] = (
    ContextVar("source_documents", default=None)
)


@contextmanager
def _source_document_reads():
    """Share parsed, read-only source documents within one input preparation."""
    token = _SOURCE_DOCUMENTS.set({})
    try:
        yield
    finally:
        _SOURCE_DOCUMENTS.reset(token)


def _read_source_document(source_root: Path, spec: _DocumentSpec) -> tuple[bytes, Any]:
    documents = _SOURCE_DOCUMENTS.get()
    if documents is None:
        return _load_source_document(source_root, spec)
    key = (source_root, spec)
    if key not in documents:
        documents[key] = _load_source_document(source_root, spec)
    return documents[key]


def _load_source_document(source_root: Path, spec: _DocumentSpec) -> tuple[bytes, Any]:
    fallback = source_root / spec.source_tree / PurePosixPath(spec.relative_path)
    if spec.adapter == "html-blocks":
        data = fallback.read_bytes()
        text = data.decode("utf-8")
        return data, {key: text[start:end] for key, (start, end) in _html_blocks(text).items()}
    if spec.adapter != "story-reference" or not spec.derived_main or not spec.derived_inkcontent:
        data = fallback.read_bytes()
        return data, _parse_json_bytes(data, str(fallback))

    main_path = source_root / spec.source_tree / spec.derived_main
    ink_path = source_root / spec.source_tree / spec.derived_inkcontent
    if not main_path.is_file() or not ink_path.is_file():
        data = fallback.read_bytes()
        return data, _parse_json_bytes(data, str(fallback))

    main = _read_json(main_path)
    indexed = main.get("indexed-content") if isinstance(main, dict) else None
    ranges = indexed.get("ranges") if isinstance(indexed, dict) else None
    filename = indexed.get("filename") if isinstance(indexed, dict) else None
    if filename != spec.derived_inkcontent or not isinstance(ranges, dict):
        raise ImportValidationError(f"invalid indexed-content in {main_path}")
    ink = ink_path.read_bytes()
    stitches: dict[str, Any] = {}
    for name, encoded_range in ranges.items():
        match = re.fullmatch(r"([0-9]+) ([0-9]+)", encoded_range) if isinstance(encoded_range, str) else None
        if not isinstance(name, str) or not match:
            raise ImportValidationError(f"invalid indexed-content range in {main_path}: {name!r}")
        start, length = map(int, match.groups())
        if start + length > len(ink):
            raise ImportValidationError(f"indexed-content range exceeds {ink_path}: {name}")
        stitches[name] = _parse_json_bytes(ink[start : start + length], f"{ink_path}:{name}")
    reference = {key: value for key, value in main.items() if key != "indexed-content"}
    reference["stitches"] = stitches
    data = json.dumps(reference, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    return data, reference


def _legacy_tokens(key: str) -> list[str]:
    if not key:
        raise ImportValidationError("empty legacy key")
    tokens = re.findall(r"[^.\[\]]+", key)
    if not tokens or "" in tokens:
        raise ImportValidationError(f"invalid legacy key: {key}")
    return tokens


_ALIASES = {"cyc": "cycle", "seq": "sequence", "else": "otherwise", "opt": "option"}


def _walk_legacy(document: Any, tokens: Sequence[str], prefix: Sequence[str | int] = ()) -> tuple[str | int, ...]:
    current = document
    path: list[str | int] = list(prefix)
    index = 0
    while index < len(tokens):
        raw = tokens[index]
        token = _ALIASES.get(raw, raw)
        if isinstance(current, dict) and token in current:
            path.append(token)
            current = current[token]
            index += 1
            continue
        if isinstance(current, dict) and isinstance(current.get("stitches"), dict) and raw in current["stitches"]:
            path.extend(("stitches", raw))
            current = current["stitches"][raw]
            index += 1
            continue
        if token == "map":
            if not isinstance(current, dict) or not isinstance(current.get("userInfo"), dict):
                raise ImportValidationError("map token does not address action userInfo")
            options = current["userInfo"].get("options")
            path.extend(("userInfo", "options"))
            current = options
            index += 1
            if index >= len(tokens) or not tokens[index].isdigit():
                raise ImportValidationError("map token requires an option index")
            option_index = int(tokens[index])
            if not isinstance(current, list) or option_index >= len(current):
                raise ImportValidationError("map option index is out of range")
            path.append(option_index)
            current = current[option_index]
            if not isinstance(current, dict) or "option" not in current:
                raise ImportValidationError("map option has no option string")
            path.append("option")
            current = current["option"]
            index += 1
            continue
        if raw.isdigit():
            number = int(raw)
            if isinstance(current, dict) and "content" in current:
                path.append("content")
                current = current["content"]
            if not isinstance(current, list) or number >= len(current):
                raise ImportValidationError(f"index {number} is not valid at {canonical_pointer(path)}")
            path.append(number)
            current = current[number]
            index += 1
            continue
        raise ImportValidationError(f"token {raw!r} is not valid at {canonical_pointer(path)}")
    return tuple(path)


def _resolve_l_key(
    document: dict[str, Any], key: str, stitch_name_override: str | None = None
) -> tuple[str | int, ...]:
    match = re.fullmatch(r"L([0-9]+)(?:_(.*))?", key)
    if not match:
        raise ImportValidationError(f"invalid L key: {key}")
    stitches = document.get("stitches")
    stitch_index = int(match.group(1))
    if not isinstance(stitches, dict):
        raise ImportValidationError(f"source has no stitches: {key}")
    if stitch_name_override is None and stitch_index >= len(stitches):
        raise ImportValidationError(f"stitch index out of range: {key}")
    stitch_name = stitch_name_override or list(stitches)[stitch_index]
    if stitch_name not in stitches:
        raise ImportValidationError(f"indexed stitch is missing from Reference: {stitch_name}")
    current = stitches[stitch_name]
    path: tuple[str | int, ...] = ("stitches", stitch_name)
    remainder = match.group(2)
    tokens = [] if remainder is None else remainder.split("_")
    if isinstance(current, dict) and isinstance(current.get("stitches"), dict) and tokens:
        names = current["stitches"]
        for count in range(len(tokens), 0, -1):
            candidate = "_".join(tokens[:count])
            if candidate in names:
                path += ("stitches", candidate)
                current = names[candidate]
                tokens = tokens[count:]
                break
    return _walk_legacy(current, tokens, path)


def _nested_stitch_matches(document: dict[str, Any], name: str) -> list[tuple[tuple[str | int, ...], Any]]:
    cached = _STITCH_INDEX_CACHE.get(id(document))
    if cached is not None and cached[0] is document:
        return cached[1].get(name, [])
    index: dict[str, list[tuple[tuple[str | int, ...], Any]]] = {}

    def visit(stitches: Any, prefix: tuple[str | int, ...]) -> None:
        if not isinstance(stitches, dict):
            return
        for stitch_name, stitch in stitches.items():
            path = (*prefix, stitch_name)
            index.setdefault(stitch_name, []).append((path, stitch))
            if isinstance(stitch, dict):
                visit(stitch.get("stitches"), (*path, "stitches"))

    visit(document.get("stitches"), ("stitches",))
    _STITCH_INDEX_CACHE[id(document)] = (document, index)
    return index.get(name, [])


def _resolve_literal(document: Any, pointer: str, original: str) -> tuple[str, ...]:
    path = _pointer_tokens(pointer)
    if not path:
        raise ImportValidationError("the document root cannot be replaced")
    source = resolve_pointer(document, pointer)
    if not isinstance(source, str) or source != original:
        raise ImportValidationError(f"original mismatch at {pointer}: source={source!r}, row={original!r}")
    return path


def _resolve_story(
    document: dict[str, Any], key: str, l_stitch_name: str | None = None, *, original: str | None = None,
) -> tuple[str | int, ...]:
    if key.startswith("/"):
        if original is None:
            raise ImportValidationError(f"missing original at {key}")
        return _resolve_literal(document, key, original)
    if key.startswith("L") and re.match(r"L[0-9]", key):
        return _resolve_l_key(document, key, l_stitch_name)
    tokens = _legacy_tokens(key)
    if tokens[0] in ("BB", "buildingBlocks"):
        tokens = tokens[1:]
        root = document.get("buildingBlocks")
        if not isinstance(root, dict):
            raise ImportValidationError("source has no buildingBlocks")
        return _walk_legacy(root, tokens, ("buildingBlocks",))
    name = tokens.pop(0)
    matches = _nested_stitch_matches(document, name)
    resolved: list[tuple[str | int, ...]] = []
    for path, stitch in matches:
        try:
            candidate = _walk_legacy(stitch, tokens, path)
            if isinstance(resolve_pointer(document, canonical_pointer(candidate)), str):
                resolved.append(candidate)
        except ImportValidationError:
            pass
    if len(resolved) != 1:
        raise ImportValidationError(
            f"complete story key is not unique: {key} ({len(resolved)} string targets)"
        )
    return resolved[0]


def _resolve_fight(document: dict[str, Any], key: str, spec: _DocumentSpec) -> tuple[str | int, ...]:
    tokens = _legacy_tokens(key)
    if len(tokens) < 3:
        raise ImportValidationError(f"invalid fight key: {key}")
    expected_part = "Sorcery" + spec.source_tree[1:]
    expected_name = PurePosixPath(spec.relative_path).stem
    if tokens[:2] == [expected_part, expected_name]:
        tokens = tokens[2:]
    elif tokens[0] not in ("weakeningText", "failingText", "endText", "situationContent"):
        raise ImportValidationError(f"fight key prefix does not match document: {key}")
    return _walk_legacy(document, tokens)


def _resolve_spellbook(document: dict[str, Any], key: str) -> tuple[str | int, ...]:
    pages = document.get("pages")
    if not isinstance(pages, list):
        raise ImportValidationError("spellBook pages is not an array")
    names: dict[str, int] = {}
    for index, page in enumerate(pages):
        if not isinstance(page, dict) or not isinstance(page.get("name"), str):
            continue
        if page["name"] in names:
            raise ImportValidationError(f"duplicate spell page name: {page['name']}")
        names[page["name"]] = index
    if key == "preface":
        name, field = "preface", "bodyText"
    elif key.endswith("_requirements"):
        name, field = key[: -len("_requirements")], "requirements"
    elif key.endswith("_summary"):
        name, field = key[: -len("_summary")], "summary"
    else:
        name, field = key, "description"
    if name not in names or field not in pages[names[name]]:
        raise ImportValidationError(f"unknown spellbook key: {key}")
    return "pages", names[name], field


def _resolve_catalog(
    document: dict[str, Any], row: TranslationRow, spec: _DocumentSpec,
    *, catalog_rows: Sequence[TranslationRow] = (),
) -> tuple[str | int, ...]:
    key = row.key
    if key.startswith("/"):
        return _resolve_literal(document, key, row.original)
    if spec.relative_path == "spirits.json":
        spirits = document.get("spirits")
        if not isinstance(spirits, dict) or key not in spirits:
            raise ImportValidationError(f"unknown spirit key: {key}")
        return "spirits", key
    categories = document.get("categories")
    if not isinstance(categories, (dict, list)):
        raise ImportValidationError("inventory categories is not an object or array")
    if key.startswith("_category_"):
        path = ("categories", key.removeprefix("_category_"), "name")
        pointer = canonical_pointer(path)
        if resolve_pointer(document, pointer) != row.original:
            raise ImportValidationError(f"original mismatch at {pointer}: row={row.original!r}")
        return path
    suffixes = (
        ("_resultText", ("usebutton", "resultText")),
        ("_useLabel", ("usebutton", "label")),
        ("_plural", ("plural",)),
        ("", ("name",)),
    )
    base = key
    tail: tuple[str, ...] = ()
    for suffix, candidate_tail in suffixes:
        if suffix == "" or key.endswith(suffix):
            base = key[: -len(suffix)] if suffix else key
            tail = candidate_tail
            break
    matches: list[tuple[str | int, int]] = []
    category_items = categories.items() if isinstance(categories, dict) else enumerate(categories)
    for category_index, category in category_items:
        if not isinstance(category, dict) or not isinstance(category.get("items"), list):
            continue
        for item_index, item in enumerate(category["items"]):
            if isinstance(item, dict) and item.get("name") == base:
                matches.append((category_index, item_index))
    resolved = []
    for category_index, item_index in matches:
        path: tuple[str | int, ...] = ("categories", category_index, "items", item_index, *tail)
        try:
            if resolve_pointer(document, canonical_pointer(path)) == row.original:
                resolved.append(path)
        except ImportValidationError:
            pass
    if len(resolved) == 1:
        return resolved[0]
    if len(resolved) > 1 and catalog_rows:
        # The catalog exchange key has an explicit field grammar: K is the
        # name, K_plural, K_resultText and K_useLabel are fields of that same source item.
        # An exact companion field can distinguish two items sharing K, but
        # its translation/stage/English similarity never supplies authority.
        # Require every supplied same-route companion to agree on the exact
        # source item; absent, stale or contradictory qualifiers stay closed.
        companions = [
            (other, other_tail)
            for other in catalog_rows
            if other.relative_path == row.relative_path
            for suffix, other_tail in suffixes
            if suffix and other.key == base + suffix and other.key != row.key
        ]
        if companions:
            qualified = []
            for path in resolved:
                item_path = path[:4]
                try:
                    matches_all = all(
                        resolve_pointer(document, canonical_pointer((*item_path, *other_tail)))
                        == other.original
                        for other, other_tail in companions
                    )
                except ImportValidationError:
                    matches_all = False
                if matches_all:
                    qualified.append(path)
            if len(qualified) == 1:
                return qualified[0]
            raise ImportValidationError(
                f"inventory catalog companion fields do not prove one source item: {base!r}"
            )
    if row.stage <= 0 and resolved:
        return resolved[0]
    raise ImportValidationError(f"inventory item name is not unique: {base!r}")


def _resolve_row(
    document: dict[str, Any],
    row: TranslationRow,
    spec: _DocumentSpec,
    l_stitch_name: str | None = None,
    *, catalog_rows: Sequence[TranslationRow] = (),
) -> tuple[str | int, ...]:
    if spec.adapter == "story-reference":
        return _resolve_story(document, row.key, l_stitch_name, original=row.original)
    if spec.adapter == "fight-scenes":
        return _resolve_fight(document, row.key, spec)
    if spec.adapter == "spellbook":
        return _resolve_spellbook(document, row.key)
    if spec.adapter == "keyed-catalog":
        return _resolve_catalog(document, row, spec, catalog_rows=catalog_rows)
    if spec.adapter in ("json-pointer", "html-blocks"):
        pointer = canonical_pointer((row.key,)) if spec.adapter == "html-blocks" else row.key
        return _resolve_literal(document, pointer, row.original)
    raise ImportValidationError(f"unsupported adapter: {spec.adapter}")


def _l_number(key: str) -> int | None:
    match = re.match(r"L([0-9]+)(?:_|$)", key)
    return int(match.group(1)) if match else None


def _indexed_stitch_names(source_root: Path, spec: _DocumentSpec) -> tuple[str, ...]:
    if not spec.derived_main:
        return ()
    main = _read_json(source_root / spec.source_tree / spec.derived_main)
    indexed = main.get("indexed-content") if isinstance(main, dict) else None
    ranges = indexed.get("ranges") if isinstance(indexed, dict) else None
    if not isinstance(ranges, dict) or not all(isinstance(name, str) for name in ranges):
        raise ImportValidationError(f"source has no indexed-content ranges: {spec.derived_main}")
    return tuple(ranges)


def _document_entry_names(
    spec: _DocumentSpec, source_root: Path | None = None
) -> tuple[str, ...]:
    if (
        spec.adapter == "story-reference"
        and spec.derived_main
        and spec.derived_inkcontent
        and source_root is not None
        and (source_root / spec.source_tree / spec.derived_main).is_file()
        and (source_root / spec.source_tree / spec.derived_inkcontent).is_file()
    ):
        return spec.derived_main, spec.derived_inkcontent
    return (spec.relative_path,)


def _validate_container_structure(
    container_id: str,
    source_tree: Path,
    obb_bytes: bytes,
    target_names: Sequence[str],
) -> None:
    """Check live OBB entries and the extracted tree's compression policy."""
    entries = _parse_obb_index(obb_bytes, container_id)
    metadata_path = source_tree / "repack_metadata.json"
    if not metadata_path.is_file():
        raise ImportValidationError(f"repack metadata is missing: {metadata_path}")
    metadata = _read_json(metadata_path)
    raw_files = metadata.get("extracted_files") if isinstance(metadata, dict) else None
    if not isinstance(raw_files, list):
        raise ImportValidationError(f"repack metadata has no extracted_files: {metadata_path}")
    policies: dict[str, bool] = {}
    for raw in raw_files:
        if not isinstance(raw, dict):
            raise ImportValidationError(f"invalid repack metadata entry: {metadata_path}")
        original_name = raw.get("original_name")
        extracted_name = raw.get("name")
        compressed = raw.get("is_compressed")
        if (
            not isinstance(original_name, str)
            or not isinstance(extracted_name, str)
            or not isinstance(compressed, bool)
            or original_name in policies
        ):
            raise ImportValidationError(f"invalid repack metadata entry: {metadata_path}")
        if original_name not in entries:
            raise ImportValidationError(f"{original_name} is not present in {container_id}.obb")
        extracted = _safe_tree_path_for_validation(source_tree, extracted_name)
        if not extracted.is_file() or extracted.is_symlink():
            raise ImportValidationError(f"missing extracted OBB entry: {extracted_name}")
        policies[original_name] = compressed
    for name in target_names:
        entry = entries.get(name)
        if entry is None:
            raise ImportValidationError(f"target entry {name!r} is missing from {container_id}.obb")
        expected = policies.get(name)
        if expected is None:
            raise ImportValidationError(f"target entry {name!r} is missing from repack metadata")
        if entry.compressed != expected:
            raise ImportValidationError(f"compression policy changed for {name!r}")


def _safe_tree_path_for_validation(root: Path, relative: str) -> Path:
    path = PurePosixPath(relative)
    if path.is_absolute() or not path.parts or any(part in ("", ".", "..") for part in path.parts):
        raise ImportValidationError(f"unsafe extracted OBB path: {relative!r}")
    result = root.joinpath(*path.parts)
    try:
        resolved = result.resolve(strict=False)
        resolved.relative_to(root.resolve())
    except ValueError as exc:
        raise ImportValidationError(f"extracted OBB path escapes tree: {relative!r}") from exc
    return result


def _container_record(
    container_id: str,
    obb_root: Path,
    *,
    source_root: Path | None = None,
    target_names: Sequence[str] = (),
    validate_structure: bool = False,
) -> dict[str, Any]:
    if container_id == "common":
        filename, source_tree = "common.obb", "common"
    elif container_id.endswith("-story"):
        part = container_id[1]
        filename, source_tree = f"s{part}_stub.obb", f"s{part}_stub"
    elif container_id.endswith("-data"):
        part = container_id[1]
        filename, source_tree = f"s{part}.obb", f"s{part}"
    else:
        raise ImportValidationError(f"unsupported container id: {container_id}")
    path = obb_root / filename
    if not path.is_file():
        raise ImportValidationError(f"source OBB is missing: {path}")
    obb_bytes = path.read_bytes()
    if validate_structure and source_root is not None:
        _validate_container_structure(
            container_id,
            source_root / source_tree,
            obb_bytes,
            target_names,
        )
    return {
        "id": container_id,
        "source_obb": filename,
        # Telemetry only: this is a current-input observation, never a
        # supported-version or update compatibility gate.
        "source_obb_sha256": _sha_bytes(obb_bytes),
        "source_tree": source_tree,
    }


def write_manifest(path: Path, manifest: dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")


def load_manifest(path: Path) -> dict[str, Any]:
    value = _read_json(path)
    if not isinstance(value, dict) or value.get("schema") != SCHEMA:
        raise ImportValidationError(f"unsupported manifest schema: {value.get('schema') if isinstance(value, dict) else None}")
    return value
