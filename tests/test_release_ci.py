import hashlib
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
from packages.packager import release_verify
from packages.packager.locale_pak import build_locale_pak


VECTOR = 'SorceryFontHook/mods/fonts/vector/'
INDEX = VECTOR + 'font-profiles.json'
PRIMARY = VECTOR + 'body.ttf'
FALLBACK = VECTOR + 'fallback-ofl.otf'
PAK = 'localization/locale.sfhpak'


class ReleaseCITests(unittest.TestCase):
    def stage_package(self, missing=None, deck_changes=None, update_overlay=None, shared_changes=None):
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
            overlay = build_locale_pak({'common/game.json': b'{}'}, all_raw=True)
            shared = {
                INDEX: json.dumps(manifest), PRIMARY: b'primary', FALLBACK: b'fallback',
                'SorceryFontHook/SorceryFontHook.dll': b'hook',
                'SorceryFontHook/defaults/mods/SorceryFontHook.ini': b'defaults',
                'SorceryFontHook/localization/install.manifest': b'manifest',
                'SorceryFontHook/' + PAK: overlay,
                **(shared_changes or {}),
            }
            deck = {**shared, 'version.dll': b'proxy', **(deck_changes or {})}
            for archive, members in (
                (player, {**shared, 'Install SorceryFontHook.exe': b'install',
                          'Uninstall SorceryFontHook.exe': b'uninstall'}),
                (package / release_verify.STEAMDECK_ARCHIVE, deck),
                (package / 'SorceryFontHook-LocaleUpdate.zip', {
                    'update.manifest.json': '{}', PAK: overlay if update_overlay is None else update_overlay,
                }),
            ):
                with ZipFile(archive, 'w') as output:
                    for name, data in members.items():
                        if name != missing:
                            output.writestr(name, data)
            build_external_attestation(player, lock, package / 'SorceryFontHook.attestation.json')
            github_output = job / 'github-output'
            with (
                patch.dict(os.environ, {'GITHUB_OUTPUT': str(github_output)}),
                patch.object(release_verify, '_visual_studio_tool', return_value='dumpbin'),
                patch.object(release_verify, '_verify_native') as native,
            ):
                stage(root, 'v2', 'a' * 40)
            native.assert_called_once()
            delivery = job / 'delivery'
            metadata = json.loads((delivery / 'version.json').read_bytes())
            self.assertEqual(metadata['steamdeck'], 'SorceryFontHook-v2-SteamDeck.zip')
            self.assertEqual(set(metadata['archives']), {
                release_verify.PLAYER_ARCHIVE, release_verify.UPDATE_ARCHIVE, release_verify.STEAMDECK_ARCHIVE,
            })
            sums = (delivery / 'SHA256SUMS.txt').read_text(encoding='utf-8').splitlines()
            self.assertEqual(len(sums), 3)
            for row in sums:
                digest, name = row.split('  ')
                self.assertEqual(digest, hashlib.sha256((delivery / name).read_bytes()).hexdigest())
            self.assertEqual((delivery / metadata['steamdeck']).read_bytes(),
                             (package / release_verify.STEAMDECK_ARCHIVE).read_bytes())
            return github_output.read_text(encoding='utf-8')

    def test_stages_vector_and_overlay_members(self):
        self.assertRegex(self.stage_package(), r'^directory=.+/delivery\n$')

    def test_rejects_missing_vector_manifest_or_font(self):
        for member in (INDEX, PRIMARY, FALLBACK):
            with self.subTest(member=member), self.assertRaisesRegex((KeyError, ValueError), re.escape(member)):
                self.stage_package(missing=member)

    def test_rejects_missing_locale_overlay(self):
        with self.assertRaisesRegex(KeyError, re.escape(PAK)):
            self.stage_package(missing=PAK)

    def test_rejects_missing_proxy_or_default_configuration(self):
        for member in ('version.dll', 'SorceryFontHook/defaults/mods/SorceryFontHook.ini'):
            with self.subTest(member=member), self.assertRaisesRegex((KeyError, ValueError), re.escape(member)):
                self.stage_package(missing=member)

    def test_rejects_steamdeck_extra_members(self):
        for member in ('Install SorceryFontHook.exe', 'Uninstall SorceryFontHook.exe',
                       'SorceryFontHook/install.state', 'version.dll/../extra.dll'):
            with self.subTest(member=member), self.assertRaisesRegex(ValueError, 'unexpected ZIP members'):
                self.stage_package(deck_changes={member: b'extra'})

    def test_rejects_different_steamdeck_resources(self):
        for member in (PRIMARY, FALLBACK, 'SorceryFontHook/' + PAK):
            with self.subTest(member=member), self.assertRaisesRegex(ValueError, 'differs from Windows'):
                self.stage_package(deck_changes={member: b'changed'})

    def test_rejects_different_locale_update(self):
        with self.assertRaisesRegex(ValueError, 'differs from LocaleUpdate'):
            self.stage_package(update_overlay=b'changed')

    def test_rejects_font_binding_outside_bundle(self):
        for binding, error in (
            ('file:../body.ttf', 'vector font binding'),
            ('system:Arial', 'expected bundled vector font'),
            ('file:absent.ttf', 'missing bundled vector font'),
        ):
            manifest = {'profiles': {'Body': {'source': binding}}, 'fallbacks': []}
            with self.subTest(binding=binding), self.assertRaisesRegex(ValueError, error):
                self.stage_package(shared_changes={INDEX: json.dumps(manifest)})

    def test_rejects_empty_vector_font(self):
        with self.assertRaisesRegex(ValueError, 'missing bundled vector font'):
            self.stage_package(shared_changes={FALLBACK: b''})

    def test_rejects_invalid_locale_pak(self):
        with self.assertRaisesRegex(ValueError, 'SFHPAK01'):
            self.stage_package(shared_changes={'SorceryFontHook/' + PAK: b'invalid'}, update_overlay=b'invalid')

    def test_rejects_installer_or_state_inside_resources(self):
        for member in ('SorceryFontHook/install.state', 'SorceryFontHook/setup.exe'):
            with self.subTest(member=member), self.assertRaisesRegex(ValueError, 'forbidden SteamDeck member'):
                self.stage_package(shared_changes={member: b'extra'})
