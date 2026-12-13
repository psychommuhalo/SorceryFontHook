"""Bind and project fixed template literals at their exact source occurrences."""
from __future__ import annotations

import json
import re

from .core import TranslationSnapshot, _document_for, effective_text_stage
from .source_window_ir import SourceWindowIR
from .story_io import Change
from .structured_templates import _condition_boundary, _is_control_node, _recognized_node


_TOKEN = re.compile(r"⟦[^⟦⟧]+⟧")


def bind_fixed_templates(snapshot, registry, documents):
    """Bind source strings once; neither translation text nor adjacency proves ownership."""
    from .template_contracts import _body_root_source_window

    rows = {row.exact_identity: row for row in snapshot.rows}
    bindings, warnings = [], []
    for raw in registry.get('review_only_entries', []):
        identity = (raw['translation_file'], raw['key'], raw['original_sentinel']['value'])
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
            slots = {item['source_pointer']: item['token'] for item in sources}
            if len(slots) != len(sources):
                raise ValueError('duplicate slot source')
            tokens, segments, skeleton = [], [[]], ''
            for item in window.items:
                value, path = item.value, item.json_pointer
                if isinstance(value, str):
                    segment = dict(original=value)
                    if value.strip() and not re.fullmatch(r'(?:<br>)+', value):
                        segment['json_pointer'] = path
                    segments[-1].append(segment)
                    skeleton += value
                else:
                    recognized = (_recognized_node(value) or _condition_boundary(value) or
                        isinstance(value, dict) and 'buildingBlock' in value and set(value) <= {'buildingBlock', 'params'})
                    if path not in slots or not recognized or _is_control_node(value, tuple(path.split('/')[1:])):
                        raise ValueError('unbound or control source node: '+path)
                    token = slots[path]
                    tokens.append(token)
                    skeleton += token
                    segments.append([])
            if skeleton != row.original or tokens != _TOKEN.findall(row.original) or len(tokens) != len(slots):
                raise ValueError('source skeleton differs from template')
            bindings.append(dict(translation_file=row.relative_path, key=row.key,
                original_sentinel=raw['original_sentinel'], document=document,
                tokens=tokens, segments=segments))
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
        root = rows[(binding['translation_file'], binding['key'], binding['original_sentinel']['value'])]
        stage = effective_text_stage(root.translation, root.stage)
        if stage <= 0:
            continue
        tokens = _TOKEN.findall(root.translation)
        literals = _TOKEN.split(root.translation)
        if tokens != binding['tokens'] or any(char in ''.join(literals) for char in '⟦⟧'):
            if diagnostics is not None:
                diagnostics.append(dict(identity=root.exact_identity, reason='template token order or membership changed'))
            continue
        changes = []
        for text, segment in zip(literals, binding['segments']):
            planned = project_segment(text, segment)
            if planned is None:
                if diagnostics is not None:
                    diagnostics.append(dict(identity=root.exact_identity, reason='translated fixed span has no source literal or changed paragraph boundary'))
                break
            changes.extend(planned)
        else:
            projected.setdefault(binding['document'], []).extend(
                Change(item['json_pointer'], item['original'], text, stage)
                for item, text in changes
            )
    return {document: tuple(changes) for document, changes in projected.items()}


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
