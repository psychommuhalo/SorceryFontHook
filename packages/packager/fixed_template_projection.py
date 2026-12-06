"""Bind and project fixed template literals at their exact source occurrences."""
from __future__ import annotations

import json
import re
from dataclasses import replace

from .core import TranslationSnapshot, _document_for, _snapshot_digest, effective_text_stage
from .primitives import resolve_pointer
from .structured_templates import _condition_boundary, _is_control_node, _recognized_node


_TOKEN = re.compile(r"⟦[^⟦⟧]+⟧")


def bind_fixed_templates(snapshot, registry, documents):
    """Bind source strings once; neither translation text nor adjacency proves ownership."""
    from .template_contracts import _body_root_source_window

    entries = {}
    for entry in (*registry['entries'], *registry.get('template_owned', [])):
        if entry.get('target_kind', 'string') == 'string':
            key = (entry['translation_file'], entry['document'], entry['json_pointer'])
            entries.setdefault(key, []).append(entry)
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
            _, pointer, (begin, end), _ = source_identity
            document = _document_for(row.relative_path).id
            node = resolve_pointer(documents[document], pointer)
            if not isinstance(node, list) or not 0 <= begin < end <= len(node):
                raise ValueError('source window mismatch')
            sources = json.loads(context['Template slot sources'])
            slots = {item['source_pointer']: item['token'] for item in sources}
            if len(slots) != len(sources):
                raise ValueError('duplicate slot source')
            tokens, segments, skeleton = [], [[]], ''
            for index in range(begin, end):
                value, path = node[index], pointer+'/'+str(index)
                if isinstance(value, str):
                    carriers = entries.get((row.relative_path, document, path), [])
                    if not carriers and (not value.strip() or re.fullmatch(r'(?:<br>)+', value)):
                        segments[-1].append(dict(original=value))
                        skeleton += value
                        continue
                    if len(carriers) != 1 or carriers[0]['original_sentinel']['value'] != value:
                        raise ValueError('fixed source carrier is missing or ambiguous: '+path)
                    entry = carriers[0]
                    segments[-1].append(dict(translation_file=entry['translation_file'], key=entry['key'], original=value))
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
                if 'key' not in item:
                    continue
                identity = (item['translation_file'], item['key'], item['original'])
                owners.setdefault(identity, set()).add(index)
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


def project_fixed_templates(snapshot, registry, *, diagnostics=None):
    if not registry.get('fixed_templates'):
        return snapshot
    rows = {row.exact_identity: row for row in snapshot.rows}
    for binding in registry['fixed_templates']:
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
                    diagnostics.append(dict(identity=root.exact_identity, reason='translated fixed span has no source carrier or changed paragraph boundary'))
                break
            changes.extend(planned)
        else:
            for item, text in changes:
                identity = (item['translation_file'], item['key'], item['original'])
                rows[identity] = replace(rows[identity], translation=text, stage=stage)
    result = tuple(rows[row.exact_identity] for row in snapshot.rows)
    return TranslationSnapshot(result, snapshot.relative_paths, _snapshot_digest(result, snapshot.relative_paths))


def project_segment(text, segment):
    """Keep unaddressable source break markers; return an atomic carrier update."""
    changes, carriers = [], []
    for item in [*segment, dict(original='', end=True)]:
        if 'key' in item:
            carriers.append(item)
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
        if fragment and not carriers and not (not fragment.strip() and any(
                'key' not in part and part['original'] and not part['original'].strip() for part in segment)):
            return None
        changes.extend((carrier, fragment if index == 0 else '') for index, carrier in enumerate(carriers))
        carriers = []
        text = text[cut+len(constant):]
    return changes
