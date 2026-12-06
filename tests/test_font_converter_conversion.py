import gc
import dataclasses
import hashlib
import io
import json
import shutil
import struct
import tempfile
import unittest
import weakref
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from PIL import Image

from packages.packager.font_converter import converter
from packages.packager.font_converter.calibration import REFERENCE_CODEPOINTS
from packages.packager.font_converter.converter import convert_profile, convert_profiles
from packages.packager.font_converter.format_profiles import detect_profile
from packages.packager.font_converter.profile_config import discover_profiles
from packages.packager.font_converter.preview import PREVIEW_LABEL, build_preview
from packages.packager.font_converter.model import GeneratedGlyph


SOURCE_HAN = Path(r"C:\Windows\Fonts\SourceHanSerifCN-Regular.otf")
ARIAL = Path(r"C:\Windows\Fonts\arial.ttf")
HEADER = struct.Struct("<8sHHHhhHHHfhh")
GLYPH = struct.Struct("<IhhhhhHHH")
PREVIEW = "AVfiﬁ，。！？“”（）"


def _template_bytes(codepoints, line_height=1000, baseline=-200, uv_scale=0.032):
    ordered = tuple(dict.fromkeys((*REFERENCE_CODEPOINTS, *codepoints)))
    return b"".join((
        HEADER.pack(b"fontex02", len(ordered), 0, 0, line_height, baseline, 2, 128, 128, uv_scale, 0, 0),
        *(GLYPH.pack(codepoint, 1000, 0, -800, 1000, 200, 0, 0, 7) for codepoint in ordered),
    ))


class ConversionTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.profiles = self.root / "profiles"
        self.generated = self.root / "generated"
        self.profiles.mkdir()

    def _profile(
        self, name="Demo", output="zh_Demo", preview=PREVIEW, template=None, text=None,
        size="auto", line_height=None, synthetic_oblique=None, source_font=SOURCE_HAN,
        fallback_source_fonts=(), atlas_density=None, max_atlas_size=None,
    ):
        directory = self.profiles / name
        directory.mkdir()
        characters = "?" + PREVIEW
        (directory / "characters.txt").write_text(characters, encoding="utf-8")
        if template is None:
            template = _template_bytes(map(ord, characters))
        (directory / "template.font").write_bytes(template)
        shutil.copyfile(source_font, directory / "source.otf")
        for index, fallback_source_font in enumerate(fallback_source_fonts, start=1):
            shutil.copyfile(fallback_source_font, directory / f"fallback-{index}.otf")
        ini_lines = [
                "[profile]", "format=auto", "template_font=template.font",
                "source_font=source.otf", f"output_name={output}", f"size={size}",
                "characters=characters.txt", "ranges=",
        ]
        if line_height is not None:
            ini_lines.append(f"line_height={line_height}")
        if synthetic_oblique is not None:
            ini_lines.append(f"synthetic_oblique={synthetic_oblique}")
        if atlas_density is not None:
            ini_lines.append(f"atlas_density={atlas_density}")
        if max_atlas_size is not None:
            ini_lines.append(f"max_atlas_size={max_atlas_size}")
        if fallback_source_fonts:
            ini_lines.append(
                "fallback_source_fonts="
                + ",".join(
                    f"fallback-{index}.otf"
                    for index in range(1, len(fallback_source_fonts) + 1)
                )
            )
        if text is not None:
            ini_lines.append(f"text={text}")
        ini_lines.extend(("punctuation=", "fallback=003F", f"preview_text={preview}", ""))
        (directory / "font-converter.ini").write_text(
            "\n".join(ini_lines),
            encoding="utf-8",
        )
        return next(
            profile
            for profile in discover_profiles(self.profiles)
            if profile.name == name
        )

    def test_auto_line_height_replaces_oversized_template_pair_for_size_24(self):
        template = _template_bytes(map(ord, "?" + PREVIEW), 30000, -10000)
        config = self._profile(template=template, size=24, line_height="auto")

        result = convert_profile(config, self.generated)

        font_bytes = result.font_path.read_bytes()
        header = HEADER.unpack_from(font_bytes)
        self.assertEqual(config.line_height_mode, "auto")
        self.assertGreater(header[4], 0)
        self.assertLess(header[4], 2000)
        self.assertLess(abs(header[5]), 1000)
        self.assertGreater(header[4], abs(header[5]))
        self.assertNotEqual(header[4:6], (30000, -10000))
        self.assertEqual(header[6:9], (2, 128, result.atlas_width))
        self.assertEqual(font_bytes[24:28], template[24:28])

    def test_end_to_end_outputs_manifest_preview_relationships_and_determinism(self):
        config = self._profile(text="AV")
        updates = []

        first = convert_profile(config, self.generated, progress=lambda name, done, total: updates.append((name, done, total)))
        first_bytes = {path.name: path.read_bytes() for path in (first.font_path, first.atlas_path, first.manifest_path, first.preview_path)}
        second = convert_profile(config, self.generated)

        self.assertEqual(first.glyph_count, len(set("?" + PREVIEW)))
        self.assertEqual(first_bytes, {path.name: path.read_bytes() for path in (second.font_path, second.atlas_path, second.manifest_path, second.preview_path)})
        self.assertEqual(updates[-1][1:], (first.glyph_count, first.glyph_count))
        manifest = json.loads(first.manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(manifest["profile"], "Demo")
        self.assertEqual(
            manifest["config"],
            {
                "fallback": "U+003F",
                "atlas_density": 1.0,
                "format": "auto",
                "ini_sha256": config.ini_sha256,
                "output_name": "zh_Demo",
                "preview_text": PREVIEW,
                "punctuation": "",
                "size": "auto",
                "line_height": "template",
                "max_atlas_size": 4096,
                "synthetic_oblique": "none",
                    "synthetic_bold": "none",
                "synthetic_oblique_shear": 0.0,
                "source_font": "source.otf",
                "sources": [
                    {"kind": "file", "value": "characters.txt"},
                    {"kind": "text", "value": "AV"},
                ],
                "template_font": "template.font",
            },
        )
        self.assertEqual(manifest["calibration"]["method"], "references")
        self.assertTrue(manifest["calibration"]["ratios"])
        self.assertTrue(manifest["codepoints"])
        self.assertIn("U+FF0C", manifest["punctuation"])
        self.assertGreater(manifest["relationships"]["kerning_count"], 0)
        self.assertGreater(manifest["relationships"]["ligature_count"], 0)
        uv_bytes = struct.pack("<f", 0.032)
        self.assertEqual(manifest["atlas"]["uv_scale"], struct.unpack("<f", uv_bytes)[0])
        self.assertEqual(manifest["atlas"]["uv_bits"], struct.unpack("<I", uv_bytes)[0])
        self.assertEqual(manifest["atlas"]["template_uv_scale"], struct.unpack("<f", uv_bytes)[0])
        self.assertEqual(manifest["atlas"]["template_uv_bits"], struct.unpack("<I", uv_bytes)[0])
        self.assertEqual(manifest["atlas"]["output_uv_scale"], struct.unpack("<f", uv_bytes)[0])
        self.assertEqual(manifest["atlas"]["output_uv_bits"], struct.unpack("<I", uv_bytes)[0])
        self.assertEqual(manifest["atlas"]["requested_density"], 1.0)
        self.assertEqual(manifest["atlas"]["effective_density"], 1.0)
        self.assertEqual(manifest["atlas"]["template_field18"], 2)
        self.assertEqual(manifest["atlas"]["packing_gutter"], 4)
        self.assertEqual(manifest["atlas"]["template_units_per_em"], 128)
        self.assertEqual(manifest["atlas"]["template_atlas_size"], 128)
        self.assertEqual(manifest["atlas"]["width"], manifest["atlas"]["height"])
        self.assertEqual(len(manifest["font_sources"]), 1)
        self.assertEqual(
            manifest["font_sources"][0]["raster_pixel_size"],
            manifest["calibration"]["pixel_size"],
        )
        self.assertFalse(any(Path(item["path"]).is_absolute() for item in manifest["inputs"]))
        self.assertEqual(
            [item["path"] for item in manifest["inputs"]],
            ["font-converter.ini", "template.font", "source.otf", "characters.txt"],
        )
        for item in manifest["inputs"]:
            expected = hashlib.sha256((config.directory / item["path"]).read_bytes()).hexdigest()
            self.assertEqual(item["sha256"], expected)
        self.assertNotIn(str(self.root), first.manifest_path.read_text(encoding="utf-8"))
        self.assertTrue(first.manifest_path.read_bytes().endswith(b"\n"))
        for key in ("font", "atlas", "preview"):
            self.assertEqual(manifest["outputs"][key]["sha256"], first.hashes[key])
        profile = detect_profile(first.font_path.read_bytes(), "auto")
        profile.validate_font(first.font_path.read_bytes(), first.atlas_width, first.atlas_height)
        with Image.open(first.atlas_path) as atlas, Image.open(first.preview_path) as preview:
            self.assertEqual((atlas.mode, atlas.size), ("L", (first.atlas_width, first.atlas_height)))
            self.assertEqual(preview.mode, "L")
            self.assertGreater(preview.getbbox()[2], 1)
            self.assertIsNotNone(preview.crop((0, 0, preview.width, 28)).getbbox())
            self.assertIsNotNone(preview.crop((0, 28, preview.width, preview.height)).getbbox())

    def test_half_density_scales_uv_and_raster_but_preserves_logical_metrics(self):
        full = self._profile("Full", "zh_Full", atlas_density=1.0)
        half = self._profile("Half", "zh_Half", atlas_density=0.5)

        full_result, half_result = convert_profiles((full, half), self.generated)

        full_manifest = json.loads(full_result.manifest_path.read_text(encoding="utf-8"))
        half_manifest = json.loads(half_result.manifest_path.read_text(encoding="utf-8"))
        expected_uv = struct.unpack(
            "<f", struct.pack("<f", full_manifest["atlas"]["output_uv_scale"] * 0.5)
        )[0]
        self.assertEqual(
            [item["advance"] for item in half_manifest["codepoints"]],
            [item["advance"] for item in full_manifest["codepoints"]],
        )
        self.assertEqual(half_manifest["relationships"], full_manifest["relationships"])
        self.assertEqual(half_manifest["atlas"]["output_uv_scale"], expected_uv)
        self.assertEqual(
            half_manifest["atlas"]["output_uv_bits"],
            struct.unpack("<I", struct.pack("<f", expected_uv))[0],
        )
        self.assertEqual(half_manifest["atlas"]["requested_density"], 0.5)
        self.assertEqual(half_manifest["config"]["atlas_density"], 0.5)
        self.assertLess(
            half_manifest["font_sources"][0]["raster_pixel_size"],
            full_manifest["font_sources"][0]["raster_pixel_size"],
        )
        self.assertEqual(HEADER.unpack_from(half_result.font_path.read_bytes())[9], expected_uv)
        self.assertNotEqual(full_result.hashes["atlas"], half_result.hashes["atlas"])
        self.assertNotEqual(full_result.hashes["preview"], half_result.hashes["preview"])

    def test_density_one_preserves_font_atlas_and_preview_bytes(self):
        implicit = self._profile("Implicit", "zh_Implicit")
        explicit = self._profile(
            "Explicit", "zh_Explicit", atlas_density=1.0, max_atlas_size=4096
        )

        implicit_result, explicit_result = convert_profiles(
            (implicit, explicit), self.generated
        )

        for attribute in ("font_path", "atlas_path", "preview_path"):
            self.assertEqual(
                getattr(implicit_result, attribute).read_bytes(),
                getattr(explicit_result, attribute).read_bytes(),
            )

    def test_fallback_density_plans_must_share_output_uv_bits(self):
        config = self._profile(
            preview="AV我",
            text="AV我",
            source_font=ARIAL,
            fallback_source_fonts=(SOURCE_HAN,),
            atlas_density=0.5,
        )
        real_build_plan = converter.build_density_plan
        calls = 0

        def mismatch_second_plan(*arguments, **keywords):
            nonlocal calls
            calls += 1
            plan = real_build_plan(*arguments, **keywords)
            if calls == 2:
                target = dataclasses.replace(
                    plan.target,
                    uv_scale=plan.target.uv_scale * 2,
                    uv_bits=plan.target.uv_bits ^ 1,
                )
                return dataclasses.replace(plan, target=target)
            return plan

        with mock.patch.object(
            converter, "build_density_plan", side_effect=mismatch_second_plan
        ):
            with self.assertRaisesRegex(ValueError, "same output UV"):
                convert_profile(config, self.generated)
        self.assertFalse(self.generated.exists())

    def test_profile_cap_fails_before_publishing_or_deploying(self):
        large_character_set = "".join(chr(0x4E00 + index) for index in range(64))
        template = _template_bytes(map(ord, "?" + PREVIEW), uv_scale=0.2)
        config = self._profile(
            template=template,
            text=large_character_set,
            max_atlas_size=1024,
        )
        deploy = self.root / "deploy"

        with self.assertRaisesRegex(ValueError, "unable to pack atlas within 1024"):
            convert_profiles((config,), self.generated, deploy)

        self.assertFalse(self.generated.exists())
        self.assertFalse(deploy.exists())

    def test_auto_oblique_changes_only_raster_geometry_and_is_deterministic(self):
        plain = self._profile("Plain", "zh_Plain", synthetic_oblique="none")
        oblique = self._profile("Oblique", "zh_Oblique", synthetic_oblique="auto")

        plain_result, oblique_result = convert_profiles(
            (plain, oblique), self.generated
        )
        first_oblique = {
            path.name: path.read_bytes()
            for path in (
                oblique_result.font_path,
                oblique_result.atlas_path,
                oblique_result.manifest_path,
                oblique_result.preview_path,
            )
        }
        repeated = convert_profile(oblique, self.generated)

        plain_manifest = json.loads(plain_result.manifest_path.read_text(encoding="utf-8"))
        oblique_manifest = json.loads(
            oblique_result.manifest_path.read_text(encoding="utf-8")
        )
        self.assertEqual(oblique_manifest["config"]["synthetic_oblique"], "auto")
        self.assertEqual(oblique_manifest["config"]["synthetic_oblique_shear"], 0.20)
        self.assertEqual(plain_manifest["calibration"], oblique_manifest["calibration"])
        self.assertEqual(plain_manifest["relationships"], oblique_manifest["relationships"])
        self.assertEqual(
            [item["advance"] for item in plain_manifest["codepoints"]],
            [item["advance"] for item in oblique_manifest["codepoints"]],
        )
        self.assertEqual(
            [item["box"][1::2] for item in plain_manifest["codepoints"]],
            [item["box"][1::2] for item in oblique_manifest["codepoints"]],
        )
        self.assertTrue(
            any(
                plain_item["box"][::2] != oblique_item["box"][::2]
                for plain_item, oblique_item in zip(
                    plain_manifest["codepoints"], oblique_manifest["codepoints"]
                )
            )
        )
        self.assertNotEqual(plain_result.hashes["atlas"], oblique_result.hashes["atlas"])
        self.assertNotEqual(plain_result.hashes["preview"], oblique_result.hashes["preview"])
        self.assertEqual(
            first_oblique,
            {
                path.name: path.read_bytes()
                for path in (
                    repeated.font_path,
                    repeated.atlas_path,
                    repeated.manifest_path,
                    repeated.preview_path,
                )
            },
        )

    def test_fallback_chain_is_independently_calibrated_manifested_and_primary_first(self):
        config = self._profile(
            preview="AV我",
            text="AV我",
            source_font=ARIAL,
            fallback_source_fonts=(ARIAL, SOURCE_HAN),
            synthetic_oblique="auto",
        )

        result = convert_profile(config, self.generated)

        manifest = json.loads(result.manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(
            manifest["config"]["fallback_source_fonts"],
            ["fallback-1.otf", "fallback-2.otf"],
        )
        self.assertEqual(
            [item["path"] for item in manifest["inputs"]],
            [
                "font-converter.ini",
                "template.font",
                "source.otf",
                "fallback-1.otf",
                "fallback-2.otf",
                "characters.txt",
            ],
        )
        primary, first_fallback, second_fallback = manifest["font_sources"]
        self.assertEqual(primary["role"], "primary")
        self.assertEqual(primary["path"], "source.otf")
        self.assertEqual(primary["sha256"], hashlib.sha256(config.source_font.read_bytes()).hexdigest())
        self.assertIn("U+003F", primary["codepoints"])
        self.assertIn("U+0041", primary["codepoints"])
        self.assertIn("U+0056", primary["codepoints"])
        self.assertEqual(first_fallback["role"], "fallback-1")
        self.assertEqual(first_fallback["path"], "fallback-1.otf")
        self.assertEqual(first_fallback["codepoints"], [])
        self.assertEqual(second_fallback["role"], "fallback-2")
        self.assertEqual(second_fallback["path"], "fallback-2.otf")
        self.assertEqual(
            second_fallback["sha256"],
            hashlib.sha256(config.fallback_source_fonts[1].read_bytes()).hexdigest(),
        )
        self.assertIn("U+6211", second_fallback["codepoints"])
        self.assertTrue(set(primary["codepoints"]).isdisjoint(second_fallback["codepoints"]))
        self.assertEqual(primary["calibration"], manifest["calibration"])
        self.assertEqual(second_fallback["calibration"]["method"], "cjk-ink")
        self.assertGreaterEqual(len(second_fallback["calibration"]["reference_codepoints"]),8)
        primary_set = frozenset(primary["codepoints"])
        for relationship in manifest["relationships"]["kernings"]:
            self.assertTrue(frozenset(relationship[:2]) <= primary_set)
        for relationship in manifest["relationships"]["ligatures"]:
            self.assertTrue(frozenset(relationship) <= primary_set)

    def test_fallback_chain_still_fails_when_every_font_lacks_a_codepoint(self):
        config = self._profile(
            preview="我",
            source_font=ARIAL,
            fallback_source_fonts=(ARIAL, ARIAL),
        )

        with self.assertRaisesRegex(ValueError, r"U\+6211"):
            convert_profile(config, self.generated)
        self.assertFalse(self.generated.exists())

    def test_generated_font_inputs_replace_only_the_primary_charset_and_first_fallback(self):
        config = self._profile(preview="AV", source_font=ARIAL, fallback_source_fonts=(ARIAL, ARIAL))
        subset_dir = self.generated / "fallbacks"
        subset = subset_dir / config.name / config.fallback_source_fonts[0].name
        subset.parent.mkdir(parents=True)
        shutil.copyfile(SOURCE_HAN, subset)
        character_source = self.generated / "characters.txt"
        character_source.write_text("AV我", encoding="utf-8")

        result = convert_profile(config, self.generated, character_source_override=character_source,
                                 generated_fallback_dir=subset_dir)

        manifest = json.loads(result.manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(manifest["font_sources"][1]["codepoints"], ["U+6211"])
        self.assertEqual(manifest["font_sources"][2]["sha256"],
                         hashlib.sha256(config.fallback_source_fonts[1].read_bytes()).hexdigest())
        self.assertEqual((config.directory / "characters.txt").read_text(encoding="utf-8"), "?" + PREVIEW)

    def test_preview_preserves_grayscale_coverage_and_negative_bounds(self):
        glyph = GeneratedGlyph(
            ord("A"), 4, -2, -2, 0, 0, 0, 0, 0, 2, 2, b"\x80" * 4
        )

        preview_bytes = build_preview("A", (glyph,), (), 1.0)

        with Image.open(io.BytesIO(preview_bytes)) as image:
            self.assertEqual(image.getextrema(), (0, 255))
            content = image.crop((0, image.height - 16, image.width, image.height))
            self.assertEqual(content.histogram()[128], 4)
            self.assertGreaterEqual(image.width, len(PREVIEW_LABEL))

    def test_batch_publishes_in_discovery_order_then_deploys_pairs(self):
        self._profile("zeta", "zh_zeta")
        self._profile("Alpha", "zh_Alpha")
        configs = discover_profiles(self.profiles)
        deploy = self.root / "deploy"

        results = convert_profiles(configs, self.generated, deploy)

        self.assertEqual(tuple(result.profile for result in results), ("Alpha", "zeta"))
        self.assertEqual(sorted(path.name for path in deploy.iterdir()), [
            "zh_Alpha.font", "zh_Alpha.ktx", "zh_zeta.font", "zh_zeta.ktx"
        ])

    def test_unknown_content_and_preview_outside_generated_set_fail_without_outputs(self):
        unknown = self._profile(template=b"not-a-font")
        with self.assertRaisesRegex(ValueError, "unknown font format"):
            convert_profile(unknown, self.generated)
        self.assertFalse(self.generated.exists())

        self.profiles.joinpath("Demo").rename(self.profiles / "Unknown")
        config = self._profile("Preview", "zh_Preview", preview="你")
        character_path = config.directory / "characters.txt"
        character_path.write_text(character_path.read_text(encoding="utf-8").replace(PREVIEW, ""), encoding="utf-8")
        config = next(
            item for item in discover_profiles(self.profiles) if item.name == "Preview"
        )
        with self.assertRaisesRegex(ValueError, "preview.*generated"):
            convert_profile(config, self.generated)
        self.assertFalse(self.generated.exists())

    def test_rehashes_every_input_immediately_before_staging(self):
        config = self._profile(fallback_source_fonts=(ARIAL, SOURCE_HAN))
        paths = (
            config.directory / "font-converter.ini",
            config.template_font,
            config.source_font,
            *config.fallback_source_fonts,
            config.directory / "characters.txt",
        )
        for path in paths:
            original = path.read_bytes()

            def mutate(phase, target=path):
                if phase == "before_rehash":
                    target.write_bytes(original + b"x")

            try:
                with self.subTest(path=path.name), mock.patch.object(
                    converter, "_checkpoint", side_effect=mutate
                ):
                    with self.assertRaisesRegex(ValueError, "input changed"):
                        convert_profile(config, self.generated)
            finally:
                path.write_bytes(original)
            self.assertFalse(self.generated.exists())

    def test_streams_non_template_hashes_without_retaining_input_bytes(self):
        config = self._profile()
        template_path = config.template_font.resolve()
        real_read_bytes = Path.read_bytes

        def guarded_read_bytes(path):
            if path.resolve() != template_path:
                raise AssertionError(f"non-template read_bytes: {path.name}")
            return real_read_bytes(path)

        with mock.patch.object(Path, "read_bytes", guarded_read_bytes):
            inputs = converter._read_inputs(config)
            prepared = SimpleNamespace(
                inputs=inputs,
                result=SimpleNamespace(profile=config.name),
            )
            converter._rehash_inputs((prepared,))

        by_path = {item.path: item for item in inputs}
        self.assertEqual(by_path[template_path].data, real_read_bytes(template_path))
        for path, item in by_path.items():
            if path != template_path:
                self.assertIsNone(item.data)

    def test_artifact_validators_release_packed_masks_before_rehash(self):
        config = self._profile()
        packed_references = []
        real_pack = converter.pack_glyphs

        def observe_pack(*arguments, **keywords):
            packed = real_pack(*arguments, **keywords)
            packed_references.append(weakref.ref(packed))
            return packed

        def assert_released(phase):
            if phase == "before_rehash":
                gc.collect()
                self.assertIsNone(packed_references[0]())

        with mock.patch.object(converter, "pack_glyphs", side_effect=observe_pack), mock.patch.object(
            converter, "_checkpoint", side_effect=assert_released
        ):
            convert_profile(config, self.generated)

    def test_batch_reuses_identical_source_content_and_closes_cached_source(self):
        self._profile("Alpha", "zh_Alpha")
        self._profile("Beta", "zh_Beta")
        configs = discover_profiles(self.profiles)
        opened_sources = []
        real_open = converter.SourceFont.open

        def open_source(path):
            source = real_open(path)
            opened_sources.append(source)
            return source

        with mock.patch.object(converter.SourceFont, "open", side_effect=open_source):
            convert_profiles(configs, self.generated)

        self.assertEqual(len(opened_sources), 1)
        self.assertTrue(opened_sources[0]._closed)

    def test_source_cache_distinguishes_hashes_and_closes_on_preparation_failure(self):
        self._profile("Alpha", "zh_Alpha")
        beta = self._profile("Beta", "zh_Beta")
        with beta.source_font.open("ab") as stream:
            stream.write(b"\0")
        configs = discover_profiles(self.profiles)
        opened_sources = []
        real_open = converter.SourceFont.open
        real_rasterize = converter.rasterize
        raster_calls = 0

        def open_source(path):
            source = real_open(path)
            opened_sources.append(source)
            return source

        def fail_second_raster(*arguments, **keywords):
            nonlocal raster_calls
            raster_calls += 1
            if raster_calls == 2:
                raise RuntimeError("injected preparation failure")
            return real_rasterize(*arguments, **keywords)

        with mock.patch.object(
            converter.SourceFont, "open", side_effect=open_source
        ), mock.patch.object(converter, "rasterize", side_effect=fail_second_raster):
            with self.assertRaisesRegex(RuntimeError, "preparation failure"):
                convert_profiles(configs, self.generated)

        self.assertEqual(len(opened_sources), 2)
        self.assertTrue(all(source._closed for source in opened_sources))
        self.assertFalse(self.generated.exists())

    def test_generated_and_deployed_artifacts_validate_only_in_transactions(self):
        config = self._profile()
        deploy = self.root / "deploy"
        real_profile = detect_profile(config.template_font.read_bytes(), "auto")
        font_validations = 0

        class CountingProfile:
            name = real_profile.name

            def parse_template(self, data):
                return real_profile.parse_template(data)

            def build_font(self, template, generated):
                return real_profile.build_font(template, generated)

            def validate_font(self, data, width, height):
                nonlocal font_validations
                font_validations += 1
                return real_profile.validate_font(data, width, height)

        with mock.patch(
            "packages.packager.font_converter.plan.detect_profile", return_value=CountingProfile()
        ), mock.patch.object(
            converter, "_validate_png", wraps=converter._validate_png
        ) as validate_png, mock.patch.object(
            converter, "_manifest_validator", wraps=converter._manifest_validator
        ) as validate_manifest:
            convert_profiles((config,), self.generated, deploy)

        self.assertEqual(font_validations, 4)
        atlas_validations = sum(len(call.args) == 2 for call in validate_png.call_args_list)
        preview_validations = sum(len(call.args) == 1 for call in validate_png.call_args_list)
        self.assertEqual((atlas_validations, preview_validations), (4, 2))
        self.assertEqual(validate_manifest.call_count, 3)

    def test_ini_changed_after_discovery_fails_before_preparation(self):
        config = self._profile()
        ini_path = config.directory / "font-converter.ini"
        ini_path.write_bytes(ini_path.read_bytes() + b"\n")

        with self.assertRaisesRegex(ValueError, "INI changed after discovery"):
            convert_profile(config, self.generated)

        self.assertFalse(self.generated.exists())

    def test_later_profile_artifact_failure_restores_flattened_generated_batch(self):
        self._profile("zeta", "zh_zeta")
        self._profile("Alpha", "zh_Alpha")
        configs = discover_profiles(self.profiles)
        self.generated.mkdir()
        previous = {
            self.generated / f"zh_Alpha{suffix}": f"old-{suffix}".encode("ascii")
            for suffix in (".font", ".ktx", ".manifest.json", ".preview.png")
        }
        for path, data in previous.items():
            path.write_bytes(data)

        def interrupt(phase, path):
            if phase == "after_publish" and path.name == "zh_zeta.manifest.json":
                raise RuntimeError("later profile publication failed")

        with mock.patch("packages.packager.font_converter.publication._checkpoint", side_effect=interrupt):
            with self.assertRaisesRegex(RuntimeError, "later profile publication failed"):
                convert_profiles(configs, self.generated)

        self.assertEqual(
            {path: path.read_bytes() for path in previous},
            previous,
        )
        self.assertFalse(any(path.name.startswith("zh_zeta") for path in self.generated.iterdir()))
        self.assertFalse(any(path.name.startswith(".") for path in self.generated.iterdir()))

    def test_deployment_failure_restores_deploy_but_keeps_committed_generated_outputs(self):
        config = self._profile()
        deploy = self.root / "deploy"
        deploy.mkdir()
        old_font = deploy / "zh_Demo.font"
        old_atlas = deploy / "zh_Demo.ktx"
        old_font.write_bytes(b"old-font")
        old_atlas.write_bytes(b"old-atlas")

        def interrupt(phase, path):
            if path.parent == deploy and phase == "after_publish" and path.suffix == ".font":
                raise RuntimeError("deploy failed")

        with mock.patch("packages.packager.font_converter.publication._checkpoint", side_effect=interrupt):
            with self.assertRaisesRegex(RuntimeError, "deploy failed"):
                convert_profiles((config,), self.generated, deploy)

        self.assertTrue((self.generated / "zh_Demo.font").is_file())
        self.assertTrue((self.generated / "zh_Demo.ktx").is_file())
        self.assertEqual(old_font.read_bytes(), b"old-font")
        self.assertEqual(old_atlas.read_bytes(), b"old-atlas")


if __name__ == "__main__":
    unittest.main()
