"""Template-first player translation sources and exact legacy fallback.

Physical ParaTranz shard names are transport names, not translation identity.
The two editable trees stay separate; only the compiler view is overlaid.
"""
from collections.abc import Mapping
from dataclasses import dataclass, replace
import hashlib
import json
import os
from pathlib import Path
import pickle
import re
import stat
import sys
import uuid

from .core import (TranslationRow, TranslationSnapshot, _document_for, effective_text_stage,
                   _read_source_document, _snapshot_digest, normalize_translation)
from .primitives import ImportValidationError, resolve_pointer
from .review_only import validate_exact_identity
from .story_io import _read_csv_rows, _read_json_rows, _shard_info
from .structured_templates import discover_templates
from .template_contracts import _BODY_ROOT_SUFFIXES, _BODY_TOKEN, _body_parse_tokens, _body_root_source_window


TEMPLATE_DIRECTORY = "模版句"
FALLBACK_DIRECTORY = "完整句"


@dataclass(frozen=True)
class ReleaseInputs:
    templates: TranslationSnapshot
    fallback: TranslationSnapshot
    effective: TranslationSnapshot
    review_only_rows: tuple[TranslationRow, ...] = ()


def _snapshot(rows, paths=None, *, digest=True):
    rows = tuple(sorted(rows, key=lambda row: row.exact_identity))
    paths = tuple(sorted({row.relative_path for row in rows} if paths is None else paths))
    return TranslationSnapshot(rows, paths, _snapshot_digest(rows, paths) if digest else "")


def _selected_files(root: Path):
    if not root.is_dir():
        raise ValueError(f"translation directory is missing: {root}")
    routes = {}
    for path in sorted(root.rglob('*')):
        metadata = path.lstat()
        if stat.S_ISLNK(metadata.st_mode) or getattr(metadata, 'st_file_attributes', 0) & 0x400:
            raise ValueError(f"translation input is a reparse point: {path}")
        if not stat.S_ISREG(metadata.st_mode) or path.suffix.lower() not in ('.csv', '.json'):
            continue
        relative = path.relative_to(root).as_posix()
        shard = _shard_info(relative)
        route = (shard[0] + '.json') if shard else relative
        if route.endswith('.csv'):
            route += '.json'
        spelling, groups = routes.setdefault(route.casefold(), (route, {}))
        if spelling != route:
            raise ValueError(f"duplicate canonical translation route: {route}")
        index, total = shard[1:] if shard else (1, None)
        if total is not None and not 1 <= index <= total:
            raise ValueError(f"invalid shard index: {relative}")
        parts = groups.setdefault(total, {})
        if index in parts:
            if total is None:
                raise ValueError(f"duplicate canonical translation route: {route}")
            raise ValueError(f"duplicate shard index: {relative}")
        parts[index] = path

    for route, groups in routes.values():
        if len(groups) == 1:
            parts = next(iter(groups.values()))
        else:
            if None in groups:
                raise ValueError(f"duplicate canonical translation route: {route}")
            complete = [parts for total, parts in groups.items() if len(parts) == total]
            if len(complete) != 1:
                raise ValueError(f"ambiguous shard sets for {route}: found {len(complete)} complete sets")
            parts = complete[0]
        for index in sorted(parts):
            yield route, parts[index]


def _read_tree(root: Path) -> tuple[dict, set[str]]:
    rows = {}
    routes = set()
    for route, path in _selected_files(root):
        routes.add(route)
        raw_rows = _read_csv_rows(path) if path.suffix.lower() == '.csv' else _read_json_rows(path)
        for raw in raw_rows:
            text = raw.get('translation', '')
            row = TranslationRow(route, raw['key'], raw['original'], text,
                                 raw.get('stage', 3 if text else 0), raw.get('context'))
            if row.exact_identity in rows:
                raise ValueError(f"duplicate translation identity: {route}::{row.key}")
            rows[row.exact_identity] = row
    return rows, routes


def usable(row: TranslationRow) -> bool:
    # Stage-zero translated drafts are normal ParaTranz template exports.
    # Positive-stage empty text remains the explicit deletion convention.
    return row.stage >= 0 and ((bool(row.translation) and row.translation != row.original)
                               or effective_text_stage(row.translation, row.stage) > 0)


def runtime_row(row: TranslationRow) -> TranslationRow:
    text = row.translation
    stage = row.stage
    if stage == 0 and not row.key.endswith('.__template__') and usable(row):
        stage = 1
    normalized = normalize_translation(text, stage)
    if stage == row.stage and normalized == text:
        return row
    return replace(row, translation=normalized, stage=stage)


def _missing_runtime_templates(registry, present, source_root, *, concat_cache=None):
    missing_concat = {}
    for entry in registry.get('entries', ()):
        kind = entry.get('target_kind')
        if kind not in ('branch-flush-layout', 'concat-layout'):
            continue
        identity = validate_exact_identity(entry)
        if identity in present:
            continue
        if kind == 'branch-flush-layout':
            yield TranslationRow(*identity, '', 0)
        else:
            missing_concat.setdefault(identity[0], set()).add(identity)
    for route, missing in missing_concat.items():
        identities = concat_cache.get(route) if concat_cache is not None else None
        if identities is None:
            spec = _document_for(route)
            document = _read_source_document(source_root, spec)[1]
            identities = tuple(
                (route, template.key, template.canonical_original)
                for template in discover_templates(route, spec.id, document)
            )
            if concat_cache is not None:
                concat_cache[route] = identities
        for identity in identities:
            if identity in missing:
                yield TranslationRow(*identity, '', 0)


def _clipped_body_key(row: TranslationRow) -> bool:
    if len(row.key) != 255:
        return False
    window = re.fullmatch(r'(s([12])\.(?:stitches|buildingBlocks)\..+?\.\d+-\d+)(?:\..*)?', row.key)
    if not window or not row.relative_path.startswith(f'Sorcery{window[2]}/'):
        return False
    branches = [part for part in window[1].split('.') if part in ('then', 'otherwise')]
    execution = '-'.join(['root', *branches])
    full_key = f'{window[1]}.{execution}.__body_template__'
    return len(full_key) > 255 and full_key.startswith(row.key)


def release_review_only_rows(snapshot, registry):
    """Return editable review identities present in this effective snapshot."""
    registered = {validate_exact_identity(entry) for entry in registry.get('review_only_entries', ())}
    return tuple(row for row in snapshot.rows if row.exact_identity in registered
                 or row.key.endswith(_BODY_ROOT_SUFFIXES)
                 or _clipped_body_key(row))


def _legacy_slot_names(value: object, document: Mapping) -> tuple[str, ...]:
    """Derive older spellings from the same source node as the current slot."""
    from .branch_flush import _building_block_slot_name, _readonly
    from .source_order import _visible_expression
    from .structured_templates import body_visible_slot_name, condition_token_name
    from .structured_templates import _is_pure, _recognized_node, _representative

    blocks = document.get("buildingBlocks", {})
    if not isinstance(blocks, Mapping):
        blocks = {}
    if isinstance(value, Mapping) and "buildingBlock" in value:
        target = value.get("buildingBlock")
        params = value.get("params", {})
        if (not set(value).issubset({"buildingBlock", "params"}) or not isinstance(target, str)
                or not re.search(r"[A-Za-z0-9]", target) or not isinstance(params, Mapping)
                or not all(_readonly(argument, blocks, set()) for argument in params.values())):
            return ()
        return (_building_block_slot_name(target),)

    def adapt_predicates(node):
        if isinstance(node, list):
            return [adapt_predicates(item) for item in node]
        if not isinstance(node, Mapping):
            return node
        adapted = {key: adapt_predicates(item) for key, item in node.items()}
        predicate = node.get("condition")
        if isinstance(predicate, Mapping) and _readonly(predicate, blocks, set()):
            adapted["condition"] = "<source predicate>"
        return adapted

    adapted = adapt_predicates(value)
    if not _recognized_node(adapted) or not _is_pure(adapted):
        return ()
    representative = _representative(adapted)
    if not representative:
        return ()
    if "condition" in adapted:
        names = [condition_token_name(adapted.get("then", ""), adapted.get("otherwise", "")),
                 condition_token_name(_visible_expression(value.get("then", "")),
                                      _visible_expression(value.get("otherwise", "")))]
    else:
        names = [body_visible_slot_name(representative)]
        old_representative = _representative(value)
        if old_representative:
            old_name = body_visible_slot_name(old_representative)
            if old_name != "Value":
                names.append(old_name)
    words = re.findall(r"[A-Za-z0-9]+", representative)
    if words:
        names.append(words[0][:1].upper() + words[0][1:])
    return tuple(names)


def _matches_window_slots(row, document, window, tokens):
    from .source_order import _condition_node, _visible_expression
    from .structured_templates import disambiguate_condition_token_names

    declared = iter(tokens)
    if row.original != ''.join(value if isinstance(value, str) else next(declared) for value in window):
        return False
    condition_names = iter(disambiguate_condition_token_names([
        (_visible_expression(value['then']), _visible_expression(value.get('otherwise', '')))
        for value in window if _condition_node(value)
    ]))
    for value, token in zip((item for item in window if not isinstance(item, str)), tokens):
        name = _BODY_TOKEN.fullmatch(token)['name']
        if _condition_node(value) and name == next(condition_names):
            continue
        if name not in _legacy_slot_names(value, document):
            return False
    return True


def load_body_contexts(root: Path) -> dict[tuple[str, str, str], tuple[str, ...]]:
    """Read only binding hints from the checked-in template layer."""
    from .source_graph import binding_context

    contexts = {}
    for route, path in _selected_files(root):
        raw_rows = _read_csv_rows(path) if path.suffix.lower() == ".csv" else _read_json_rows(path)
        for row in raw_rows:
            if row["key"].endswith(_BODY_ROOT_SUFFIXES):
                context = binding_context(row.get("context"))
                if context:
                    identity = (route, row["key"], row["original"])
                    if identity in contexts:
                        raise ValueError(f"duplicate template context: {route}::{row['key']}")
                    contexts[identity] = context
    return contexts


def _restore_body_context(rows, source_root, documents, contexts=None, body_slots=None):
    from .source_graph import binding_context

    for identity, row in rows.items():
        if not row.key.endswith(_BODY_ROOT_SUFFIXES):
            continue
        context = row.context or ''
        if not context and contexts and identity in contexts:
            context = '\n'.join(contexts[identity])
            row = rows[identity] = replace(row, context=context)
        if any(line.startswith('Template slot sources:') for line in context.splitlines()):
            continue
        cache_key = (identity, binding_context(context)) if body_slots is not None else None
        if body_slots is not None and cache_key in body_slots:
            line = body_slots[cache_key]
        else:
            line = _infer_body_slots(row, source_root, documents)
            if body_slots is not None:
                body_slots[cache_key] = line
        if line is not None:
            rows[identity] = replace(row, context=context + ('\n' if context else '') + line)


def _infer_body_slots(row, source_root, documents):
    location = _body_root_source_window(row)
    if location is None:
        return None
    owner, pointer, (start, end), _ = location
    spec = _document_for(row.relative_path)
    if spec.id != owner + '-reference':
        return None
    if owner not in documents:
        documents[owner] = _read_source_document(source_root, spec)[1]
    document = documents[owner]
    try:
        source = resolve_pointer(document, pointer)
    except ImportValidationError:
        return None
    if not isinstance(source, list) or not 0 <= start < end <= len(source):
        return None
    window = source[start:end]
    tokens = _body_parse_tokens(row.original)
    paths = [f'{pointer}/{index}' for index in range(start, end) if not isinstance(source[index], str)]
    if not tokens or len(tokens) != len(paths) or not _matches_window_slots(row, document, window, tokens):
        return None
    sources = [dict(token=token, source_pointer=path) for token, path in zip(tokens, paths)]
    return 'Template slot sources: ' + json.dumps(sources, ensure_ascii=False)


_RELEASE_LAYERS_CACHE_MODULES = (
    "release_inputs.py",
    "structured_templates.py",
    "template_contracts.py",
    "source_order.py",
    "branch_flush.py",
    "core.py",
    "story_io.py",
    "primitives.py",
)


def _release_layers_cache_tag(source_digest: str) -> str:
    pkg_dir = Path(__file__).resolve().parent
    hasher = hashlib.sha256()
    hasher.update(f"release-layers/v1|py{sys.version_info[0]}.{sys.version_info[1]}|src={source_digest}|".encode("ascii"))
    for name in _RELEASE_LAYERS_CACHE_MODULES:
        mod = pkg_dir / name
        if mod.is_file():
            hasher.update(name.encode("ascii"))
            hasher.update(hashlib.sha256(mod.read_bytes()).hexdigest().encode("ascii"))
    return hasher.hexdigest()


def _load_release_layers(
    root: Path, registry, *, cache_dir: Path | None = None, source_digest: str | None = None,
    source_index: dict | None = None, contexts: dict | None = None,
):
    root = Path(root)
    template_files = list(_selected_files(root / TEMPLATE_DIRECTORY))
    fallback_files = list(_selected_files(root / FALLBACK_DIRECTORY))
    template_routes = {route for route, _ in template_files}
    fallback_routes_raw = {route for route, _ in fallback_files}
    route_map = {route: (route + '.json' if route + '.json' in template_routes else route)
                 for route in fallback_routes_raw}
    fallback_routes = set(route_map.values())
    source_root = root.parent / 'localization' / 'source'

    use_cache = cache_dir is not None and bool(source_digest) and registry is not None
    cache_path = (Path(cache_dir) / "layers.pkl") if use_cache else None
    cache_tag = _release_layers_cache_tag(source_digest) if use_cache else ""
    old_files: dict = {}
    concat_cache = source_index.setdefault("concat", {}) if source_index is not None else ({} if use_cache else None)
    static_fallback = source_index.setdefault("fallback", {}) if source_index is not None else None
    body_slots = source_index.setdefault("body_slots", {}) if source_index is not None else None
    dirty = False
    if use_cache and cache_path is not None and cache_path.is_file():
        try:
            loaded = pickle.loads(cache_path.read_bytes())
            if (isinstance(loaded, dict) and loaded.get("tag") == cache_tag
                    and isinstance(loaded.get("files"), dict) and isinstance(loaded.get("concat"), dict)):
                old_files = loaded["files"]
                if source_index is None:
                    concat_cache = dict(loaded["concat"])
        except (OSError, EOFError, ValueError, pickle.UnpicklingError, AttributeError):
            old_files = {}
            if source_index is None:
                concat_cache = {}
    new_files: dict = {}
    documents: dict = {}

    def _load_layer(layer_name: str, files: list[tuple[str, Path]], remap: dict[str, str] | None):
        nonlocal dirty
        by_raw_route: dict[str, set] = {}
        layer_rows: dict = {}
        needs_remap = bool(remap and any(k != v for k, v in remap.items()))
        remapped_items: list[tuple[tuple[str, str, str], TranslationRow]] = []
        for route, path in files:
            eff_route = remap[route] if remap is not None else route
            ckey = None
            cached_list = None
            fallback_key = None
            if static_fallback is not None and layer_name == "f":
                # The graph key already includes every physical fallback file and its bytes.
                fallback_key = (eff_route, path.relative_to(root).as_posix())
                if fallback_key in static_fallback:
                    cached_list = [TranslationRow(*record) for record in static_fallback[fallback_key]]
            elif use_cache:
                file_sha = hashlib.sha256(path.read_bytes()).hexdigest()
                ckey = (layer_name, route, eff_route, file_sha)
                cached_list = old_files.get(ckey)
            if cached_list is not None:
                if ckey is not None:
                    new_files[ckey] = cached_list
                file_rows = cached_list
            else:
                raw_rows = _read_csv_rows(path) if path.suffix.lower() == '.csv' else _read_json_rows(path)
                file_map = {}
                for raw in raw_rows:
                    text = raw.get('translation', '')
                    row = TranslationRow(eff_route, raw['key'], raw['original'], text,
                                         raw.get('stage', 3 if text else 0), raw.get('context'))
                    if row.exact_identity in file_map:
                        raise ValueError(f"duplicate translation identity: {route}::{row.key}")
                    file_map[row.exact_identity] = row
                if registry is not None:
                    _restore_body_context(file_map, source_root, documents,
                                          contexts if layer_name == "t" else None, body_slots)
                file_rows = list(file_map.values())
                if fallback_key is not None:
                    static_fallback[fallback_key] = [
                        (*row.exact_identity, row.translation, row.stage, row.context) for row in file_rows
                    ]
                elif use_cache:
                    new_files[ckey] = file_rows
                    dirty = True
            seen_raw = by_raw_route.setdefault(route, set())
            for row in file_rows:
                raw_id = (route, row.key, row.original)
                if raw_id in seen_raw:
                    raise ValueError(f"duplicate translation identity: {route}::{row.key}")
                seen_raw.add(raw_id)
                if needs_remap:
                    remapped_items.append((raw_id, row))
                else:
                    layer_rows[row.exact_identity] = row
        if needs_remap:
            remapped_items.sort(key=lambda item: item[0])
            layer_rows = {row.exact_identity: row for _, row in remapped_items}
        return layer_rows

    template_rows = _load_layer("t", template_files, None)
    fallback_rows = _load_layer("f", fallback_files, route_map)
    rows = dict(fallback_rows)
    for identity, row in template_rows.items():
        old = rows.get(identity)
        if usable(row) or old is None or not usable(old):
            rows[identity] = row
    if registry is not None:
        prev_concat_keys = set(concat_cache) if concat_cache is not None else set()
        missing = tuple(_missing_runtime_templates(registry, rows, source_root, concat_cache=concat_cache))
        if concat_cache is not None and set(concat_cache) != prev_concat_keys:
            dirty = True
        if missing:
            missing_routes = {row.relative_path for row in missing}
            if missing_routes - template_routes - fallback_routes:
                raise ValueError('registered template is missing its translation route')
            missing_rows = {row.exact_identity: row for row in missing}
            template_rows.update(missing_rows)
            template_routes.update(missing_routes)
            rows.update(missing_rows)
    if use_cache and cache_path is not None and (dirty or len(new_files) != len(old_files) or not cache_path.is_file()):
        try:
            cache_path.parent.mkdir(parents=True, exist_ok=True)
            tmp_path = cache_path.with_suffix(f".{uuid.uuid4().hex}.tmp")
            tmp_path.write_bytes(pickle.dumps(
                {"tag": cache_tag, "files": new_files, "concat": concat_cache or {}},
                protocol=pickle.HIGHEST_PROTOCOL,
            ))
            os.replace(tmp_path, cache_path)
        except OSError:
            pass
    return template_rows, template_routes, fallback_rows, fallback_routes, rows


def load_release_snapshot(
    root: Path, *, registry, excluded_route: str,
    cache_dir: Path | None = None, source_digest: str | None = None,
    source_index: dict | None = None, contexts: dict | None = None, digest: bool = True,
) -> TranslationSnapshot:
    _, template_routes, _, fallback_routes, rows = _load_release_layers(
        root, registry, cache_dir=cache_dir, source_digest=source_digest,
        source_index=source_index, contexts=contexts,
    )
    return _snapshot((runtime_row(row) for row in rows.values() if row.relative_path != excluded_route),
                     (template_routes | fallback_routes) - {excluded_route}, digest=digest)


def load_release_inputs(root: Path, *, registry=None) -> ReleaseInputs:
    template_rows, template_routes, fallback_rows, fallback_routes, rows = _load_release_layers(root, registry)
    templates = _snapshot(template_rows.values(), template_routes)
    fallback = _snapshot(fallback_rows.values(), fallback_routes)
    effective = _snapshot((runtime_row(row) for row in rows.values()),
                          template_routes | fallback_routes)
    review = release_review_only_rows(effective, registry) if registry is not None else ()
    return ReleaseInputs(templates, fallback, effective, review)


def write_snapshot(snapshot: TranslationSnapshot, destination: Path) -> None:
    grouped = {path: [] for path in snapshot.relative_paths}
    for row in snapshot.rows:
        record = dict(key=row.key, original=row.original, translation=row.translation, stage=row.stage)
        if row.context is not None:
            record['context'] = row.context
        grouped[row.relative_path].append(record)
    for route, rows in grouped.items():
        path = destination / route
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(rows, ensure_ascii=False, separators=(',', ':')) + '\n', encoding='utf-8')
