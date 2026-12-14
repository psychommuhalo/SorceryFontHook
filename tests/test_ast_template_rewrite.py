import json
import tempfile
import unittest
from copy import deepcopy
from dataclasses import replace
from pathlib import Path

from packages.packager.core import TranslationRow, TranslationSnapshot
from packages.packager.document_render import _freeze_locale_sources, _render_registry_document
from packages.packager.fixed_template_projection import (
    apply_ast_template_rewrites,
    bind_fixed_templates,
    plan_body_window_rewrites,
    plan_concat_ast_rewrites,
    plan_template_rewrites,
    project_fixed_templates,
)
from packages.packager.review_only import review_only_entry_for_row


ROUTE = 'Sorcery2/Sorcery2.csv.json'
DOCUMENT = 's2-reference'
POINTER = '/stitches/test/content'
A = '⟦Anyone:01⟧'
B = '⟦TiredOfWaiting:02⟧'
S = '⟦ChangeWeaponToModifierOf:03⟧'


def snapshot(*rows):
    return TranslationSnapshot(rows, (ROUTE,), '')


def entry(row, pointer, *, kind='concat-layout', status='probe-required', reason=''):
    return dict(translation_file=row.relative_path, key=row.key, document=DOCUMENT,
                original_sentinel={'value': row.original}, json_pointer=pointer, target_kind=kind,
                backend_evidence={'status': status, 'reason': reason})


class AstTemplateRewriteTests(unittest.TestCase):
    def bind_body(self, values, original, translation, slots, *, start=0, end=None):
        end = len(values) if end is None else end
        context = (f'Source owner: s2\nSource pointer: {POINTER}\n'
                   f'Source window: [{start}, {end}]\nSource execution path: root\n'
                   'Template slot sources: ' + json.dumps([
                       dict(token=token, source_pointer=f'{POINTER}/{index}') for token, index in slots
                   ]))
        row = TranslationRow(ROUTE, f's2.stitches.test.content.{start}-{end}.root.__body_template__',
                             original, translation, 3, context)
        registry = {'review_only_entries': [review_only_entry_for_row(row)]}
        document = {'stitches': {'test': {'content': values}}}
        bound, warnings = bind_fixed_templates(snapshot(row), registry, {DOCUMENT: document})
        self.assertEqual(warnings, [])
        return row, document, bound['fixed_templates'][0]

    def test_nested_fight_arrays_rewrite_bottom_up(self):
        outer = TranslationRow(ROUTE, 'outer.__template__', f'Old {A} and {B}.', f'{B}与{A}。', 3)
        inner = TranslationRow(ROUTE, 'inner.__template__', f'Old {A}.', f'内层{A}。', 3)
        registry = {'entries': [entry(outer, '/situationContent'), entry(inner, '/situationContent/1/then')]}
        plans = plan_concat_ast_rewrites(snapshot(outer, inner), registry)[DOCUMENT]
        self.assertEqual([plan.pointer for plan in plans], ['/situationContent/1/then', '/situationContent'])
        slot_a = {'sequence': ['已译子叶']}
        slot_b = {'cycle': ['另一个已译子叶']}
        child = {'condition': 'ready', 'then': ['Old ', slot_a, '.']}
        document = {'situationContent': ['Old ', child, ' and ', slot_b, '.']}
        apply_ast_template_rewrites(document, plans, ())
        self.assertEqual(document['situationContent'], [slot_b, '与', child, '。'])
        self.assertEqual(child['then'], ['内层', slot_a, '。'])
        self.assertIs(child['then'][1], slot_a)

    def test_concat_runtime_evidence_and_invalid_translations(self):
        row = TranslationRow(ROUTE, 'outer.__template__', f'Old {A}.', f'译文{A}。', 3)
        runtime = entry(row, '/a', status='supported', reason='exact-runtime-content-path-evidence')
        preview = entry(row, '/b', status='supported', reason='preview-structurally-validated-fight-scene')
        self.assertEqual(list(plan_concat_ast_rewrites(snapshot(row), {'entries': [runtime, preview]})[DOCUMENT]),
                         list(plan_concat_ast_rewrites(snapshot(row), {'entries': [preview]})[DOCUMENT]))
        self.assertEqual(plan_concat_ast_rewrites(snapshot(row), {'entries': [runtime, preview]},
                                                  preview_templates=True), {})
        for translation in (f'{A}{A}', B, f'⟦错{A}', '译文⟧'):
            with self.subTest(translation=translation):
                diagnostics = []
                self.assertEqual(plan_concat_ast_rewrites(snapshot(replace(row, translation=translation)),
                                                           {'entries': [preview]}, diagnostics=diagnostics), {})
                self.assertEqual(diagnostics[0]['identity'], row.exact_identity)
        plans = plan_concat_ast_rewrites(snapshot(row), {'entries': [preview]})[DOCUMENT]
        document = {'b': ['Old ', {'sequence': [{'doFuncs': []}]}, '.']}
        original = deepcopy(document)
        apply_ast_template_rewrites(document, plans, ())
        self.assertEqual(document, original)

    def test_body_omits_pure_slot_and_adds_text_before_first_slot(self):
        first = {'sequence': ['Anyone']}
        second = {'sequence': ['累了']}
        row, document, binding = self.bind_body([first, second, 'Old<br><br>'], f'{A}{B}Old<br><br>',
                                                f'你{B}。<br>', [(A, 0), (B, 1)])
        registry = {'fixed_templates': [binding]}
        self.assertEqual(project_fixed_templates(snapshot(row), registry), {})
        self.assertEqual(plan_body_window_rewrites(snapshot(row), registry,
                                                  projected_identities={row.exact_identity}), {})
        plans = plan_body_window_rewrites(snapshot(row), registry)[DOCUMENT]
        apply_ast_template_rewrites(document, (), plans)
        self.assertEqual(document['stitches']['test']['content'], ['你', second, '。<br>'])

    def test_body_keeps_every_control_and_rejects_effect_reordering(self):
        leading = {'doFuncs': [{'func': 'before'}]}
        first = {'sequence': [{'flagName': 'marked'}]}
        anchored = {'doFuncs': [{'func': 'between'}]}
        middle = {'sequence': ['Anyone']}
        explicit = {'doFuncs': [{'func': 'ChangeWeaponToModifierOf'}]}
        row, document, binding = self.bind_body([leading, first, anchored, middle, explicit, 'After'],
                                                f'{A}{B}{S}After', f'你{A}{S}。', [(A, 1), (B, 3), (S, 4)])
        self.assertEqual([(slot['source_index'], slot['has_side_effect']) for slot in binding['slots']],
                         [(1, True), (3, False), (4, True)])
        self.assertEqual([node['after_slot_index'] for node in binding['silent_nodes']], [-1, 0])
        registry = {'fixed_templates': [binding]}
        for translation in (f'{S}{A}。', f'{A}。', f'{S}。'):
            with self.subTest(translation=translation):
                diagnostics = []
                self.assertEqual(plan_body_window_rewrites(snapshot(replace(row, translation=translation)), registry,
                                                           diagnostics=diagnostics), {})
                self.assertIn('side-effect', diagnostics[0]['reason'])
        apply_ast_template_rewrites(document, (), plan_body_window_rewrites(snapshot(row), registry)[DOCUMENT])
        self.assertEqual(document['stitches']['test']['content'], [leading, '你', first, anchored, explicit, '。'])

    def test_body_windows_rewrite_from_the_right(self):
        a = {'cycle': ['首槽']}
        b = {'cycle': ['尾槽']}
        values = [a, 'old', b, 'tail']
        first, document, left = self.bind_body(values, f'{A}old', f'最先{A}。', [(A, 0)], end=2)
        second, _, right = self.bind_body(values, f'{B}tail', f'最后{B}', [(B, 2)], start=2)
        plans = plan_body_window_rewrites(snapshot(first, second), {'fixed_templates': [left, right]})[DOCUMENT]
        self.assertEqual([plan.bounds for plan in plans], [(2, 4), (0, 2)])
        apply_ast_template_rewrites(document, (), plans)
        self.assertEqual(values, ['最先', a, '。', '最后', b])

    def test_frozen_and_live_renderers_emit_identical_rewritten_bytes(self):
        slot = {'cycle': ['Leaf']}
        row, document, binding = self.bind_body([slot, 'Old'], f'{A}Old', f'你{A}。', [(A, 0)])
        outer = TranslationRow(ROUTE, 'outer.__template__', f'Old {A} and {B}.', f'{B}与{A}。', 3)
        leaf = TranslationRow(ROUTE, 'leaf', 'Leaf', '译叶', 3)
        document['other'] = ['Old ', {'cycle': ['一']}, ' and ', {'cycle': ['二']}, '.']
        rows = snapshot(row, outer, leaf)
        registry = {
            'containers': [{'id': 'common', 'source_obb': 'common.obb', 'source_tree': 'common'}],
            'documents': [{'id': DOCUMENT, 'container': 'common', 'adapter': 'json', 'relative_path': 'document.json'}],
            'entries': [entry(outer, '/other'), entry(leaf, f'{POINTER}/0/cycle/0', kind='string')],
            'fixed_templates': [binding],
        }
        plans = plan_template_rewrites({row.exact_identity: row for row in rows.rows}, registry['entries'], [binding])
        self.assertEqual(plans, (plan_concat_ast_rewrites(rows, registry)[DOCUMENT],
                                 plan_body_window_rewrites(rows, registry)[DOCUMENT]))
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            path = root / 'common/document.json'
            path.parent.mkdir()
            path.write_text(json.dumps(document), encoding='utf-8')
            frozen = _freeze_locale_sources(registry, root, {})
            live = _render_registry_document(rows, registry, root, DOCUMENT)
            cached = _render_registry_document(rows, registry, root, DOCUMENT, render_source=frozen[DOCUMENT])
        self.assertEqual(live, cached)
        result = json.loads(live['locale/zh/common/document.json'])
        self.assertEqual(result['stitches']['test']['content'], ['你', {'cycle': ['译叶']}, '。'])
        self.assertEqual(result['other'], [{'cycle': ['二']}, '与', {'cycle': ['一']}, '。'])
