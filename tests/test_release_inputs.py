import hashlib
import json
import tempfile
import unittest
from pathlib import Path

from packages.packager import release_inputs


class ReleaseInputsTests(unittest.TestCase):
    def test_overlay_zip_roundtrips_raw_pak_with_standard_zip_methods(self):
        from zipfile import ZIP_DEFLATED, ZIP_STORED, ZipFile
        from packages.packager.locale_pak import build_locale_pak, read_locale_pak
        from packages.packager.release_lock import write_locale_zip

        entries = {"s1/story.json": b"story" * 1000, "runtime-layouts.rlb": b"RLB01"}
        pak = build_locale_pak(entries, all_raw=True)
        self.assertIn(entries["s1/story.json"], pak)
        files = {"localization/locale.sfhpak": pak, "update.manifest.json": b"{}"}
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "update.zip"
            write_locale_zip(files, output)
            with ZipFile(output) as archive:
                self.assertEqual(set(archive.namelist()), set(files))
                self.assertTrue(all(i.compress_type in (ZIP_STORED, ZIP_DEFLATED)
                                    for i in archive.infolist()))
                self.assertEqual(read_locale_pak(archive.read("localization/locale.sfhpak")), entries)

    def test_release_closure_and_lock_use_the_selected_shards(self):
        from packages.packager.validate_release_localization import validate_release_localization
        from packages.packager.release_lock import release_localization_identity
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            row = dict(key='a', original='A', translation='模板', stage=0)
            self.write(root, '模版句', 'main.__ptpart-1-of-2.json', [row])
            self.write(root, '模版句', 'main.__ptpart-2-of-2.json', [])
            self.write(root, '模版句', 'main.__ptpart-1-of-3.json', [dict(row, translation='旧译文')])
            registry = root / 'registry.txt'
            registry.write_text(json.dumps(dict(translation_paths=['main.json'],
                entries=[dict(translation_file='main.json', key='a',
                              original_sentinel=dict(type='string', value='A',
                                utf8_sha256=hashlib.sha256(b'A').hexdigest()))],
                template_owned=[], shadowed_entries=[])), encoding='utf-8')
            validate_release_localization(root, registry)
            before = release_localization_identity(root, registry)
            self.assertEqual(before.paths, ('main.json',))
            self.write(root, '模版句', 'main.__ptpart-1-of-3.json', [dict(row, translation='旧分片改动')])
            self.assertEqual(before, release_localization_identity(root, registry))
            self.write(root, '模版句', 'main.__ptpart-1-of-2.json', [dict(row, translation='新译文')])
            self.assertNotEqual(before.digest, release_localization_identity(root, registry).digest)

    def write(self, root, folder, name, rows):
        path = root / folder / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(rows, ensure_ascii=False), encoding='utf-8')

    def test_single_template_tree_preserves_exact_rows_and_merged_shard_name(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            template = [dict(key='same', original='Same', translation='模板译文', stage=3),
                        dict(key='empty', original='Empty', translation='', stage=0),
                        dict(key='delete', original='Delete', translation='', stage=3),
                        dict(key='same', original='Different', translation='另一出现', stage=1)]
            self.write(root, '模版句', 'S2/main.csv.__ptpart-1-of-2.json', template[:2])
            self.write(root, '模版句', 'S2/main.csv.__ptpart-2-of-2.json', template[2:])
            result = release_inputs.load_release_inputs(root)
            rows = {(r.key, r.original): r for r in result.effective.rows}
            self.assertEqual(result.effective.relative_paths, ('S2/main.csv.json',))
            self.assertEqual(rows['same', 'Same'].translation, '模板译文')
            self.assertEqual(rows['same', 'Different'].translation, '另一出现')
            self.assertEqual((rows['empty', 'Empty'].translation, rows['empty', 'Empty'].stage), ('', 0))
            self.assertEqual(rows['delete', 'Delete'].translation, '')
            self.assertEqual(rows['delete', 'Delete'].stage, 3)
            self.assertEqual(len(result.templates.rows), 4)

    def test_duplicate_occurrence_across_surviving_parts_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            row = [dict(key='a', original='A', translation='甲', stage=1)]
            for n in (1, 2):
                self.write(root, '模版句', f'main.csv.__ptpart-00{n}-of-002.json', row)
            with self.assertRaisesRegex(ValueError, 'duplicate.*identity'):
                release_inputs.load_release_inputs(root)

    def test_release_snapshot_excludes_native_ui_and_preserves_effective_rows(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            row = dict(key='a', original='A', translation='甲', stage=0)
            self.write(root, '模版句', 'main.json', [row])
            self.write(root, '模版句', 'common/native_ui.json', [row])
            effective = release_inputs.load_release_inputs(root, registry={}).effective
            snapshot = release_inputs.load_release_snapshot(
                root, registry={}, excluded_route='common/native_ui.json')
            self.assertEqual(snapshot.relative_paths, ('main.json',))
            self.assertEqual(snapshot.rows, tuple(r for r in effective.rows if r.relative_path == 'main.json'))
            self.assertEqual(snapshot.canonical_sha256,
                             release_inputs._snapshot_digest(snapshot.rows, snapshot.relative_paths))

    def test_only_complete_shard_set_is_read(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            row = dict(key='a', original='A', translation='新版甲', stage=3)
            prefix = 'S2/main.csv.__ptpart-'
            self.write(root, '模版句', prefix + '001-of-002.json', [row])
            self.write(root, '模版句', prefix + '002-of-002.json', [dict(row, key='b')])
            self.write(root, '模版句', prefix + '001-of-003.json', [dict(row, translation='旧版甲'),
                                                                     dict(row, key='obsolete')])
            loaded = release_inputs.load_release_inputs(root)
            self.assertEqual(loaded.templates.relative_paths, ('S2/main.csv.json',))
            self.assertEqual([(entry.key, entry.translation) for entry in loaded.templates.rows],
                             [('a', '新版甲'), ('b', '新版甲')])
            self.assertEqual(loaded.templates.rows, loaded.effective.rows)

    def test_ambiguous_and_invalid_shards_are_rejected(self):
        cases = [
            (('1-of-1', '1-of-2', '2-of-2'), '2 complete sets'),
            (('1-of-2', '2-of-3'), '0 complete sets'),
            (('1-of-1', '01-of-3', '1-of-3'), 'duplicate shard index'),
            (('1-of-1', '4-of-3'), 'invalid shard index'),
        ]
        for parts, error in cases:
            with self.subTest(parts=parts), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                for part in parts:
                    self.write(root, '模版句', f'main.csv.__ptpart-{part}.json', [])
                with self.assertRaisesRegex(ValueError, error):
                    release_inputs.load_release_inputs(root)

    def test_ordinary_and_sharded_route_collision_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write(root, '模版句', 'main.csv.json', [])
            self.write(root, '模版句', 'main.csv.__ptpart-001-of-003.json', [])
            with self.assertRaisesRegex(ValueError, 'duplicate canonical translation route'):
                release_inputs.load_release_inputs(root)

    def test_positive_draft_value_is_used_without_changing_packaged_stage(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write(root, '模版句', 'main.csv.json', [
                dict(key='a', original='A', translation='新模板译文', stage=0)])
            result = release_inputs.load_release_inputs(root)
            self.assertEqual(result.templates.rows[0].stage, 0)
            self.assertEqual((result.effective.rows[0].translation, result.effective.rows[0].stage),
                             ('新模板译文', 1))

    def test_dynamic_template_stages_reach_compiler(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            dynamic = 'fight.content.__template__'
            branch = '__branch_flush_v1__.' + 'a' * 64 + '.__template__'
            row = dict(key=dynamic, original='A', translation='模板草稿', stage=0)
            body = 'fight.content.__body_template__'
            postpositive = 'fight.content.__postpositive_template__'
            self.write(root, '模版句', 'main.csv.json', [row, dict(row, key=branch, translation='分支草稿'),
                                                       dict(row, key=body), dict(row, key=postpositive)])
            result = release_inputs.load_release_inputs(root)
            self.assertEqual({entry.key: (entry.translation, entry.stage) for entry in result.effective.rows},
                             {dynamic: ('模板草稿', 0), branch: ('分支草稿', 0),
                              body: ('模板草稿', 1), postpositive: ('模板草稿', 1)})

    def test_registry_fills_exact_missing_live_templates_in_editable_and_effective_views(self):
        from packages.packager.registry_v3 import _sentinel
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            root = project / 'utf8'
            route = 'Sorcery1/FightScenes/assassin_extract.csv.json'
            source = project / 'localization/source/s1/FightScenes/assassin.json'
            source.parent.mkdir(parents=True)
            source.write_text(json.dumps({'content': [{'tag': ['name']}, ' first']}), encoding='utf-8')
            concat = 'Sorcery1.assassin.content.__template__'
            branch = '__branch_flush_v1__.' + 'a' * 64 + '.__template__'
            leaf = dict(key='leaf', original='original', translation='旧译', stage=-1)
            prior = dict(key=branch, original='prior', translation='已有译文', stage=0)
            self.write(root, '模版句', route, [leaf, prior])
            registry = {'entries': [dict(translation_file=route, key=key, target_kind=kind,
                                         original_sentinel=_sentinel(original)) for key, original, kind in (
                (branch, 'new', 'branch-flush-layout'), (branch, 'prior', 'branch-flush-layout'),
                (concat, '⟦Name:01⟧ first', 'concat-layout'), (concat, 'retired', 'concat-layout'),
                ('unrelated', 'absent', 'string'))]}
            normalized = release_inputs.load_release_inputs(root, registry=registry)
            expected = {(branch, 'new', '', 0), (concat, '⟦Name:01⟧ first', '', 0),
                        ('leaf', 'original', '旧译', -1), (branch, 'prior', '已有译文', 0)}
            def values(snapshot):
                return {(row.key, row.original, row.translation, row.stage) for row in snapshot.rows}
            self.assertEqual(values(normalized.templates), expected)
            self.assertEqual(values(normalized.effective), expected)
            self.assertEqual(json.loads((root / '模版句' / route).read_text(encoding='utf-8')), [leaf, prior])

    def test_review_rows_include_clipped_body_window_but_keep_ordinary_long_keys(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            prefix = 's2.buildingBlocks.person.' + '0.otherwise.' * 15 + '0.then.0-3.'
            key = (prefix + 'root' + '-otherwise' * 15 + '-then.__body_template__')[:255]
            self.assertEqual(len(key), 255)
            original = '⟦Article:01⟧ name'
            row = dict(key=key, original=original, translation='⟦Article:01⟧名字', stage=3)
            self.write(root, '模版句', 'Sorcery2/Sorcery2.csv.json', [row, dict(row, key=key[:-1] + 'x')])
            loaded = release_inputs.load_release_inputs(root, registry={})
            self.assertEqual([(entry.key, entry.translation) for entry in loaded.review_only_rows],
                             [(key, row['translation'])])
            self.assertEqual(len(loaded.effective.rows), 2)

    def test_body_context_uses_exact_source_window_and_preserves_player_text(self):
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            root = project / 'utf8'
            route = 'Sorcery1/Sorcery1_Localization.csv.json'
            source = project / 'localization/source/s1_stub/Sorcery1Reference.json'
            source.parent.mkdir(parents=True)
            source.write_text(json.dumps({'stitches': {'intro': {'content': [
                'Look, ', {'buildingBlock': 'name'}, '!']}}}), encoding='utf-8')
            row = dict(key='s1.stitches.intro.content.0-3.root.__body_template__',
                       original='Look, ⟦Name:01⟧!', translation='⟦Name:01⟧，快看！', stage=0,
                       context='上文：\n下文：')
            rows = [row, dict(row, original='Look, ⟦Wrong:01⟧!'),
                    dict(row, original='Look, ⟦Name:01⟧.')]
            self.write(root, '模版句', route, rows)
            normalized = release_inputs.load_release_inputs(root, registry={})
            for entry in normalized.templates.rows:
                if entry.original in (row['original'], 'Look, ⟦Wrong:01⟧!'):
                    token = '⟦Name:01⟧' if entry.original == row['original'] else '⟦Wrong:01⟧'
                    self.assertEqual((entry.translation, entry.stage), (row['translation'], 0))
                    prefix, sources = entry.context.split('\nTemplate slot sources: ')
                    self.assertEqual(prefix, row['context'])
                    self.assertEqual(json.loads(sources), [dict(token=token,
                                     source_pointer='/stitches/intro/content/1')])
                    self.assertEqual(next(item.context for item in normalized.effective.rows
                                          if item.exact_identity == entry.exact_identity), entry.context)
                else:
                    self.assertEqual(entry.original, 'Look, ⟦Name:01⟧.')
                    self.assertEqual(entry.context, row['context'])
            self.assertEqual(json.loads((root / '模版句' / route).read_text(encoding='utf-8')), rows)

    def test_json_source_preserves_paratranz_double_json_route(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write(root, '模版句', 'S1/trans.json.json', [
                dict(key='a', original='A', translation='甲', stage=3)])
            result = release_inputs.load_release_inputs(root)
            self.assertEqual(result.effective.relative_paths, ('S1/trans.json.json',))
            self.assertEqual(result.effective.rows[0].translation, '甲')

    def test_stripped_body_hints_are_restored_only_for_the_exact_row(self):
        from packages.packager.template_contracts import _body_root_source_window

        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            root = project / 'utf8'
            route = 'Sorcery1/Sorcery1_Localization.csv.json'
            key = 's1.stitches.stitches.intro.content.content.0-3.root.__body_template__'
            source = project / 'localization/source/s1_stub/Sorcery1Reference.json'
            source.parent.mkdir(parents=True)
            source.write_text(json.dumps({'stitches': {'intro': {'content': [
                'Look, ', {'buildingBlock': 'name'}, '!']}}}), encoding='utf-8')
            original = 'Look, ⟦Name:01⟧!'
            context = '\n'.join((
                '上文：阅读注释',
                'Source owner: s1',
                'Source pointer: /stitches/intro/content',
                'Source window: [0, 3]',
                'Source execution path: root',
                'Template slot sources: [{"token":"⟦Name:01⟧","source_pointer":"/stitches/intro/content/1"}]',
            ))
            fixed = dict(key=key, original=original, translation='旧译文', stage=5, context=context)
            self.write(project, 'fixed', route, [fixed])
            compact = dict(key=key, original=original, translation='新译文', stage=3)
            self.write(root, '模版句', route, [compact, dict(compact, original='Other')])
            contexts, migrated_rows = release_inputs.load_template_context(project / 'fixed', {})
            self.assertEqual(migrated_rows, {})
            snapshot = release_inputs.load_release_snapshot(
                root, registry={}, excluded_route='native.json',
                contexts=contexts,
            )
            rows = {row.original: row for row in snapshot.rows}
            restored = rows[original]
            self.assertEqual((restored.translation, restored.stage), ('新译文', 3))
            self.assertEqual(_body_root_source_window(restored), ('s1', '/stitches/intro/content', (0, 3), 'root'))
            self.assertNotIn('阅读注释', restored.context)
            self.assertIsNone(rows['Other'].context)

    def test_online_templates_restore_only_marked_exact_occurrences(self):
        from packages.packager.registry_v3 import _sentinel

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            route = 'S2/story.json'
            local_cases = (
                ('fill', 'Fill', '回填', 3),
                ('add', 'Add', '补入', 3),
                ('required', 'Required', '', 0),
                ('draft', 'Draft', '旧草稿', 3),
                ('negative', 'Negative', '旧负阶段', 3),
                ('empty', 'Empty', '旧译文', 3),
                ('space', 'Space', '旧空格', 3),
                ('same', 'Same', '旧同文', 3),
                ('unmarked', 'Unmarked', '其他本地译文', 3),
            )
            self.write(root, 'local', 'S2/story.__ptpart-1-of-2.json', [
                dict(key=key, original=original, translation=text, stage=stage, context='本地注释')
                for key, original, text, stage in local_cases[:4]])
            self.write(root, 'local', 'S2/story.__ptpart-2-of-2.json', [
                dict(key=key, original=original, translation=text, stage=stage)
                for key, original, text, stage in local_cases[4:]])
            online_cases = (
                ('fill', 'Fill', '', 0),
                ('fill', 'Another occurrence', '', 0),
                ('draft', 'Draft', '线上草稿', 0),
                ('negative', 'Negative', '', -1),
                ('empty', 'Empty', '', 3),
                ('space', 'Space', ' ', 0),
                ('same', 'Same', 'Same', 2),
                ('unmarked', 'Unmarked', '', 0),
            )
            self.write(root, '模版句', route, [
                dict(key=key, original=original, translation=text, stage=stage, context='线上注释')
                for key, original, text, stage in online_cases])
            self.write(root, '模版句', 'S1/story.json', [
                dict(key='fill', original='Fill', translation='', stage=0)])

            marked = [dict(translation_file=route, key=key, original_sentinel=_sentinel(original),
                           migrated_from_legacy=True) for key, original, _, _ in local_cases[:-1]]
            registry = dict(entries=marked[:5], template_owned=marked[5:])
            contexts, migrated_rows = release_inputs.load_template_context(root / 'local', registry)
            self.assertEqual(len(migrated_rows), 8)
            for use_migration in (True, False):
                with self.subTest(use_migration=use_migration):
                    snapshot = release_inputs.load_release_snapshot(
                        root, registry=registry, excluded_route='native.json',
                        cache_dir=root / 'cache', source_digest='source', contexts=contexts,
                        migrated_rows=migrated_rows if use_migration else None,
                    )
                    rows = {row.exact_identity: row for row in snapshot.rows}
                    expected = {(route, key, original): (text, stage) for key, original, text, stage in online_cases}
                    expected[route, 'draft', 'Draft'] = ('线上草稿', 1)
                    expected[route, 'space', 'Space'] = (' ', 1)
                    expected['S1/story.json', 'fill', 'Fill'] = ('', 0)
                    if use_migration:
                        expected[route, 'fill', 'Fill'] = ('回填', 3)
                        expected[route, 'add', 'Add'] = ('补入', 3)
                        expected[route, 'required', 'Required'] = ('', 0)
                        self.assertIsNone(rows[route, 'add', 'Add'].context)
                    self.assertEqual({i: (row.translation, row.stage) for i, row in rows.items()}, expected)
                    self.assertEqual(rows[route, 'fill', 'Fill'].context, '线上注释')

    def test_approved_whitespace_deletion_is_normalized_only_for_runtime(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write(root, '模版句', 'main.csv.json', [
                dict(key='a', original=' is ', translation='  ', stage=3)])
            result = release_inputs.load_release_inputs(root)
            self.assertEqual(result.templates.rows[0].translation, '  ')
            self.assertEqual(result.effective.rows[0].translation, '')

    def test_stage_zero_deliberate_space_round_trips(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write(root, '模版句', 'main.csv.json', [
                dict(key='article', original=' a ', translation=' ', stage=0),
                dict(key='glue', original=' ', translation=' ', stage=0)])
            result = release_inputs.load_release_inputs(root)
            self.assertEqual((result.templates.rows[0].translation, result.templates.rows[0].stage),
                             (' ', 0))
            self.assertEqual((result.effective.rows[0].translation, result.effective.rows[0].stage),
                             (' ', 1))
            from packages.packager.core import load_translation_rows, load_translation_snapshot
            release_inputs.write_snapshot(result.effective, root / 'written')
            for rows in (load_translation_rows(root / 'written'), load_translation_snapshot(
                    root / 'written', allowlist=result.effective.relative_paths).rows):
                self.assertEqual([(row.key, row.translation, row.stage) for row in rows],
                                 [('article', ' ', 1), ('glue', ' ', 1)])

    def test_load_release_snapshot_cache_reuses_and_invalidates_on_file_edit(self):
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            root = project / 'utf8'
            cache_dir = project / 'cache'
            self.write(root, '模版句', 'a.csv.json', [dict(key='k1', original='A', translation='甲', stage=1)])
            first = release_inputs.load_release_snapshot(
                root, registry={}, excluded_route='common/native_ui.json',
                cache_dir=cache_dir, source_digest='src-v1',
            )
            self.assertTrue((cache_dir / 'templates.pkl').is_file())
            second = release_inputs.load_release_snapshot(
                root, registry={}, excluded_route='common/native_ui.json',
                cache_dir=cache_dir, source_digest='src-v1',
            )
            self.assertEqual(first, second)
            self.write(root, '模版句', 'a.csv.json', [dict(key='k1', original='A', translation='乙', stage=1)])
            third = release_inputs.load_release_snapshot(
                root, registry={}, excluded_route='common/native_ui.json',
                cache_dir=cache_dir, source_digest='src-v1',
            )
            self.assertEqual(third.rows[0].translation, '乙')
            self.assertNotEqual(first.canonical_sha256, third.canonical_sha256)
