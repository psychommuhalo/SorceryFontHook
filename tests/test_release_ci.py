import json
import os
from pathlib import Path
import re
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from zipfile import ZipFile

from packages.packager.release_ci import stage
from packages.packager.release_lock import build_external_attestation


VECTOR = 'SorceryFontHook/mods/fonts/vector/'
INDEX = VECTOR + 'font-profiles.json'
PRIMARY = VECTOR + 'body.ttf'
FALLBACK = VECTOR + 'fallback-ofl.otf'
PAK = 'localization/locale.sfhpak'


class ReleaseCITests(unittest.TestCase):
    def stage_package(self, missing=None):
        with TemporaryDirectory() as temporary:
            job = Path(temporary)
            root = job / 'checkout'
            package = root / '.generated/release-package'
            lock = package / 'SorceryFontHook/release.lock.json'
            lock.parent.mkdir(parents=True)
            lock.write_text('{}', encoding='utf-8')
            player = package / 'SorceryFontHook.zip'
            manifest = {
                'profiles': {'Body': {'source': 'file:body.ttf'}},
                'fallbacks': ['file:fallback-ofl.otf'],
            }
            for archive, members in (
                (player, {INDEX: json.dumps(manifest), PRIMARY: b'primary', FALLBACK: b'fallback'}),
                (package / 'SorceryFontHook-LocaleUpdate.zip', {
                    'update.manifest.json': '{}', PAK: b'overlay',
                }),
            ):
                with ZipFile(archive, 'w') as output:
                    for name, data in members.items():
                        if name != missing:
                            output.writestr(name, data)
            build_external_attestation(player, lock, package / 'SorceryFontHook.attestation.json')
            github_output = job / 'github-output'
            with patch.dict(os.environ, {'GITHUB_OUTPUT': str(github_output)}):
                stage(root, 'v2', 'a' * 40)
            return github_output.read_text(encoding='utf-8')

    def test_stages_vector_and_overlay_members(self):
        self.assertRegex(self.stage_package(), r'^directory=.+/delivery\n$')

    def test_rejects_missing_vector_manifest_or_font(self):
        for member in (INDEX, PRIMARY, FALLBACK):
            with self.subTest(member=member), self.assertRaisesRegex(KeyError, re.escape(member)):
                self.stage_package(missing=member)

    def test_rejects_missing_locale_overlay(self):
        with self.assertRaisesRegex(KeyError, re.escape(PAK)):
            self.stage_package(missing=PAK)
