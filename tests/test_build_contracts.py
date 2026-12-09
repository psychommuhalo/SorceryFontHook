import hashlib
import json
import tempfile
import unittest
from pathlib import Path

from packages.packager.build_contracts import (
    canonical_json_bytes,
    load_font_build_config,
    load_localization_build_config,
    sha256_tree,
)
from packages.packager.release_verify import _validate_vector_font_members


FONT_CONFIG = '''schema_version = 1

[font_build]
profile_root = "config/font-profiles"
release_profiles = ["Baskerville", "Helvetica"]
character_sources = [".generated/localization/characters.txt"]
output_dir = ".generated/fonts"
'''


LOCALIZATION_CONFIG = '''schema_version = 1

[localization_build]
paratranz_root = "Localization"
registry_path = "config/paratranz-registry.json"
output_dir = ".generated/localization"
'''


class BuildContractTests(unittest.TestCase):
    def test_player_accepts_only_vector_font_assets_in_the_reserved_directory(self):
        root = "mods/fonts/vector/"
        index = {root + "font-profiles.json": Path("index")}
        _validate_vector_font_members({**index, root + "One.ttf": Path("subset.otf")})
        for name in ("mods/fonts/One.ttf", root + "LICENSE.txt", root + "../One.ttf",
                     root + "/One.ttf", root + "One:other.ttf"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "vector font member"):
                _validate_vector_font_members({**index, name: Path("subset.otf")})
        with self.assertRaisesRegex(ValueError, "profile index and fonts"):
            _validate_vector_font_members(index)

    def test_release_workflows_do_not_publish_a_font_builder(self):
        workflows = Path(__file__).resolve().parents[1] / '.github/workflows'
        for workflow in workflows.glob('*.yml'):
            with self.subTest(workflow=workflow.name):
                self.assertNotIn('gh release upload font-builder-latest', workflow.read_text(encoding='utf-8'))
                self.assertNotIn('build_font_builder_kit.py --project-root', workflow.read_text(encoding='utf-8'))

    def test_daily_locale_update_checks_before_publishing_in_cloud(self):
        workflow = (Path(__file__).resolve().parents[1] / '.github/workflows/sync-locale-update.yml').read_text(encoding='utf-8')
        for field in ("cron: '0 16 * * *'", 'workflow_dispatch:', 'force_publish:',
                      'group: locale-update-sync', 'runs-on: ubuntu-24.04',
                      "if: steps.compare.outputs.should_publish == 'true'",
                      'actions/cache@v4', '--mode files', '--cache-dir',
                      '--strip-context', '--template-context-root', 'source-graph',
                      'LOCALE_INPUTS_DEPLOY_KEY', '--game-metadata', '--locale-pak',
                      'package-locale-update', 'gh release upload locale-latest'):
            with self.subTest(field=field):
                self.assertIn(field, workflow)
        self.assertNotIn('self-hosted', workflow)
        self.assertIn('set(incoming) != expected_routes', workflow)
        self.assertIn('normalized.rename(dst)', workflow)
        self.assertNotIn('shutil.copyfile', workflow)

    def _write(self, content: str) -> Path:
        directory = Path(tempfile.mkdtemp())
        path = directory / "build.toml"
        path.write_text(content, encoding="utf-8")
        return path

    def test_loads_strict_font_orchestration_without_profile_font_parameters(self):
        config = load_font_build_config(self._write(FONT_CONFIG))

        self.assertEqual(config.schema_version, 1)
        self.assertEqual(config.release_profiles, ("Baskerville", "Helvetica"))
        self.assertEqual(config.profile_root.as_posix(), "config/font-profiles")
        self.assertEqual(config.output_dir.as_posix(), ".generated/fonts")

    def test_localization_config_names_the_single_workspace_sibling(self):
        config = load_localization_build_config(self._write(LOCALIZATION_CONFIG))

        self.assertEqual(config.paratranz_root.as_posix(), "Localization")

    def test_font_config_rejects_missing_fields_duplicate_profiles_and_ini_font_parameters(self):
        cases = (
            (FONT_CONFIG.replace('output_dir = ".generated/fonts"\n', ""), "missing required"),
            (FONT_CONFIG.replace('"Helvetica"]', '"Baskerville"]'), "duplicate profile"),
            (FONT_CONFIG + 'template_font = "Baskerville.font"\n', "unknown"),
        )
        for content, message in cases:
            with self.subTest(message=message):
                with self.assertRaisesRegex(ValueError, message):
                    load_font_build_config(self._write(content))

    def test_localization_config_rejects_dangerous_paths_and_wrong_types(self):
        cases = (
            (LOCALIZATION_CONFIG.replace('"Localization"', '"../Localization"'), "safe relative"),
            (LOCALIZATION_CONFIG.replace('".generated/localization"', '"C:/outside"'), "safe relative"),
            (LOCALIZATION_CONFIG.replace('".generated/localization"', '"\\\\outside"'), "safe relative"),
            (LOCALIZATION_CONFIG.replace('".generated/localization"', '"foo:bar"'), "safe relative"),
            (LOCALIZATION_CONFIG.replace('schema_version = 1', 'schema_version = "1"'), "schema_version"),
            (LOCALIZATION_CONFIG.replace('"config/paratranz-registry.json"', '["config/paratranz-registry.json"]'), "registry_path"),
        )
        for content, message in cases:
            with self.subTest(message=message):
                with self.assertRaisesRegex(ValueError, message):
                    load_localization_build_config(self._write(content))

    def test_font_config_rejects_windows_drive_relative_profile(self):
        cases = (
            (FONT_CONFIG.replace('"Helvetica"]', '"C:evil"]'), "simple names"),
        )
        for content, message in cases:
            with self.subTest(message=message):
                with self.assertRaisesRegex(ValueError, message):
                    load_font_build_config(self._write(content))

    def test_canonical_json_is_utf8_sorted_and_stable(self):
        value = {"z": ["汉", {"b": 2, "a": True}], "a": None}

        encoded = canonical_json_bytes(value)

        self.assertEqual(encoded, b'{"a":null,"z":["\xe6\xb1\x89",{"a":true,"b":2}]}\n')
        self.assertEqual(encoded, canonical_json_bytes(json.loads(encoded)))

    def test_sha256_tree_is_deterministic_and_streams_raw_bytes_after_relative_paths(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            (root / "z.txt").write_bytes(b"z")
            nested = root / "a"
            nested.mkdir()
            (nested / "b.txt").write_bytes(b"b")

            first = sha256_tree(root)
            (root / "z.txt").write_bytes(b"z")
            second = sha256_tree(root)
            (nested / "b.txt").write_bytes(b"changed")

            self.assertEqual(first, second)
            self.assertEqual(
                first,
                hashlib.sha256(b"a/b.txt\x00b\x00z.txt\x00z\x00").hexdigest(),
            )
            self.assertNotEqual(first, sha256_tree(root))

    def test_sha256_tree_does_not_use_read_bytes_for_file_payloads(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            (root / "payload.txt").write_bytes(b"payload")

            original = Path.read_bytes

            def fail_read_bytes(_path):
                raise AssertionError("sha256_tree must stream file bytes")

            Path.read_bytes = fail_read_bytes
            try:
                actual = sha256_tree(root)
            finally:
                Path.read_bytes = original

            expected = hashlib.sha256(b"payload.txt\x00payload\x00").hexdigest()
            self.assertEqual(actual, expected)


if __name__ == "__main__":
    unittest.main()
