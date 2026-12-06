import hashlib
import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from PIL import Image

from packages.packager.font_converter.charset import TextSource
from packages.packager.font_converter.converter import ConversionResult
from packages.packager.font_converter.model import ProfileConfig
from packages.packager.font_pipeline import build_font_batch, font_fingerprint, run_font_doctor
from packages.packager.incremental_tasks import ContentAddressedCache


def _profile(directory, *, fallbacks=(), density=1.0, max_atlas_size=4096):
    return ProfileConfig(
        "Example",
        directory,
        "auto",
        directory / "template.font",
        directory / "primary.ttf",
        "example",
        None,
        (TextSource("file", str(directory / "characters.txt")),),
        ord("?"),
        "AB?",
        tuple(directory / item for item in fallbacks),
        atlas_density=density,
        max_atlas_size=max_atlas_size,
    )


def _write_inputs(directory):
    directory.mkdir(parents=True)
    (directory / "font-converter.ini").write_text(
        "[profile]\nsource_font=primary.ttf\n", encoding="utf-8"
    )
    (directory / "template.font").write_bytes(b"template")
    (directory / "primary.ttf").write_bytes(b"primary")
    (directory / "fallback-a.ttf").write_bytes(b"fallback-a")
    (directory / "fallback-b.ttf").write_bytes(b"fallback-b")
    (directory / "characters.txt").write_text("AB?", encoding="utf-8")


def _write_discoverable_inputs(directory):
    _write_inputs(directory)
    (directory / "font-converter.ini").write_text(
        "[profile]\n"
        "format=auto\n"
        "template_font=template.font\n"
        "source_font=primary.ttf\n"
        "output_name=example\n"
        "size=auto\n"
        "characters=characters.txt\n"
        "ranges=\n"
        "punctuation=\n"
        "fallback=003F\n"
        "preview_text=AB?\n",
        encoding="utf-8",
    )


def _write_cached_outputs(output_dir):
    output_dir.mkdir(parents=True, exist_ok=True)
    font = output_dir / "example.font"
    atlas = output_dir / "example.ktx"
    preview = output_dir / "example.preview.png"
    manifest = output_dir / "example.manifest.json"
    font.write_bytes(b"font")
    for path in (atlas, preview):
        Image.new("L", (1, 1), 0).save(path, format="PNG")
    hashes = {
        "font": hashlib.sha256(font.read_bytes()).hexdigest(),
        "atlas": hashlib.sha256(atlas.read_bytes()).hexdigest(),
        "preview": hashlib.sha256(preview.read_bytes()).hexdigest(),
    }
    document = {
        "atlas": {"width": 1, "height": 1},
        "outputs": {
            "font": {"path": font.name, "sha256": hashes["font"]},
            "atlas": {"path": atlas.name, "sha256": hashes["atlas"]},
            "preview": {"path": preview.name, "sha256": hashes["preview"]},
        },
    }
    manifest.write_bytes(
        json.dumps(document, sort_keys=True, separators=(",", ":")).encode("utf-8")
        + b"\n"
    )
    hashes["manifest"] = hashlib.sha256(manifest.read_bytes()).hexdigest()
    return ConversionResult("Example", font, atlas, manifest, preview, 3, 1, 1, hashes)


def _write_build_config(root, profiles=("Example",), output_dir="generated"):
    path = root / "font-build.toml"
    (root / "characters.txt").write_text("AB?", encoding="utf-8")
    profile_values = ", ".join(json.dumps(profile) for profile in profiles)
    path.write_text(
        "schema_version = 1\n\n"
        "[font_build]\n"
        'profile_root = "profiles"\n'
        f"release_profiles = [{profile_values}]\n"
        'character_sources = ["characters.txt"]\n'
        f'output_dir = "{output_dir}"\n',
        encoding="utf-8",
    )
    return path


class FontPipelineTests(unittest.TestCase):
    def test_authoritative_charset_is_applied_before_profile_discovery(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_discoverable_inputs(directory)
            (directory / "characters.txt").write_bytes(b"\xff")
            config_path = _write_build_config(root)
            (root / "characters.txt").write_text("AB?汉", encoding="utf-8")

            with mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints",
                return_value=frozenset(map(ord, "AB?汉")),
            ):
                report = run_font_doctor(profiles_root, config_path=config_path)

            self.assertEqual(report["status"], "ok")
            self.assertIn("U+6C49", report["profiles"][0]["requested"])

    def test_config_paths_are_resolved_from_project_root_not_config_directory(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            config_directory = root / "config"
            profiles_root = config_directory / "font-profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_directory.mkdir(exist_ok=True)
            config_path = config_directory / "font-build.toml"
            config_path.write_text(
                "schema_version = 1\n\n"
                "[font_build]\n"
                'profile_root = "config/font-profiles"\n'
                'release_profiles = ["Example"]\n'
                'character_sources = [".generated/localization/characters.txt"]\n'
                'output_dir = ".generated/fonts"\n',
                encoding="utf-8",
            )
            authoritative = root / ".generated" / "localization" / "characters.txt"
            authoritative.parent.mkdir(parents=True)
            authoritative.write_text("AB?", encoding="utf-8")
            config = _profile(directory)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?"))
            ):
                doctor = run_font_doctor(profiles_root, config_path=config_path)

            self.assertEqual(doctor["status"], "ok")

    def test_authoritative_charset_overrides_stale_profile_before_doctor_fingerprint_and_conversion(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            stale_bytes = (directory / "characters.txt").read_bytes()
            config_path = _write_build_config(root)
            authoritative = root / "characters.txt"
            authoritative.write_text("AB?汉", encoding="utf-8")
            config = _profile(directory)
            output_dir = root / "generated"
            converted_charsets = []

            def convert(configs, generated_root, deploy_dir=None, progress=None, *, character_source_override, **_):
                self.assertEqual(tuple(configs)[0].directory, directory)
                converted_charsets.append(
                    character_source_override.read_text(encoding="utf-8")
                )
                return (_write_cached_outputs(generated_root),)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.convert_profiles", side_effect=convert
            ), mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?汉"))
            ) as read_codepoints:
                doctor = run_font_doctor(profiles_root, config_path=config_path)
                first = build_font_batch(profiles_root, output_dir, config_path=config_path)
                authoritative.write_text("AB?汉字", encoding="utf-8")
                read_codepoints.return_value = frozenset(map(ord, "AB?汉字"))
                second = build_font_batch(profiles_root, output_dir, config_path=config_path)

            self.assertIn("U+6C49", doctor["profiles"][0]["requested"])
            self.assertIn("汉", converted_charsets[0])
            self.assertIn("字", converted_charsets[1])
            self.assertIn("U+5B57", second["profiles"][0]["requested"])
            self.assertNotEqual(
                first["profiles"][0]["fingerprint"],
                second["profiles"][0]["fingerprint"],
            )
            self.assertFalse(second["profiles"][0]["cache_hit"])
            self.assertEqual((directory / "characters.txt").read_bytes(), stale_bytes)

    def test_doctor_consumes_release_profile_config_and_reports_input_provenance(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            example = profiles_root / "Example"
            extra = profiles_root / "Development"
            _write_inputs(example)
            _write_inputs(extra)
            config_path = _write_build_config(root)
            profile = _profile(example)
            extra_profile = _profile(extra)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(extra_profile, profile)), mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?"))
            ):
                report = run_font_doctor(profiles_root, config_path=config_path)

            self.assertEqual([item["profile"] for item in report["profiles"]], ["Example"])
            provenance = report["profiles"][0]["provenance"]
            self.assertEqual(provenance["primary_font"]["path"], "primary.ttf")
            self.assertEqual(provenance["template_font"]["path"], "template.font")
            self.assertEqual(provenance["charset_inputs"], [{"kind": "file", "path": "characters.txt"}])

            with self.assertRaisesRegex(ValueError, "release_profiles"):
                run_font_doctor(
                    profiles_root,
                    profiles=("Example", "Development"),
                    config_path=config_path,
                )

    def test_build_orchestrates_and_validates_fallback_and_symbol_inputs(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root)
            config = _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"))
            fallback_font = root / "fallback-source.otf"
            fallback_font.write_bytes(b"fallback source")
            fallback_dir = root / "generated-fallbacks"

            def build_fallbacks(profiles, source, name, *, output_root, **_):
                staged_subset = output_root / "Example" / name
                staged_subset.parent.mkdir(parents=True, exist_ok=True)
                staged_subset.write_bytes(b"staged subset")
                return (SimpleNamespace(profile_name="Example", output_path=staged_subset),)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.build_profile_fallbacks",
                side_effect=build_fallbacks,
            ) as build_fallbacks, mock.patch(
                "packages.packager.font_pipeline.convert_profiles", side_effect=lambda _, output, *args, **kwargs: (_write_cached_outputs(output),)
            ) as convert, mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?"))
            ):
                report = build_font_batch(
                    profiles_root,
                    root / "generated",
                    config_path=config_path,
                    fallback_font=fallback_font,
                    fallback_subset_name="fallback-a.ttf",
                    symbol_font_paths=(directory / "fallback-b.ttf",),
                    generated_fallback_dir=fallback_dir,
                    allow_staging_output=True,
                )

            build_fallbacks.assert_called_once()
            fallback_call = build_fallbacks.call_args.args
            self.assertEqual(fallback_call[0], profiles_root)
            self.assertEqual(fallback_call[1:3], (fallback_font, "fallback-a.ttf"))
            self.assertEqual(build_fallbacks.call_args.kwargs["output_root"], fallback_dir)
            self.assertEqual(build_fallbacks.call_args.kwargs["character_source_override"], root / "characters.txt")
            self.assertEqual(convert.call_args.kwargs["generated_fallback_dir"], fallback_dir)
            self.assertEqual((directory / "fallback-b.ttf").read_bytes(), b"fallback-b")
            self.assertEqual(report["status"], "ok")

    def test_fallback_transaction_does_not_publish_final_fonts_before_fallback_commit(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root)
            config = _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"))
            fallback_font = root / "fallback-source.otf"
            fallback_font.write_bytes(b"fallback source")
            original = {name: (directory / name).read_bytes() for name in ("fallback-a.ttf", "fallback-b.ttf")}

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.build_profile_fallbacks", side_effect=RuntimeError("commit failed")
            ), mock.patch("packages.packager.font_pipeline.convert_profiles") as convert:
                with self.assertRaisesRegex(RuntimeError, "commit failed"):
                    build_font_batch(
                        profiles_root, root / "generated", config_path=config_path,
                        fallback_font=fallback_font, allow_staging_output=True,
                    )

            self.assertFalse((root / "generated" / "example.font").exists())
            convert.assert_not_called()
            self.assertEqual(original, {name: (directory / name).read_bytes() for name in original})

    def test_fallback_batch_reuses_cache_when_staged_fallback_bytes_are_unchanged(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root)
            config = _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"))
            fallback_font = root / "fallback-source.otf"
            fallback_font.write_bytes(b"fallback source")
            calls = []

            def build_fallbacks(profiles, __, name, *, output_root, **_):
                staged = output_root / "Example" / name
                staged.parent.mkdir(parents=True, exist_ok=True)
                staged.write_bytes(b"stable subset")
                return (SimpleNamespace(profile_name="Example", output_path=staged),)

            def convert(_, generated_root, *args, **kwargs):
                calls.append(generated_root)
                return (_write_cached_outputs(generated_root),)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.build_profile_fallbacks", side_effect=build_fallbacks
            ), mock.patch(
                "packages.packager.font_pipeline.convert_profiles", side_effect=convert
            ), mock.patch("packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?"))):
                first = build_font_batch(profiles_root, root / "generated", config_path=config_path, fallback_font=fallback_font, allow_staging_output=True)
                second = build_font_batch(profiles_root, root / "generated", config_path=config_path, fallback_font=fallback_font, allow_staging_output=True)

            self.assertFalse(first["profiles"][0]["cache_hit"])
            self.assertEqual(first["profiles"][0]["fingerprint"], second["profiles"][0]["fingerprint"])
            self.assertTrue(second["profiles"][0]["cache_hit"])
            self.assertEqual(len(calls), 1)

    def test_build_uses_configured_fallback_chain_without_a_generated_override(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root)
            config = _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"))

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.convert_profiles", side_effect=lambda _, output, *args, **kwargs: (_write_cached_outputs(output),)
            ) as convert, mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?"))
            ):
                report = build_font_batch(profiles_root, root / "generated", config_path=config_path)

            self.assertEqual(report["status"], "ok")
            self.assertEqual(convert.call_args.args[0][0].fallback_source_fonts, config.fallback_source_fonts)
            self.assertIsNone(convert.call_args.kwargs["generated_fallback_dir"])

    def test_fallback_builder_stages_only_configured_release_profiles(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            _write_inputs(profiles_root / "Development")
            config_path = _write_build_config(root)
            config = _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"))
            fallback_font = root / "fallback-source.otf"
            fallback_font.write_bytes(b"fallback source")

            staged_roots = []

            def build_fallbacks(source_root, _, name, *, output_root, profile_names, **__):
                staged_roots.append(Path(source_root))
                self.assertEqual(profile_names, ("Example",))
                output = output_root / "Example" / name
                output.parent.mkdir(parents=True, exist_ok=True)
                output.write_bytes(b"fallback")
                return (SimpleNamespace(profile_name="Example", output_path=output),)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.build_profile_fallbacks", side_effect=build_fallbacks
            ), mock.patch(
                "packages.packager.font_pipeline.convert_profiles", side_effect=lambda _, generated, *args, **kwargs: (_write_cached_outputs(generated),)
            ), mock.patch("packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?"))):
                report = build_font_batch(
                    profiles_root,
                    root / "generated",
                    config_path=config_path,
                    fallback_font=fallback_font,
                    fallback_subset_name="fallback-a.ttf",
                    symbol_font_paths=(directory / "fallback-b.ttf",),
                    allow_staging_output=True,
                )

            self.assertEqual(report["status"], "ok")
            self.assertEqual(staged_roots, [profiles_root])

    def test_fingerprint_covers_profile_inputs_order_density_and_atlas_cap(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            directory = Path(temp_dir) / "Example"
            _write_inputs(directory)
            forward = _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"))
            reverse = _profile(directory, fallbacks=("fallback-b.ttf", "fallback-a.ttf"))

            fingerprint = font_fingerprint(directory, forward)

            self.assertEqual(fingerprint, font_fingerprint(directory, forward))
            self.assertNotEqual(fingerprint, font_fingerprint(directory, reverse))
            self.assertNotEqual(
                fingerprint,
                font_fingerprint(directory, _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"), density=0.5)),
            )
            self.assertNotEqual(
                fingerprint,
                font_fingerprint(directory, _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"), max_atlas_size=2048)),
            )

    def test_doctor_reports_primary_fallback_unresolved_and_does_not_write(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root)
            config = _profile(directory, fallbacks=("fallback-a.ttf", "fallback-b.ttf"))
            before = {path.relative_to(root): path.read_bytes() for path in root.rglob("*") if path.is_file()}

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints",
                side_effect=(frozenset({ord("A")}), frozenset({ord("B")}), frozenset()),
            ):
                report = run_font_doctor(profiles_root, config_path=config_path)

            self.assertEqual(report["status"], "failed")
            profile = report["profiles"][0]
            self.assertEqual(profile["coverage"]["primary"], ["U+0041"])
            self.assertEqual(profile["coverage"]["fallback-1"], ["U+0042"])
            self.assertEqual(profile["unresolved"], ["U+003F"])
            self.assertEqual(profile["sources"]["U+0041"], "primary")
            self.assertEqual(profile["sources"]["U+0042"], "fallback-1")
            self.assertEqual(
                before,
                {path.relative_to(root): path.read_bytes() for path in root.rglob("*") if path.is_file()},
            )

    def test_build_cache_restores_deleted_outputs_and_direct_deploy_uses_converter(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root)
            config = _profile(directory)
            output_dir = root / "generated"
            calls = []

            def convert(configs, generated_root, deploy_dir=None, progress=None, **_):
                calls.append((tuple(configs), generated_root))
                return (_write_cached_outputs(generated_root),)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.convert_profiles", side_effect=convert
            ), mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?"))
            ):
                first = build_font_batch(profiles_root, output_dir, config_path=config_path)
                second = build_font_batch(profiles_root, output_dir, config_path=config_path)
                deployed = build_font_batch(profiles_root, output_dir, deploy_dir=root / "deploy", config_path=config_path)
                (output_dir / "example.ktx").unlink()
                third = build_font_batch(profiles_root, output_dir, config_path=config_path)

            self.assertEqual(first["profiles"][0]["cache_hit"], False)
            self.assertEqual(second["profiles"][0]["cache_hit"], True)
            self.assertEqual(deployed["profiles"][0]["cache_hit"], False)
            self.assertEqual(third["profiles"][0]["cache_hit"], True)
            self.assertEqual(first["profiles"][0]["outputs"], second["profiles"][0]["outputs"])
            self.assertEqual(len(calls), 2)
            self.assertTrue((output_dir / "example.ktx").is_file())
            report = json.loads(Path(third["report_path"]).read_text(encoding="utf-8"))
            self.assertEqual(report["profiles"][0]["outputs"], third["profiles"][0]["outputs"])

    def test_build_reconverts_when_cached_atlas_bytes_change(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root)
            config = _profile(directory)
            output_dir = root / "generated"
            cache = ContentAddressedCache(root / ".generated/cache/localization-toolchain", "bitmap-fonts-v1")

            def write_outputs(_, destination, *args, **kwargs):
                return (_write_cached_outputs(destination),)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.convert_profiles", side_effect=write_outputs,
            ) as convert, mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?")),
            ):
                first = build_font_batch(profiles_root, output_dir, config_path=config_path)
                key = cache.key("bitmap-fonts", {"Example": first["profiles"][0]["fingerprint"]})
                cached_atlas = cache.schema_root / key / "example.ktx"
                original = cached_atlas.read_bytes()
                cached_atlas.write_bytes(b"corrupt")
                rebuilt = build_font_batch(profiles_root, output_dir, config_path=config_path)
                reused = build_font_batch(profiles_root, output_dir, config_path=config_path)

            self.assertFalse(rebuilt["profiles"][0]["cache_hit"])
            self.assertTrue(reused["profiles"][0]["cache_hit"])
            self.assertEqual(convert.call_count, 2)
            self.assertEqual(cached_atlas.read_bytes(), original)
            self.assertEqual((output_dir / cached_atlas.name).read_bytes(), original)

    def test_build_allows_explicit_staging_output_while_retaining_toml_output_validation(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root, output_dir="final-fonts")
            config = _profile(directory)
            staging = root / "staging-fonts"
            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.convert_profiles", side_effect=lambda _, output, *args, **kwargs: (_write_cached_outputs(output),)
            ), mock.patch("packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB?"))):
                with self.assertRaisesRegex(ValueError, "output_dir does not match"):
                    build_font_batch(profiles_root, staging, config_path=config_path)
                report = build_font_batch(
                    profiles_root,
                    staging,
                    config_path=config_path,
                    allow_staging_output=True,
                )

            self.assertEqual(report["status"], "ok")

    def test_build_rejects_staging_output_inside_profile_inputs_before_writing(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_discoverable_inputs(directory)
            config_path = _write_build_config(root, output_dir="final-fonts")

            with self.assertRaisesRegex(
                ValueError, "output_dir must not be inside profiles_root"
            ):
                build_font_batch(
                    profiles_root,
                    directory / "generated",
                    config_path=config_path,
                    allow_staging_output=True,
                )

            self.assertFalse((directory / "generated").exists())

    def test_build_rejects_unresolved_codepoints_before_converter_can_publish(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles_root = root / "profiles"
            directory = profiles_root / "Example"
            _write_inputs(directory)
            config_path = _write_build_config(root)
            config = _profile(directory)

            with mock.patch("packages.packager.font_pipeline.discover_profiles", return_value=(config,)), mock.patch(
                "packages.packager.font_pipeline.read_font_codepoints", return_value=frozenset(map(ord, "AB"))
            ), mock.patch("packages.packager.font_pipeline.convert_profiles") as convert:
                with self.assertRaisesRegex(ValueError, "unresolved codepoints.*U\\+003F"):
                    build_font_batch(profiles_root, root / "generated", config_path=config_path)

            convert.assert_not_called()


if __name__ == "__main__":
    unittest.main()
