import json
from pathlib import Path
import unittest

from packages.packager.apply import apply_changes
from packages.packager.core import (
    ImportValidationError, TranslationRow, _document_for, _read_source_document,
    _resolve_row, canonical_pointer, resolve_pointer,
)
from packages.packager.review_only import validate_exact_identity
from packages.packager.story_io import Change


ROOT = Path(__file__).resolve().parents[1]
SOURCES = ROOT / 'localization/source'
ROUTES = (
    ('Sorcery1/map.csv.json', 149),
    ('Sorcery2/map.csv.json', 1),
    ('Sorcery1/Sorcery1_Localization.csv.json', 1),
    ('Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json', 45),
    ('Sorcery2/inventory_s2.csv.json', 3),
)


class MissingExtractionsTests(unittest.TestCase):
    def test_precise_pointer_checks_original_before_writing(self):
        for route, _ in ROUTES:
            with self.subTest(route=route):
                spec = _document_for(route.replace('.__ptpart-002-of-002', ''))
                row = TranslationRow(route, '/items/1/name', 'Order', '次序', 1)
                data = {'items': [{'name': 'Order'}, {'name': 'Order '}]}
                with self.assertRaisesRegex(ImportValidationError, 'original mismatch'):
                    _resolve_row(data, row, spec)

    def test_registered_literal_targets(self):
        registry = json.loads((ROOT / 'config/paratranz-registry.json').read_bytes())
        targets = {validate_exact_identity(e) for e in registry['entries']
                   if e['key'].startswith('/') and e['key'] == e['json_pointer']}
        fixed_literals = {(binding['translation_file'], item['json_pointer'])
                          for binding in registry['fixed_templates']
                          for segment in binding['segments'] for item in segment if 'json_pointer' in item}
        for route, count in ROUTES:
            with self.subTest(route=route):
                logical = route.replace('.__ptpart-002-of-002', '')
                rows = json.loads((ROOT / 'utf8/模版句' / route).read_bytes())
                rows = [row for row in rows if row['key'].startswith('/')]
                self.assertEqual(len(rows), count)
                self.assertEqual(len({row['key'] for row in rows}), count)
                for row in rows:
                    self.assertIn((logical, row['key'], row['original']), targets)
                    self.assertNotIn((logical, row['key']), fixed_literals)
                    if 'map.csv' in route:
                        self.assertRegex(row['key'], r'^/locations/[^/]+/descriptiveName$')
                        self.assertNotIn('context', row)
                    elif 'inventory' in route:
                        self.assertTrue(row['key'].startswith('/categories/clues/items/30/'))
                        self.assertNotIn('context', row)
                    else:
                        self.assertIn('buildingBlock', row['context'])
                        self.assertNotIn('剧情位置：', row['context'])

    @unittest.skipUnless((SOURCES / 's1_stub/map.json').is_file(), 'local game sources required')
    def test_all_new_literals_apply_to_their_own_source_occurrence(self):
        for route, count in ROUTES:
            with self.subTest(route=route):
                logical = route.replace('.__ptpart-002-of-002', '')
                spec = _document_for(logical)
                _, document = _read_source_document(SOURCES, spec)
                rows = json.loads((ROOT / 'utf8/模版句' / route).read_bytes())
                changes = []
                for record in rows:
                    if not record['key'].startswith('/'):
                        continue
                    row = TranslationRow(logical, record['key'], record['original'], f'译文{len(changes)}', 1)
                    pointer = canonical_pointer(_resolve_row(document, row, spec))
                    self.assertEqual(pointer, row.key)
                    changes.append(Change(pointer, row.original, row.translation, row.stage))
                self.assertEqual(len(changes), count)
                apply_changes(document, changes)
                for change in changes:
                    self.assertEqual(resolve_pointer(document, change.pointer), change.translation)
                if 'inventory' in route:
                    self.assertEqual(resolve_pointer(document, '/categories/clues/items/29/name'),
                                     'The Order of the Lines')
