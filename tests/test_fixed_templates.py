import hashlib
import json
import unittest
from copy import deepcopy
from dataclasses import replace

from packages.packager.core import TranslationRow, TranslationSnapshot, _snapshot_digest
from packages.packager.fixed_template_projection import bind_fixed_templates, project_fixed_templates
from packages.packager.review_only import review_only_entry_for_row
from packages.packager.story_io import Change
from packages.packager.template_compiler import build_coverage_report


POINTER = '/stitches/test/content'
DOCUMENT = 's2-reference'


class FixedTemplateTests(unittest.TestCase):
    def test_stage_zero_space_projects_to_the_exact_literal(self):
        snapshot, _, _ = self.fixture()
        root = replace(snapshot.rows[0], original='Hello ', translation=' ', stage=0)
        snapshot = replace(snapshot, rows=(root,))
        binding = dict(translation_file=root.relative_path, key=root.key,
                       document=DOCUMENT, original_sentinel={'value': root.original}, tokens=[],
                       segments=[[dict(json_pointer=f'{POINTER}/0', original=root.original)]])
        projected = project_fixed_templates(snapshot, {'fixed_templates': [binding]})
        self.assertEqual(projected, {DOCUMENT: (Change(f'{POINTER}/0', 'Hello ', ' ', 1),)})
        self.assertEqual(root.stage, 0)

    def fixture(self):
        route = 'Sorcery2/Sorcery2.csv.json'
        pointer = POINTER
        source = {'stitches': {'test': {'content': ['Hello ', {'condition':'ok', 'then':['friend']}, ', welcome.', '<br><br>']}}}
        context = ('Source owner: s2\nSource pointer: '+pointer+'\nSource window: [0, 4]\nSource execution path: root\n'
            'Template slot sources: '+json.dumps([dict(token='⟦Person:01⟧', source_pointer=pointer+'/1')]))
        root = TranslationRow(route, 's2.stitches.test.content.0-4.root.__body_template__', 'Hello ⟦Person:01⟧, welcome.<br><br>',
            '你好，⟦Person:01⟧。欢迎！<br><br>', 3, context)
        rows = [root, TranslationRow(route,'prefix','Hello ','旧开头',3),
                TranslationRow(route,'tail',', welcome.','旧结尾',3),
                TranslationRow(route,'br','<br><br>','<br><br>',3),
                TranslationRow(route,'leaf','friend','朋友',3)]
        snapshot = TranslationSnapshot(tuple(rows), (route,), _snapshot_digest(rows, (route,)))
        entries = [dict(translation_file=route,key=r.key,document=DOCUMENT,json_pointer=pointer+'/'+str(n),
                   original_sentinel=dict(type='string',value=r.original,utf8_sha256=hashlib.sha256(r.original.encode()).hexdigest()),
                   target_kind='string') for n,r in zip((0,2,3,'1/then/0'),rows[1:])]
        registry = dict(entries=entries, template_owned=[], shadowed_entries=[], review_only_entries=[review_only_entry_for_row(root)],
                        counts={'review_only_rows':1})
        return snapshot, registry, {DOCUMENT: source}

    def test_projected_text_targets_only_fixed_literals(self):
        snapshot, registry, source = self.fixture()
        original_source = deepcopy(source)
        bound, warnings = bind_fixed_templates(snapshot, registry, source)
        self.assertEqual(project_fixed_templates(snapshot, bound), {DOCUMENT: (
            Change(f'{POINTER}/0', 'Hello ', '你好，', 3),
            Change(f'{POINTER}/2', ', welcome.', '。欢迎！', 3),
        )})
        self.assertEqual(source, original_source)
        self.assertEqual(warnings, [])
        self.assertEqual(len(bound['fixed_templates']), 1)
        self.assertEqual(bound['review_only_entries'], [])
        bound['shadowed'] = []
        self.assertTrue(build_coverage_report(snapshot.rows, bound)['valid'])

    def test_paragraph_marker_without_independent_row_is_retained_once(self):
        snapshot, registry, source = self.fixture()
        registry['entries'] = [e for e in registry['entries'] if e['key'] != 'br']
        bound, warnings = bind_fixed_templates(snapshot, registry, source)
        result = project_fixed_templates(snapshot, bound)[DOCUMENT]
        self.assertEqual(result[-1], Change(f'{POINTER}/2', ', welcome.', '。欢迎！', 3))
        self.assertNotIn(f'{POINTER}/3', {change.pointer for change in result})
        self.assertEqual(warnings, [])

    def test_invalid_template_or_unbound_control_keeps_fallback_atomically(self):
        snapshot, registry, source = self.fixture()
        bound, _ = bind_fixed_templates(snapshot, registry, source)
        bad = replace(snapshot, rows=(replace(snapshot.rows[0], translation='错误⟦Other:01⟧'), *snapshot.rows[1:]))
        self.assertEqual(project_fixed_templates(bad, bound), {})
        source['s2-reference']['stitches']['test']['content'][1] = {'divert':'elsewhere'}
        bound, warnings = bind_fixed_templates(snapshot, registry, source)
        self.assertEqual(bound['fixed_templates'], [])
        self.assertIn('control', warnings[0]['reason'])

    def test_source_spacing_without_row_does_not_disable_other_fixed_translation(self):
        snapshot, registry, source = self.fixture()
        source['s2-reference']['stitches']['test']['content'][3] = ' '
        registry['entries'] = [e for e in registry['entries'] if e['key'] != 'br']
        root = replace(snapshot.rows[0], original='Hello ⟦Person:01⟧, welcome. ', translation='你好，⟦Person:01⟧。欢迎！ ')
        snapshot = replace(snapshot, rows=(root, *snapshot.rows[1:]))
        registry['review_only_entries'] = [review_only_entry_for_row(root)]
        bound, warnings = bind_fixed_templates(snapshot, registry, source)
        result = project_fixed_templates(snapshot, bound)
        self.assertEqual(result[DOCUMENT][0], Change(f'{POINTER}/0', 'Hello ', '你好，', 3))
        self.assertEqual(warnings, [])

    def test_unaddressable_trailing_space_keeps_template_prefix_translation(self):
        snapshot, registry, source = self.fixture()
        source['s2-reference']['stitches']['test']['content'][2:] = [' ']
        root = replace(snapshot.rows[0], key='s2.stitches.test.content.0-3.root.__body_template__', original='Hello ⟦Person:01⟧ ', translation='你好，⟦Person:01⟧ ',
                       context=snapshot.rows[0].context.replace('[0, 4]', '[0, 3]'))
        snapshot = replace(snapshot, rows=(root, snapshot.rows[1], snapshot.rows[-1]))
        registry['entries'] = [e for e in registry['entries'] if e['key'] in ('prefix', 'leaf')]
        registry['review_only_entries'] = [review_only_entry_for_row(root)]
        bound, _ = bind_fixed_templates(snapshot, registry, source)
        self.assertEqual(project_fixed_templates(snapshot, bound), {
            DOCUMENT: (Change(f'{POINTER}/0', 'Hello ', '你好，', 3),),
        })

    def test_context_cannot_redirect_root_to_another_exact_occurrence(self):
        snapshot, registry, source = self.fixture()
        source['s2-reference']['stitches']['other'] = deepcopy(source['s2-reference']['stitches']['test'])
        for entry in registry['entries']:
            entry['json_pointer'] = entry['json_pointer'].replace('/test/', '/other/')
        snapshot = replace(snapshot, rows=(replace(snapshot.rows[0],
            context=snapshot.rows[0].context.replace('/test/', '/other/')), *snapshot.rows[1:]))
        bound, warnings = bind_fixed_templates(snapshot, registry, source)
        self.assertEqual(bound['fixed_templates'], [])
        self.assertIn('source identity', warnings[0]['reason'])
