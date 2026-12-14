"""Load the authoritative template translations for player releases.

Physical ParaTranz shard names are transport names, not translation identity.
"""
from collections.abc import Mapping
from dataclasses import dataclass, replace
from functools import cache
import hashlib
import json
import os
from pathlib import Path
import pickle
import re
import stat
import sys
import uuid

from .ast_schema import is_condition_node, is_structured_render_node, slot_token_name
from .core import (TranslationRow, TranslationSnapshot, _document_for, effective_text_stage,
                   _read_source_document, _snapshot_digest, normalize_translation)
from .primitives import ImportValidationError, resolve_pointer
from .review_only import validate_exact_identity
from .story_io import _read_csv_rows, _read_json_rows, _shard_info
from .structured_templates import discover_templates
from .template_contracts import _BODY_ROOT_SUFFIXES, _BODY_TOKEN, _body_parse_tokens, _body_root_source_window


TEMPLATE_DIRECTORY = "模版句"


@dataclass(frozen=True)
class ReleaseInputs:
    templates: TranslationSnapshot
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


def _is_body_render_slot(value):
    return (is_structured_render_node(value) or is_condition_node(value)
            or isinstance(value, dict) and 'buildingBlock' in value
            and set(value) <= {'buildingBlock', 'params'})


def _do_funcs_slot_names(node):
    calls = node['doFuncs']
    if not isinstance(calls, list):
        return frozenset()
    return frozenset(
        slot_token_name(call[key], style='building-block').casefold()
        for call in calls if isinstance(call, dict)
        for key in ('func', 'buildingBlock')
        if isinstance(call.get(key), str) and call[key]
    )


def _matches_window_slots(original, window, tokens, slots):
    if len(tokens) != len(slots):
        return False
    by_index = dict(zip(slots, tokens))
    return original == ''.join(
        value if isinstance(value, str) else by_index.get(index, '')
        for index, value in enumerate(window)
    )


def _explicit_control_slots(original, window, tokens, visible, controls):
    """Recover older windows that reserve a slot for one or more doFuncs calls."""
    full = sorted(visible | controls.keys())
    if _matches_window_slots(original, window, tokens, full):
        return full
    if not len(visible) < len(tokens) < len(full):
        return None

    token_at = {
        match.start(): (match.group(), match['name'].casefold())
        for match in _BODY_TOKEN.finditer(original)
    }

    @cache
    def matches(index, offset):
        if index == len(window):
            return ((),) if offset == len(original) else ()
        value = window[index]
        if isinstance(value, str):
            return matches(index + 1, offset + len(value)) if original.startswith(value, offset) else ()
        candidates = () if index in visible else matches(index + 1, offset)
        token = token_at.get(offset)
        if token is not None and (index in visible or token[1] in controls.get(index, ())):
            consumed = matches(index + 1, offset + len(token[0]))
            candidates = (*candidates, *((index, *suffix) for suffix in consumed))
        return candidates[:2]

    candidates = matches(0, 0)
    return candidates[0] if len(candidates) == 1 else None


def load_template_context(root: Path, registry: Mapping) -> tuple[dict, dict]:
    """Read binding hints, migrated translations and registered leaf placeholders."""
    from .source_graph import binding_context

    migrated_identities = {
        validate_exact_identity(entry)
        for field in ('entries', 'template_owned') for entry in registry.get(field, ())
        if entry.get('migrated_from_legacy') is True
    }
    leaf_identities = {
        validate_exact_identity(entry) for entry in registry.get('entries', ())
        if entry.get('target_kind', 'string') == 'string'
    }
    contexts = {}
    migrated_rows = {}
    for route, path in _selected_files(root):
        raw_rows = _read_csv_rows(path) if path.suffix.lower() == ".csv" else _read_json_rows(path)
        for row in raw_rows:
            identity = (route, row['key'], row['original'])
            if identity in migrated_identities:
                if identity in migrated_rows:
                    raise ValueError(f"duplicate migrated translation identity: {route}::{row['key']}")
                translation = row['translation']
                migrated_rows[identity] = (translation, row.get('stage', 3 if translation else 0))
            elif identity in leaf_identities:
                # The local row proves the identity. Text and stage come from ParaTranz.
                if identity in migrated_rows:
                    raise ValueError(f"duplicate local translation identity: {route}::{row['key']}")
                migrated_rows[identity] = ('', 0)
            if row["key"].endswith(_BODY_ROOT_SUFFIXES):
                context = binding_context(row.get("context"))
                if context:
                    if identity in contexts:
                        raise ValueError(f"duplicate template context: {route}::{row['key']}")
                    contexts[identity] = context
    return contexts, migrated_rows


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
    from .fixed_template_projection import _is_silent_control_node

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
    if not tokens:
        return None
    visible = []
    controls = {}
    for index, value in enumerate(window):
        if isinstance(value, str):
            continue
        if _is_silent_control_node(value):
            if set(value) == {'doFuncs'}:
                controls[index] = _do_funcs_slot_names(value)
        elif _is_body_render_slot(value):
            visible.append(index)
        else:
            return None
    slots = visible
    if not _matches_window_slots(row.original, window, tokens, visible):
        slots = _explicit_control_slots(row.original, window, tokens, set(visible), controls)
        if slots is None:
            return None
    sources = [dict(token=token, source_pointer=f'{pointer}/{start + index}')
               for token, index in zip(tokens, slots)]
    return 'Template slot sources: ' + json.dumps(sources, ensure_ascii=False)


_RELEASE_LAYERS_CACHE_MODULES = (
    "release_inputs.py",
    "fixed_template_projection.py",
    "ast_schema.py",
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
    hasher.update(f"release-templates/v1|py{sys.version_info[0]}.{sys.version_info[1]}|src={source_digest}|".encode("ascii"))
    for name in _RELEASE_LAYERS_CACHE_MODULES:
        mod = pkg_dir / name
        if mod.is_file():
            hasher.update(name.encode("ascii"))
            hasher.update(hashlib.sha256(mod.read_bytes()).hexdigest().encode("ascii"))
    return hasher.hexdigest()


def _load_release_rows(
    root: Path, registry, *, cache_dir: Path | None = None, source_digest: str | None = None,
    source_index: dict | None = None, contexts: dict | None = None, migrated_rows: dict | None = None,
):
    root = Path(root)
    source_root = root.parent / 'localization' / 'source'

    use_cache = cache_dir is not None and bool(source_digest) and registry is not None
    cache_path = (Path(cache_dir) / "templates.pkl") if use_cache else None
    cache_tag = _release_layers_cache_tag(source_digest) if use_cache else ""
    old_files: dict = {}
    concat_cache = source_index.setdefault("concat", {}) if source_index is not None else ({} if use_cache else None)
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

    rows = {}
    routes = set()
    for route, path in _selected_files(root / TEMPLATE_DIRECTORY):
        routes.add(route)
        cache_key = (route, hashlib.sha256(path.read_bytes()).hexdigest()) if use_cache else None
        file_rows = old_files.get(cache_key)
        if file_rows is None:
            raw_rows = _read_csv_rows(path) if path.suffix.lower() == '.csv' else _read_json_rows(path)
            file_map = {}
            for raw in raw_rows:
                text = raw['translation']
                row = TranslationRow(route, raw['key'], raw['original'], text,
                                     raw.get('stage', 3 if text else 0), raw.get('context'))
                if row.exact_identity in file_map:
                    raise ValueError(f"duplicate translation identity: {route}::{row.key}")
                file_map[row.exact_identity] = row
            if registry is not None:
                _restore_body_context(file_map, source_root, documents, contexts, body_slots)
            file_rows = tuple(file_map.values())
            dirty = True
        if cache_key is not None:
            new_files[cache_key] = file_rows
        for row in file_rows:
            if row.exact_identity in rows:
                raise ValueError(f"duplicate translation identity: {route}::{row.key}")
            rows[row.exact_identity] = row
    if migrated_rows:
        for identity, (translation, stage) in migrated_rows.items():
            if identity[0] not in routes or stage < 0:
                continue
            row = rows.get(identity)
            migrated = TranslationRow(*identity, translation, stage, row.context if row is not None else None)
            if row is None or row.stage == 0 and not usable(row) and usable(migrated):
                rows[identity] = migrated
    if registry is not None:
        prev_concat_keys = set(concat_cache) if concat_cache is not None else set()
        missing = tuple(_missing_runtime_templates(registry, rows, source_root, concat_cache=concat_cache))
        if concat_cache is not None and set(concat_cache) != prev_concat_keys:
            dirty = True
        if missing:
            missing_routes = {row.relative_path for row in missing}
            if missing_routes - routes:
                raise ValueError('registered template is missing its translation route')
            rows.update((row.exact_identity, row) for row in missing)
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
    return rows, routes


def load_release_snapshot(
    root: Path, *, registry, excluded_route: str,
    cache_dir: Path | None = None, source_digest: str | None = None,
    source_index: dict | None = None, contexts: dict | None = None, migrated_rows: dict | None = None,
    digest: bool = True,
) -> TranslationSnapshot:
    rows, routes = _load_release_rows(
        root, registry, cache_dir=cache_dir, source_digest=source_digest,
        source_index=source_index, contexts=contexts, migrated_rows=migrated_rows,
    )
    return _snapshot((runtime_row(row) for row in rows.values() if row.relative_path != excluded_route),
                     routes - {excluded_route}, digest=digest)


def load_release_inputs(root: Path, *, registry=None) -> ReleaseInputs:
    rows, routes = _load_release_rows(root, registry)
    templates = _snapshot(rows.values(), routes)
    effective = _snapshot((runtime_row(row) for row in templates.rows), routes)
    review = release_review_only_rows(effective, registry) if registry is not None else ()
    return ReleaseInputs(templates, effective, review)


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
