"""Bind and project fixed template literals at their exact source occurrences."""
from __future__ import annotations

import json
import re
from collections import defaultdict
from dataclasses import dataclass

from .core import TranslationSnapshot, _document_for, effective_text_stage
from .primitives import ExactIdentity, ImportValidationError, resolve_pointer
from .source_window_ir import SourceWindowIR
from .story_io import Change
from .structured_templates import _condition_boundary, _is_control_node, _is_pure, _recognized_node


_TOKEN = re.compile(r"⟦[^⟦⟧]+⟧")
_EXITS = frozenset({'divert', 'action', 'option', 'linkPath'})
_SIDE_EFFECTS = _EXITS | {'doFuncs', 'flagName', 'set'}


def _has_keys(value, keys):
    if isinstance(value, dict):
        return not keys.isdisjoint(value) or any(_has_keys(child, keys) for child in value.values())
    if isinstance(value, list):
        return any(_has_keys(child, keys) for child in value)
    return False


def _has_string(value):
    if isinstance(value, dict):
        return any(_has_string(child) for child in value.values())
    if isinstance(value, list):
        return any(_has_string(child) for child in value)
    return isinstance(value, str)


def _is_silent_control_node(node):
    return isinstance(node, dict) and (
        set(node) == {'doFuncs'}
        or (_condition_boundary(node) and not _has_string(node) and not _has_keys(node, _EXITS))
    )


def _is_body_slot(value, pointer):
    return _is_silent_control_node(value) or (
        (_recognized_node(value) or _condition_boundary(value) or (
            isinstance(value, dict) and 'buildingBlock' in value and set(value) <= {'buildingBlock', 'params'}
        )) and not _is_control_node(value, tuple(pointer.split('/')[1:]))
    )


def _identity(entry) -> ExactIdentity:
    return entry['translation_file'], entry['key'], entry['original_sentinel']['value']


def _diagnose(diagnostics, identity, reason):
    if diagnostics is not None:
        diagnostics.append(dict(identity=identity, reason=reason))


def bind_fixed_templates(snapshot, registry, documents):
    """Bind source strings once; neither translation text nor adjacency proves ownership."""
    from .template_contracts import _body_root_source_window

    rows = {row.exact_identity: row for row in snapshot.rows}
    bindings, warnings = [], []
    for raw in registry.get('review_only_entries', []):
        identity = _identity(raw)
        row = rows[identity]
        try:
            context = dict(line.split(': ', 1) for line in (row.context or '').splitlines() if ': ' in line)
            source_identity = _body_root_source_window(row)
            if source_identity is None:
                raise ValueError('template key/context source identity mismatch')
            _, pointer, bounds, _ = source_identity
            document = _document_for(row.relative_path).id
            window = SourceWindowIR.from_document(documents[document], pointer, bounds)
            sources = json.loads(context['Template slot sources'])
            slot_sources = {item['source_pointer']: item['token'] for item in sources}
            if len(slot_sources) != len(sources):
                raise ValueError('duplicate slot source')
            tokens, segments, skeleton = [], [[]], ''
            slots, silent_nodes = [], []
            for item in window.items:
                value, path = item.value, item.json_pointer
                if isinstance(value, str):
                    segment = dict(original=value)
                    if value.strip() and not re.fullmatch(r'(?:<br>)+', value):
                        segment['json_pointer'] = path
                    segments[-1].append(segment)
                    skeleton += value
                else:
                    if path not in slot_sources and _is_silent_control_node(value):
                        silent_nodes.append(dict(source_pointer=path, source_index=item.index,
                                                 after_slot_index=len(slots) - 1))
                        continue
                    if path not in slot_sources or not _is_body_slot(value, path):
                        raise ValueError('unbound or control source node: '+path)
                    token = slot_sources[path]
                    tokens.append(token)
                    slots.append(dict(token=token, source_pointer=path, source_index=item.index,
                                      has_side_effect=_has_keys(value, _SIDE_EFFECTS)))
                    skeleton += token
                    segments.append([])
            if skeleton != row.original or tokens != _TOKEN.findall(row.original) or len(tokens) != len(slot_sources):
                raise ValueError('source skeleton differs from template')
            bindings.append(dict(translation_file=row.relative_path, key=row.key,
                original_sentinel=raw['original_sentinel'], document=document,
                tokens=tokens, segments=segments, pointer=pointer, bounds=list(bounds),
                slots=slots, silent_nodes=silent_nodes))
        except (KeyError, ValueError, TypeError, IndexError) as error:
            warnings.append(dict(identity=identity, reason=str(error)))
    owners = {}
    for index, binding in enumerate(bindings):
        for segment in binding['segments']:
            for item in segment:
                if 'json_pointer' in item:
                    target = binding['document'], item['json_pointer']
                    owners.setdefault(target, set()).add(index)
    conflicts = {index for values in owners.values() if len(values) > 1 for index in values}
    for index in sorted(conflicts):
        binding = bindings[index]
        warnings.append(dict(identity=(binding['translation_file'], binding['key'], binding['original_sentinel']['value']),
                             reason='overlapping fixed ownership'))
    bindings = [binding for index, binding in enumerate(bindings) if index not in conflicts]
    bound = {(item['translation_file'], item['key'], item['original_sentinel']['value']) for item in bindings}
    result = dict(registry, fixed_templates=bindings,
        review_only_entries=[item for item in registry.get('review_only_entries', [])
            if (item['translation_file'], item['key'], item['original_sentinel']['value']) not in bound])
    result['counts'] = dict(registry.get('counts', {}), review_only_rows=len(result['review_only_entries']))
    return result, warnings


def project_fixed_templates(
    snapshot: TranslationSnapshot, registry, *, diagnostics=None,
) -> dict[str, tuple[Change, ...]]:
    """Plan atomic fixed-literal writes grouped by source document ID."""
    projected: dict[str, list[Change]] = {}
    rows = {row.exact_identity: row for row in snapshot.rows}
    for binding in registry.get('fixed_templates', ()):
        root = rows[_identity(binding)]
        stage = effective_text_stage(root.translation, root.stage)
        if stage <= 0:
            continue
        changes = _project_literals(root, binding, diagnostics)
        if changes is not None:
            projected.setdefault(binding['document'], []).extend(
                Change(item['json_pointer'], item['original'], text, stage)
                for item, text in changes
            )
    return {document: tuple(changes) for document, changes in projected.items()}


def _project_literals(row, binding, diagnostics=None):
    tokens = _TOKEN.findall(row.translation)
    literals = _TOKEN.split(row.translation)
    if tokens != binding['tokens'] or any('⟦' in text or '⟧' in text for text in literals):
        _diagnose(diagnostics, row.exact_identity, 'template token order or membership changed')
        return None
    changes = []
    for text, segment in zip(literals, binding['segments']):
        planned = project_segment(text, segment)
        if planned is None:
            _diagnose(diagnostics, row.exact_identity,
                      'translated fixed span has no source literal or changed paragraph boundary')
            return None
        changes.extend(planned)
    return changes


@dataclass(frozen=True)
class ConcatRewrite:
    pointer: str
    orig_tokens: tuple[str, ...]
    parts: tuple[str | int, ...]


@dataclass(frozen=True)
class BodyRewrite:
    pointer: str
    bounds: tuple[int, int]
    source_indices: tuple[int, ...]
    parts: tuple[str | int, ...]


def _rewrite_text(row, original_tokens, diagnostics):
    tokens = _TOKEN.findall(row.translation)
    literals = _TOKEN.split(row.translation)
    if (len(tokens) != len(set(tokens)) or not set(tokens).issubset(original_tokens)
            or any('⟦' in text or '⟧' in text for text in literals)):
        _diagnose(diagnostics, row.exact_identity, 'unknown, repeated or malformed template token')
        return None
    return tokens, literals


def _concat_rewrites(rows, entries, preview_templates, diagnostics):
    for entry in entries:
        if entry.get('target_kind') != 'concat-layout':
            continue
        evidence = entry.get('backend_evidence', {})
        if evidence.get('status') == 'supported' and (
                preview_templates or evidence.get('reason') != 'preview-structurally-validated-fight-scene'):
            continue
        row = rows[_identity(entry)]
        if not row.translation or effective_text_stage(row.translation, row.stage) <= 0:
            continue
        original_tokens = tuple(_TOKEN.findall(row.original))
        text = _rewrite_text(row, original_tokens, diagnostics)
        if text is None:
            continue
        tokens, literals = text
        indices = {token: index for index, token in enumerate(original_tokens)}
        parts = [literals[0]]
        for token, literal in zip(tokens, literals[1:]):
            parts.extend((indices[token], literal))
        yield entry['document'], ConcatRewrite(entry['json_pointer'], original_tokens, tuple(parts))


def _body_rewrites(rows, bindings, projected_identities, diagnostics):
    for binding in bindings:
        identity = _identity(binding)
        if identity in projected_identities or 'slots' not in binding:
            continue
        row = rows[identity]
        if not row.translation or effective_text_stage(row.translation, row.stage) <= 0:
            continue
        if _project_literals(row, binding) is not None:
            continue
        text = _rewrite_text(row, binding['tokens'], diagnostics)
        if text is None:
            continue
        tokens, literals = text
        slots = binding['slots']
        retained = set(tokens)
        anchors = defaultdict(list)
        for node in binding['silent_nodes']:
            index = node['after_slot_index']
            while index >= 0 and slots[index]['token'] not in retained:
                index -= 1
            anchor = slots[index]['token'] if index >= 0 else None
            anchors[anchor].append(node['source_index'])

        indices = {slot['token']: slot['source_index'] for slot in slots}
        effects = {slot['source_index'] for slot in slots if slot['has_side_effect']}
        effects.update(node['source_index'] for node in binding['silent_nodes'])
        parts = [*anchors[None], literals[0]]
        for token, literal in zip(tokens, literals[1:]):
            parts.extend((indices[token], *anchors[token], literal))
        if [part for part in parts if part in effects] != sorted(effects):
            _diagnose(diagnostics, identity, 'template removed or reordered a side-effect node')
            continue
        start, end = binding['bounds']
        source_indices = tuple(sorted(set(indices.values()) | effects))
        yield binding['document'], BodyRewrite(binding['pointer'], (start, end), source_indices, tuple(parts))


def _concat_order(plan):
    return -plan.pointer.count('/')


def _body_order(plan):
    return _concat_order(plan), -plan.bounds[0]


def _group_plans(plans, order):
    grouped = defaultdict(list)
    for document, plan in plans:
        grouped[document].append(plan)
    return {document: sorted(plans, key=order) for document, plans in grouped.items()}


def plan_concat_ast_rewrites(snapshot, registry, *, diagnostics=None, preview_templates=False):
    """Plan compile-time replacements for concat layouts outside runtime publication."""
    rows = {row.exact_identity: row for row in snapshot.rows}
    return _group_plans(_concat_rewrites(rows, registry.get('entries', ()), preview_templates, diagnostics),
                        _concat_order)


def plan_body_window_rewrites(snapshot, registry, *, projected_identities=frozenset(), diagnostics=None):
    """Plan body slice replacements for approved rows without an in-place projection."""
    rows = {row.exact_identity: row for row in snapshot.rows}
    return _group_plans(_body_rewrites(rows, registry.get('fixed_templates', ()), projected_identities, diagnostics),
                        _body_order)


def plan_template_rewrites(rows, entries, bindings, *, preview_templates=False, diagnostics=None):
    """Return the concat and body plans for a single document's renderer."""
    concat = sorted((plan for _, plan in _concat_rewrites(rows, entries, preview_templates, diagnostics)),
                    key=_concat_order)
    body = sorted((plan for _, plan in _body_rewrites(rows, bindings, frozenset(), diagnostics)),
                  key=_body_order)
    return concat, body


def _rewrite_target(document, pointer):
    try:
        target = resolve_pointer(document, pointer)
    except ImportValidationError:
        return None
    return target if isinstance(target, list) else None


def _rebuilt_parts(parts, values):
    return [values[part] if isinstance(part, int) else part for part in parts if part != '']


def apply_ast_template_rewrites(document, concat_plans, body_plans):
    """Replace source arrays after leaf writes, preserving the translated child objects."""
    # Resolve both kinds before changing any array indices. Parent rewrites
    # retain the same child objects even when a slot moves to a new index.
    body_targets = [(plan, _rewrite_target(document, plan.pointer)) for plan in body_plans]
    concat_targets = [(plan, _rewrite_target(document, plan.pointer)) for plan in concat_plans]
    replaced_arrays = set()
    for plan, target in concat_targets:
        if target is None or not _is_pure(target) or _has_keys(target, _SIDE_EFFECTS):
            continue
        slots = [value for value in target if not isinstance(value, str)]
        if len(slots) != len(plan.orig_tokens):
            continue
        target[:] = _rebuilt_parts(plan.parts, slots)
        replaced_arrays.add(id(target))
    for plan, target in body_targets:
        if target is None or id(target) in replaced_arrays:
            continue
        start, end = plan.bounds
        if end > len(target):
            continue
        nodes = {index: target[index] for index in range(start, end) if not isinstance(target[index], str)}
        if tuple(nodes) == plan.source_indices:
            target[start:end] = _rebuilt_parts(plan.parts, nodes)


def project_segment(text, segment):
    """Keep source break markers while assigning text to literal pointers."""
    changes, literals = [], []
    for item in [*segment, dict(original='', end=True)]:
        if 'json_pointer' in item:
            literals.append(item)
            continue
        constant = item['original']
        if item.get('end'):
            cut = len(text)
        elif not constant.strip():
            continue
        else:
            cut = text.find(constant)
            if cut < 0:
                return None
        fragment = text[:cut]
        if fragment and not literals and not (not fragment.strip() and any(
                'json_pointer' not in part and part['original'] and not part['original'].strip() for part in segment)):
            return None
        changes.extend((literal, fragment if index == 0 else '') for index, literal in enumerate(literals))
        literals = []
        text = text[cut+len(constant):]
    return changes
