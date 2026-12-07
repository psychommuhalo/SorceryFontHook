import tempfile
import unittest
from unittest import mock
from pathlib import Path
import subprocess
import sys

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

from packages.packager.build_profile_fallbacks import build_profile_fallbacks
from packages.packager.font_converter.calibration import REFERENCE_CODEPOINTS, CJK_REFERENCE_CODEPOINTS
from packages.packager.font_converter import publication
from packages.packager.font_converter.source_font import SourceFont, read_font_codepoints


def _glyph():
    pen = TTGlyphPen(None)
    pen.moveTo((100, 100))
    pen.lineTo((900, 100))
    pen.lineTo((900, 900))
    pen.lineTo((100, 900))
    pen.closePath()
    return pen.glyph()


def _write_font(path: Path, codepoints) -> None:
    ordered = tuple(sorted(set(codepoints)))
    glyph_names = [f"uni{codepoint:04X}" for codepoint in ordered]
    glyph_order = [".notdef", *glyph_names]
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder(glyph_order)
    builder.setupCharacterMap(dict(zip(ordered, glyph_names)))
    builder.setupGlyf({name: _glyph() for name in glyph_order})
    builder.setupHorizontalMetrics({name: (1000, 0) for name in glyph_order})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupOS2(
        sTypoAscender=800,
        sTypoDescender=-200,
        sTypoLineGap=0,
        usWinAscent=900,
        usWinDescent=200,
    )
    builder.setupNameTable(
        {
            "familyName": "Fallback Fixture",
            "styleName": "Regular",
            "uniqueFontIdentifier": "FallbackFixture-Regular",
            "fullName": "Fallback Fixture Regular",
            "psName": "FallbackFixture-Regular",
            "version": "Version 1.000",
        }
    )
    builder.setupPost()
    builder.setupMaxp()
    builder.font.recalcTimestamp = False
    builder.font["head"].created = 2082844800
    builder.font["head"].modified = 2082844800
    builder.save(path)


def _write_profile(directory: Path, source_name: str, text: str = "丙⊢") -> None:
    directory.mkdir()
    (directory / "characters.txt").write_text("甲乙\n", encoding="utf-8")
    (directory / "font-converter.ini").write_text(
        "[profile]\n"
        f"source_font={source_name}\n"
        "characters=characters.txt\n"
        "ranges=U+0041-U+0043\n"
        f"text={text}\n"
        "punctuation=\n"
        "fallback=003F\n",
        encoding="utf-8",
    )


class ProfileFallbackBuilderTests(unittest.TestCase):
    def test_primary_owned_cjk_references_survive_in_fallback_for_calibration(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root=Path(temp_dir)
            profiles=root/'profiles';profiles.mkdir()
            profile=profiles/'Example'
            _write_profile(profile,'primary.ttf')
            references=set(CJK_REFERENCE_CODEPOINTS)
            primary=set(REFERENCE_CODEPOINTS)|references|{ord('甲'),0x22A2}
            _write_font(profile/'primary.ttf',primary)
            fallback=root/'source.ttf'
            _write_font(fallback,references|{ord('乙'),ord('丙')})
            result,=build_profile_fallbacks(profiles,fallback,'fallback.otf')
            self.assertEqual(result.primary_missing_count,2)
            with TTFont(result.output_path) as font:
                self.assertEqual(set(font.getBestCmap()),references|{ord('乙'),ord('丙')})

    def test_script_entry_point_can_run_from_repository_root(self):
        repository = Path(__file__).resolve().parents[1]
        completed = subprocess.run(
            [sys.executable, "packages/packager/build_profile_fallbacks.py", "--help"],
            cwd=repository,
            capture_output=True,
            text=True,
            check=False,
        )

        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertIn("--profiles-root", completed.stdout)

    def test_builds_primary_missing_subset_with_references_and_reports_symbol(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            profile = profiles / "Example"
            _write_profile(profile, "primary.ttf")
            primary_codepoints = {ord("A"), ord("甲")}
            _write_font(profile / "primary.ttf", primary_codepoints)

            fallback_path = root / "Baskerville-Regular.otf"
            fallback_codepoints = (
                set(REFERENCE_CODEPOINTS)
                | {ord("乙"), ord("丙"), ord("B"), ord("C")}
            )
            _write_font(fallback_path, fallback_codepoints)

            results = build_profile_fallbacks(
                profiles, fallback_path, "BaskervilleFallback.otf"
            )

            self.assertEqual(len(results), 1)
            result = results[0]
            expected_subset = fallback_codepoints - primary_codepoints
            self.assertEqual(result.profile_name, "Example")
            self.assertEqual(result.subset_count, len(expected_subset))
            self.assertEqual(result.unresolved, (0x22A2,))
            output = profile / "BaskervilleFallback.otf"
            with TTFont(output) as font:
                self.assertEqual(set(font.getBestCmap()), expected_subset)
                self.assertIn("head", font)
                self.assertIn("hhea", font)
                self.assertIn("hmtx", font)
                self.assertIn("name", font)

    def test_builds_loadable_empty_subset_when_primary_covers_everything(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            profile = profiles / "Example"
            _write_profile(profile, "primary.ttf")
            requested = set(REFERENCE_CODEPOINTS) | {
                ord("?"),
                ord("A"),
                ord("B"),
                ord("C"),
                ord("甲"),
                ord("乙"),
                ord("丙"),
                0x22A2,
            }
            _write_font(profile / "primary.ttf", requested)
            fallback = root / "fallback.ttf"
            _write_font(fallback, requested)

            results = build_profile_fallbacks(profiles, fallback, "fallback.otf")

            self.assertEqual(len(results), 1)
            self.assertEqual(results[0].primary_missing_count, 0)
            self.assertEqual(results[0].subset_count, 0)
            self.assertEqual(results[0].unresolved, ())
            output = profile / "fallback.otf"
            with TTFont(output) as font:
                unicode_cmaps = [table for table in font["cmap"].tables if table.isUnicode()]
                self.assertTrue(unicode_cmaps)
                self.assertEqual(font.getBestCmap(), {})
                self.assertTrue(
                    any(
                        record.nameID == 256
                        and record.toUnicode()
                        == "SorceryFontHook build_profile_fallbacks v1"
                        for record in font["name"].names
                    )
                )
            self.assertEqual(read_font_codepoints(output), frozenset())
            with SourceFont.open(output) as source:
                self.assertFalse(source.has_codepoint(ord("A")))

    def test_is_deterministic_and_discovers_profiles_in_name_order(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            fallback_path = root / "fallback.ttf"
            all_codepoints = set(REFERENCE_CODEPOINTS) | {
                ord("甲"),
                ord("乙"),
                ord("丙"),
                ord("A"),
                ord("B"),
                ord("C"),
            }
            _write_font(fallback_path, all_codepoints)
            for name in ("zeta", "Alpha"):
                profile = profiles / name
                _write_profile(profile, "primary.ttf", text="丙")
                _write_font(profile / "primary.ttf", {ord("A"), ord("甲")})

            first = build_profile_fallbacks(profiles, fallback_path, "fallback.otf")
            first_bytes = {
                result.profile_name: result.output_path.read_bytes() for result in first
            }
            second = build_profile_fallbacks(profiles, fallback_path, "fallback.otf")

            self.assertEqual([result.profile_name for result in first], ["Alpha", "zeta"])
            self.assertEqual(
                first_bytes,
                {result.profile_name: result.output_path.read_bytes() for result in second},
            )

    def test_rejects_non_symbol_codepoint_missing_from_fallback(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            profile = profiles / "Example"
            _write_profile(profile, "primary.ttf", text="缺")
            _write_font(profile / "primary.ttf", REFERENCE_CODEPOINTS)
            fallback_path = root / "fallback.ttf"
            _write_font(fallback_path, REFERENCE_CODEPOINTS)

            with self.assertRaisesRegex(ValueError, "U\\+7F3A"):
                build_profile_fallbacks(profiles, fallback_path, "fallback.otf")

    def test_rejects_unsafe_output_name(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            with self.assertRaisesRegex(ValueError, "output name"):
                build_profile_fallbacks(root, root / "fallback.otf", "../fallback.otf")

    def test_rejects_output_that_would_overwrite_primary_input(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            profile = profiles / "Example"
            _write_profile(profile, "primary.ttf")
            primary = profile / "primary.ttf"
            _write_font(primary, set(REFERENCE_CODEPOINTS) | {ord("A"), ord("甲")})
            original = primary.read_bytes()
            fallback = root / "fallback.ttf"
            _write_font(
                fallback,
                set(REFERENCE_CODEPOINTS)
                | {ord("乙"), ord("丙"), ord("B"), ord("C")},
            )

            with self.assertRaisesRegex(ValueError, "output.*input"):
                build_profile_fallbacks(profiles, fallback, "primary.ttf")

            self.assertEqual(primary.read_bytes(), original)

    def test_rejects_unknown_existing_output_file(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            profile = profiles / "Example"
            _write_profile(profile, "primary.ttf")
            _write_font(
                profile / "primary.ttf",
                set(REFERENCE_CODEPOINTS) | {ord("A"), ord("甲")},
            )
            unknown = profile / "fallback.otf"
            unknown.write_bytes(b"not a tool output")
            fallback = root / "fallback.ttf"
            _write_font(
                fallback,
                set(REFERENCE_CODEPOINTS)
                | {ord("乙"), ord("丙"), ord("B"), ord("C")},
            )

            with self.assertRaisesRegex(ValueError, "unknown existing output"):
                build_profile_fallbacks(profiles, fallback, "fallback.otf")

            self.assertEqual(unknown.read_bytes(), b"not a tool output")

    def test_rolls_back_all_profiles_when_later_publication_fails(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            fallback = root / "fallback.ttf"
            _write_font(
                fallback,
                set(REFERENCE_CODEPOINTS)
                | {ord("乙"), ord("丙"), ord("B"), ord("C")},
            )
            for name in ("Alpha", "Beta"):
                profile = profiles / name
                _write_profile(profile, "primary.ttf", text="丙")
                _write_font(
                    profile / "primary.ttf",
                    set(REFERENCE_CODEPOINTS) | {ord("A"), ord("甲")},
                )
            initial = build_profile_fallbacks(profiles, fallback, "fallback.otf")
            old_bytes = {result.output_path: result.output_path.read_bytes() for result in initial}
            for name in ("Alpha", "Beta"):
                (profiles / name / "characters.txt").write_text(
                    "甲乙丙\n", encoding="utf-8"
                )

            published = 0

            def interrupt(phase, path):
                nonlocal published
                if phase == "after_publish":
                    published += 1
                    if published == 2:
                        raise RuntimeError("later fallback publication failed")

            with mock.patch.object(publication, "_checkpoint", side_effect=interrupt):
                with self.assertRaisesRegex(RuntimeError, "later fallback publication failed"):
                    build_profile_fallbacks(profiles, fallback, "fallback.otf")

            self.assertEqual(
                {path: path.read_bytes() for path in old_bytes},
                old_bytes,
            )

    def test_rehashes_every_input_before_publication(self):
        mutations = ("ini", "characters", "primary", "fallback")
        for mutation in mutations:
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory() as temp_dir:
                root = Path(temp_dir)
                profiles = root / "profiles"
                profiles.mkdir()
                profile = profiles / "Example"
                _write_profile(profile, "primary.ttf", text="丙")
                primary = profile / "primary.ttf"
                _write_font(
                    primary,
                    set(REFERENCE_CODEPOINTS) | {ord("A"), ord("甲")},
                )
                fallback = root / "fallback.ttf"
                _write_font(
                    fallback,
                    set(REFERENCE_CODEPOINTS)
                    | {ord("乙"), ord("丙"), ord("B"), ord("C")},
                )
                targets = {
                    "ini": profile / "font-converter.ini",
                    "characters": profile / "characters.txt",
                    "primary": primary,
                    "fallback": fallback,
                }
                real_subset = __import__(
                    "packages.packager.build_profile_fallbacks", fromlist=["_subset_bytes"]
                )._subset_bytes

                def mutate_after_subset(font_path, codepoints):
                    data = real_subset(font_path, codepoints)
                    targets[mutation].write_bytes(targets[mutation].read_bytes() + b"changed")
                    return data

                with mock.patch(
                    "packages.packager.build_profile_fallbacks._subset_bytes",
                    side_effect=mutate_after_subset,
                ):
                    with self.assertRaisesRegex(ValueError, "input changed"):
                        build_profile_fallbacks(profiles, fallback, "fallback.otf")

                self.assertFalse((profile / "fallback.otf").exists())

    def test_bootstraps_and_recovers_configured_self_output_when_missing(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            profile = profiles / "Example"
            _write_profile(profile, "primary.ttf", text="丙")
            ini = profile / "font-converter.ini"
            ini.write_text(
                ini.read_text(encoding="utf-8").replace(
                    "fallback=003F\n",
                    "fallback_source_fonts=fallback.otf\nfallback=003F\n",
                ),
                encoding="utf-8",
            )
            _write_font(
                profile / "primary.ttf",
                set(REFERENCE_CODEPOINTS) | {ord("A"), ord("甲")},
            )
            fallback = root / "fallback.ttf"
            _write_font(
                fallback,
                set(REFERENCE_CODEPOINTS)
                | {ord("乙"), ord("丙"), ord("B"), ord("C")},
            )

            first = build_profile_fallbacks(profiles, fallback, "fallback.otf")
            expected = first[0].output_path.read_bytes()
            first[0].output_path.unlink()
            second = build_profile_fallbacks(profiles, fallback, "fallback.otf")

            self.assertEqual(second[0].output_path.read_bytes(), expected)

    def test_rejects_output_replaced_after_subset_generation_without_updating_batch(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            profiles = root / "profiles"
            profiles.mkdir()
            fallback = root / "fallback.ttf"
            _write_font(
                fallback,
                set(REFERENCE_CODEPOINTS)
                | {ord("乙"), ord("丙"), ord("B"), ord("C")},
            )
            for name in ("Alpha", "Beta"):
                profile = profiles / name
                _write_profile(profile, "primary.ttf", text="丙")
                _write_font(
                    profile / "primary.ttf",
                    set(REFERENCE_CODEPOINTS) | {ord("A"), ord("甲")},
                )
            initial = build_profile_fallbacks(profiles, fallback, "fallback.otf")
            outputs = {result.profile_name: result.output_path for result in initial}
            beta_original = outputs["Beta"].read_bytes()
            for name in ("Alpha", "Beta"):
                ini = profiles / name / "font-converter.ini"
                ini.write_text(
                    ini.read_text(encoding="utf-8").replace(
                        "fallback=003F\n",
                        "fallback_source_fonts=fallback.otf\nfallback=003F\n",
                    ),
                    encoding="utf-8",
                )
            _write_font(
                profiles / "Beta" / "primary.ttf",
                set(REFERENCE_CODEPOINTS) | {ord("A"), ord("B"), ord("甲")},
            )
            real_subset = __import__(
                "packages.packager.build_profile_fallbacks", fromlist=["_subset_bytes"]
            )._subset_bytes
            calls = 0

            def replace_after_last_subset(font_path, codepoints):
                nonlocal calls
                data = real_subset(font_path, codepoints)
                calls += 1
                if calls == 1:
                    outputs["Alpha"].write_bytes(b"unknown replacement")
                return data

            with mock.patch(
                "packages.packager.build_profile_fallbacks._subset_bytes",
                side_effect=replace_after_last_subset,
            ):
                with self.assertRaisesRegex(ValueError, "output changed"):
                    build_profile_fallbacks(profiles, fallback, "fallback.otf")

            self.assertEqual(outputs["Alpha"].read_bytes(), b"unknown replacement")
            self.assertEqual(outputs["Beta"].read_bytes(), beta_original)
            self.assertEqual(calls, 1)


if __name__ == "__main__":
    unittest.main()
