import dataclasses
import hashlib
import tempfile
import unittest
from pathlib import Path

from packages.packager.font_converter.charset import TextSource, collect_codepoints
from packages.packager.font_converter.profile_config import (
    STANDARD_CJK_PUNCTUATION,
    discover_profiles,
    profile_with_inputs,
    select_profiles,
)


INI = """[profile]
format=auto
template_font=template.font
source_font=source.otf
output_name=demo_font
size=auto
characters=characters.txt
ranges=4E00-4E01
punctuation=standard-cjk
fallback=003F
preview_text=我能吞下玻璃而不伤身体，。！？“”（）
"""


class ProfileConfigTests(unittest.TestCase):
    def _root(self, ini=INI, name="Demo"):
        root = Path(tempfile.mkdtemp())
        profile = root / name
        profile.mkdir()
        (profile / "template.font").write_bytes(b"template")
        (profile / "source.otf").write_bytes(b"font")
        (profile / "fallback.ttf").write_bytes(b"fallback")
        (profile / "fallback-2.otf").write_bytes(b"fallback-2")
        (profile / "fallback.txt").write_bytes(b"fallback")
        (profile / "characters.txt").write_text("AB", encoding="utf-8")
        (profile / "font-converter.ini").write_text(ini, encoding="utf-8")
        return root

    def test_discovers_profile_and_orders_sources_with_builtin_punctuation(self):
        config = discover_profiles(self._root())[0]
        self.assertEqual(config.pixel_size, None)
        self.assertEqual(config.directory.name, "Demo")
        codepoints = collect_codepoints(config.sources, config.fallback)
        self.assertEqual(codepoints[:4], (0x41, 0x42, 0x4E00, 0x4E01))
        self.assertIn(0x3F, codepoints)
        self.assertIn(ord("、"), codepoints)

    def test_loads_shared_fonts_and_character_tables_with_an_independent_override(self):
        ini = INI.replace("source_font=source.otf", "source_font=../../font-shared/source.otf")
        ini = ini.replace("size=auto", "size=auto\nfallback_source_fonts=../../font-shared/fallback.ttf")
        ini = ini.replace("characters=characters.txt", "characters=characters.txt,7000+symbols.txt")
        profiles = self._root(ini)
        shared = profiles / "config" / "font-shared"
        production = shared.parent / "font-profiles"
        shared.mkdir(parents=True)
        production.mkdir()
        directory = (profiles / "Demo").rename(production / "Demo")
        (directory / "source.otf").rename(shared / "source.otf")
        (directory / "fallback.ttf").rename(shared / "fallback.ttf")
        (directory / "characters.txt").rename(shared / "characters.txt")
        (shared / "7000+symbols.txt").write_text("⊢", encoding="utf-8")

        config = discover_profiles(production)[0]
        self.assertEqual(config.source_font, shared / "source.otf")
        self.assertEqual(config.fallback_source_fonts, (shared / "fallback.ttf",))
        self.assertEqual(tuple(Path(value.value) for value in config.sources[:2]),
                         (shared / "characters.txt", shared / "7000+symbols.txt"))
        self.assertIn(ord("⊢"), collect_codepoints(config.sources, config.fallback))
        override = profiles / "generated" / "characters.txt"
        override.parent.mkdir()
        override.write_text("Z", encoding="utf-8")
        fallback_root = profiles / "generated" / "fallbacks"
        effective = profile_with_inputs(config, override, fallback_root)
        self.assertEqual(tuple(Path(value.value) for value in effective.sources[:2]),
                         (override, shared / "7000+symbols.txt"))
        self.assertEqual(effective.fallback_source_fonts, (fallback_root / "Demo" / "fallback.ttf",))

    def test_direct_text_follows_files_and_ranges_and_precedes_punctuation(self):
        ini = INI.replace(
            "punctuation=standard-cjk",
            "text=一丁我能\npunctuation=standard-cjk",
        )
        config = discover_profiles(self._root(ini))[0]

        self.assertEqual(
            config.sources,
            (
                TextSource("file", str(config.directory / "characters.txt")),
                TextSource("range", "4E00-4E01"),
                TextSource("text", "一丁我能"),
                TextSource("text", STANDARD_CJK_PUNCTUATION),
            ),
        )
        self.assertEqual(
            collect_codepoints(config.sources, config.fallback)[:6],
            (ord("A"), ord("B"), 0x4E00, 0x4E01, ord("我"), ord("能")),
        )

    def test_direct_text_alone_is_valid_input(self):
        ini = (
            INI.replace("characters=characters.txt", "characters=")
            .replace("ranges=4E00-4E01", "ranges=")
            .replace(
                "punctuation=standard-cjk",
                "text=我能\npunctuation=",
            )
            .replace("preview_text=我能吞下玻璃而不伤身体，。！？“”（）", "preview_text=我能")
        )

        config = discover_profiles(self._root(ini))[0]

        self.assertEqual(config.sources, (TextSource("text", "我能"),))
        self.assertEqual(
            collect_codepoints(config.sources, config.fallback),
            (0x003F, ord("我"), ord("能")),
        )

    def test_absent_and_whitespace_only_direct_text_add_no_source(self):
        whitespace_ini = INI.replace(
            "punctuation=standard-cjk",
            "text=   \npunctuation=standard-cjk",
        )

        for ini in (INI, whitespace_ini):
            with self.subTest(ini=ini):
                sources = discover_profiles(self._root(ini))[0].sources
                self.assertEqual(tuple(source.kind for source in sources), ("file", "range", "text"))
                self.assertEqual(sources[1], TextSource("range", "4E00-4E01"))
                self.assertEqual(sources[2].value, STANDARD_CJK_PUNCTUATION)

    def test_rejects_invalid_direct_text_with_source_context(self):
        for text, message in (("\x01", "U\\+0001.*control"), ("😀", "U\\+1F600.*outside the BMP")):
            ini = (
                INI.replace("characters=characters.txt", "characters=")
                .replace("ranges=4E00-4E01", "ranges=")
                .replace("punctuation=standard-cjk", f"text={text}\npunctuation=")
                .replace("preview_text=我能吞下玻璃而不伤身体，。！？“”（）", "preview_text=我")
            )
            with self.subTest(text=text), self.assertRaisesRegex(
                ValueError, rf"text source 1 character 1: {message}"
            ):
                discover_profiles(self._root(ini))

    def test_direct_text_key_keeps_exact_case_and_duplicate_rules(self):
        standalone = INI.replace(
            "punctuation=standard-cjk",
            "Text=我\npunctuation=standard-cjk",
        )
        duplicate = INI.replace(
            "punctuation=standard-cjk",
            "text=我\nTEXT=能\npunctuation=standard-cjk",
        )

        with self.assertRaisesRegex(ValueError, "unknown"):
            discover_profiles(self._root(standalone))
        with self.assertRaisesRegex(ValueError, "case-fold duplicate"):
            discover_profiles(self._root(duplicate))

    def test_retains_hash_of_exact_ini_bytes_parsed_at_discovery(self):
        root = self._root()
        path = root / "Demo" / "font-converter.ini"
        expected = hashlib.sha256(path.read_bytes()).hexdigest()

        config = discover_profiles(root)[0]
        path.write_bytes(path.read_bytes() + b"\n")

        self.assertEqual(config.ini_sha256, expected)

    def test_size_accepts_positive_integer_and_fallback_is_inserted_when_absent(self):
        ini = INI.replace("size=auto", "size=28").replace("fallback=003F", "fallback=0043")
        config = discover_profiles(self._root(ini))[0]
        self.assertEqual(config.pixel_size, 28)
        self.assertEqual(config.line_height_mode, "template")
        self.assertEqual(config.synthetic_oblique, "none")
        self.assertEqual(collect_codepoints(config.sources, config.fallback)[:3], (0x43, 0x41, 0x42))

    def test_atlas_density_and_cap_are_strict_and_default_safe(self):
        default = discover_profiles(self._root())[0]
        self.assertEqual(default.atlas_density, 1.0)
        self.assertEqual(default.max_atlas_size, 4096)

        configured = discover_profiles(
            self._root(
                INI.replace(
                    "size=auto",
                    "size=auto\natlas_density=0.5\nmax_atlas_size=2048",
                )
            )
        )[0]
        self.assertEqual(configured.atlas_density, 0.5)
        self.assertEqual(configured.max_atlas_size, 2048)

        for key, value in (
            ("atlas_density", "0"),
            ("atlas_density", "1.01"),
            ("atlas_density", "nan"),
            ("atlas_density", "inf"),
            ("max_atlas_size", "8192"),
            ("max_atlas_size", "3000"),
        ):
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                discover_profiles(
                    self._root(
                        INI.replace("size=auto", f"size=auto\n{key}={value}")
                    )
                )

    def test_synthetic_oblique_accepts_only_none_or_auto(self):
        for value in ("none", "auto"):
            ini = INI.replace("size=auto", f"size=auto\nsynthetic_oblique={value}")
            with self.subTest(value=value):
                config = discover_profiles(self._root(ini))[0]
                self.assertEqual(config.synthetic_oblique, value)

        for value in ("", "AUTO", "0.20", "italic"):
            ini = INI.replace("size=auto", f"size=auto\nsynthetic_oblique={value}")
            with self.subTest(value=value), self.assertRaisesRegex(
                ValueError, "synthetic_oblique"
            ):
                discover_profiles(self._root(ini))

    def test_synthetic_bold_accepts_only_none_or_auto(self):
        self.assertEqual(discover_profiles(self._root())[0].synthetic_bold, "none")
        for value in ("none", "auto"):
            ini = INI.replace("size=auto", f"size=auto\nsynthetic_bold={value}")
            self.assertEqual(discover_profiles(self._root(ini))[0].synthetic_bold, value)
        for value in ("", "AUTO", "bold", "1"):
            ini = INI.replace("size=auto", f"size=auto\nsynthetic_bold={value}")
            with self.assertRaisesRegex(ValueError, "synthetic_bold"):
                discover_profiles(self._root(ini))

    def test_ordered_fallback_source_fonts_are_strict_and_default_to_empty(self):
        config = discover_profiles(self._root())[0]
        self.assertEqual(config.fallback_source_fonts, ())

        configured = discover_profiles(
            self._root(
                INI.replace(
                    "source_font=source.otf",
                    "source_font=source.otf\nfallback_source_fonts=fallback.ttf, fallback-2.otf",
                )
            )
        )[0]
        self.assertEqual(
            tuple(path.name for path in configured.fallback_source_fonts),
            ("fallback.ttf", "fallback-2.otf"),
        )

        for value, message in (
            ("../fallback.ttf", "path"),
            (r"C:\\fallback.ttf", "path"),
            ("missing.ttf", "does not exist"),
            ("fallback.txt", "suffix"),
            ("fallback.ttf,,fallback-2.otf", "empty comma"),
        ):
            ini = INI.replace(
                "source_font=source.otf",
                f"source_font=source.otf\nfallback_source_fonts={value}",
            )
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, message):
                discover_profiles(self._root(ini))

    def test_line_height_accepts_optional_template_or_auto_mode(self):
        for value in ("template", "auto"):
            ini = INI.replace("size=auto", f"size=24\nline_height={value}")
            with self.subTest(value=value):
                config = discover_profiles(self._root(ini))[0]
                self.assertEqual(config.line_height_mode, value)

        with self.assertRaisesRegex(ValueError, "line_height"):
            discover_profiles(
                self._root(INI.replace("size=auto", "size=24\nline_height=large"))
            )

    def test_output_name_uses_exact_hook_resource_contract(self):
        config = discover_profiles(self._root(INI.replace("output_name=demo_font", "output_name=_demo-font")))[0]
        self.assertEqual(config.output_name, "_demo-font")

    def test_discovery_is_sorted_and_selection_is_unambiguous(self):
        root = self._root(name="zeta")
        self._root_profile_copy(root, "Alpha")
        profiles = discover_profiles(root)
        self.assertEqual([p.name for p in profiles], ["Alpha", "zeta"])
        self.assertEqual(select_profiles(profiles, "zeta", False)[0].name, "zeta")
        self.assertEqual(len(select_profiles(profiles, None, True)), 2)
        with self.assertRaises(ValueError):
            select_profiles(profiles, "zeta", True)
        with self.assertRaises(ValueError):
            select_profiles(profiles, None, False)
        duplicate = dataclasses.replace(profiles[0])
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            select_profiles((profiles[0], duplicate), profiles[0].name, False)

    def test_discovers_all_ten_sibling_profiles(self):
        names = (
            "Baskerville", "Baskerville-Bold", "Baskerville-Italic",
            "Baskerville-BoldItalic", "Helvetica", "Helvetica-Bold",
            "Helvetica-Oblique", "Journal", "ShangriLaNF", "Zapfino",
        )
        root = self._root(name=names[0])
        first_ini = root / names[0] / "font-converter.ini"
        first_ini.write_text(INI.replace("demo_font", names[0]), encoding="utf-8")
        for name in names[1:]:
            self._root_profile_copy(root, name)
        self.assertEqual(
            [profile.name for profile in discover_profiles(root)],
            sorted(names, key=lambda value: (value.casefold(), value)),
        )

    def _root_profile_copy(self, root, name):
        source_profile = next(entry for entry in root.iterdir() if entry.is_dir())
        profile = root / name
        profile.mkdir()
        for filename in ("template.font", "source.otf", "characters.txt"):
            source = source_profile / filename
            target = profile / filename
            target.write_bytes(source.read_bytes()) if filename != "characters.txt" else target.write_text("AB", encoding="utf-8")
        (profile / "font-converter.ini").write_text(INI.replace("demo_font", name), encoding="utf-8")

    def test_rejects_unknown_duplicate_unsafe_and_missing_values(self):
        cases = (
            (INI + "\nunknown=value\n", "unknown"),
            (INI.replace("source_font=source.otf", "source_font=source.ttf\nsource_font=source.otf"), "duplicate"),
            (INI.replace("source_font=source.otf", "SOURCE_FONT=source.ttf\nsource_font=source.otf"), "case duplicate"),
            (INI.replace("source_font=source.otf", "source_font=../source.otf"), "path"),
            (INI.replace("source_font=source.otf", "source_font=C:\\source.otf"), "absolute path"),
            (INI.replace("characters=characters.txt", "characters=missing.txt"), "missing"),
            (INI.replace("source_font=source.otf", "source_font=source.txt"), "suffix"),
            (INI.replace("output_name=demo_font", "output_name=bad/name"), "output"),
            (INI.replace("size=auto", "size=0"), "zero size"),
            (INI.replace("size=auto", "size=1.5"), "fractional size"),
            (INI.replace("punctuation=standard-cjk", "punctuation=other"), "punctuation"),
        )
        for ini, label in cases:
            with self.subTest(label=label), self.assertRaises(ValueError):
                discover_profiles(self._root(ini))

    def test_rejects_standalone_case_variant_key_as_unknown(self):
        ini = INI.replace("source_font=source.otf", "SOURCE_FONT=source.otf")
        with self.assertRaisesRegex(ValueError, "unknown"):
            discover_profiles(self._root(ini))

    def test_rejects_case_fold_duplicate_key_explicitly(self):
        ini = INI.replace("source_font=source.otf", "SOURCE_FONT=source.ttf\nsource_font=source.otf")
        with self.assertRaisesRegex(ValueError, "case-fold duplicate"):
            discover_profiles(self._root(ini))

    def test_rejects_missing_key_default_and_extra_section(self):
        cases = (
            INI.replace("format=auto\n", ""),
            "[DEFAULT]\nextra=value\n" + INI,
            INI + "\n[extra]\nvalue=test\n",
        )
        for ini in cases:
            with self.subTest(ini=ini), self.assertRaises(ValueError):
                discover_profiles(self._root(ini))

    def test_rejects_invalid_utf8_ini_including_surrogate_text(self):
        cases = (
            b"[profile]\nformat=auto\n\xff",
            b"[profile]\nformat=auto\ntext=\xed\xa0\x80\n",
        )
        for data in cases:
            root = self._root()
            (root / "Demo" / "font-converter.ini").write_bytes(data)
            with self.subTest(data=data), self.assertRaisesRegex(ValueError, "invalid profile INI"):
                discover_profiles(root)

    def test_rejects_existing_template_with_wrong_suffix(self):
        root = self._root(INI.replace("template_font=template.font", "template_font=template.txt"))
        (root / "Demo" / "template.txt").write_bytes(b"template")
        with self.assertRaisesRegex(ValueError, "suffix"):
            discover_profiles(root)

    def test_rejects_character_traversal_and_absolute_paths(self):
        root = self._root()
        outside = root / "outside.txt"
        outside.write_text("AB", encoding="utf-8")
        ini_path = root / "Demo" / "font-converter.ini"
        for value in ("../outside.txt", str(outside.resolve())):
            ini_path.write_text(INI.replace("characters=characters.txt", f"characters={value}"), encoding="utf-8")
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "path"):
                discover_profiles(root)

    def test_rejects_invalid_codepoints_and_preview(self):
        for value in ("0000", "D800", "110000"):
            ini = INI.replace("fallback=003F", f"fallback={value}")
            with self.subTest(value=value), self.assertRaises(ValueError):
                discover_profiles(self._root(ini))
        with self.assertRaises(ValueError):
            discover_profiles(self._root(INI.replace("preview_text=我能", "preview_text=我\n能")))
        for preview in ("", "😀"):
            with self.subTest(preview=preview), self.assertRaises(ValueError):
                discover_profiles(self._root(INI.replace("preview_text=我能吞下玻璃而不伤身体，。！？“”（）", f"preview_text={preview}")))

    def test_rejects_invalid_ranges(self):
        for value in ("0000", "D800", "110000"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                discover_profiles(self._root(INI.replace("ranges=4E00-4E01", f"ranges={value}")))

    def test_duplicate_output_names_are_rejected(self):
        root = self._root()
        self._root_profile_copy(root, "Other")
        other_ini = (root / "Other" / "font-converter.ini").read_text(encoding="utf-8")
        (root / "Other" / "font-converter.ini").write_text(other_ini.replace("output_name=Other", "output_name=demo_font"), encoding="utf-8")
        with self.assertRaises(ValueError):
            discover_profiles(root)

    def test_case_only_output_name_collision_is_rejected(self):
        root = self._root()
        self._root_profile_copy(root, "Other")
        path = root / "Other" / "font-converter.ini"
        path.write_text(path.read_text(encoding="utf-8").replace("output_name=Other", "output_name=DEMO_FONT"), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "duplicate output_name"):
            discover_profiles(root)


if __name__ == "__main__":
    unittest.main()
