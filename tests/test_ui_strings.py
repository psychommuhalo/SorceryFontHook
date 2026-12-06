import json
import struct
import tempfile
import unittest
from pathlib import Path

from packages.packager.validate_release_localization import validate_release_localization
from packages.packager.ui_strings import compile_ui_strings
from packages.template_lab.ui_strings_extract import extract_ui_strings


def _pe_with_constant_strings(extra_strings=()):
    data = bytearray(0xC00)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 0x3C, 0x80)
    struct.pack_into("<4sHH12xH", data, 0x80, b"PE\0\0", 0x14C, 2, 0xE0)
    optional = 0x98
    struct.pack_into("<H", data, optional, 0x10B)
    struct.pack_into("<I", data, optional + 28, 0x400000)
    section_table = optional + 0xE0
    struct.pack_into("<8sIIII", data, section_table, b".rdata", 0x600, 0x1000, 0x600, 0x200)
    struct.pack_into("<8sIIII", data, section_table + 40, b".data", 0x400, 0x2000, 0x400, 0x800)

    strings = [
        b"Cancel", b"DAY", b"DAY %d", b"DAY %d", b"Volume 100%%", b"Gold 100% complete",
        "Caf\u00e9".encode(), b"*** test log", b"%3d: *** error", b"images/frame.png",
        b"file.ktx", b"notes.json", b"main.frag", b"main.vert", b"title.font",
        b"common.obb", b"font.pak", b"https://example.invalid", b"GL_TEXTURE_2D",
        b"SDLWindow", b"NSConstantString", b"loadResource:", b"gameConfiguration",
        b"#abcdef", b"Another class", b"Invalid UTF-8 \xff",
    ] + list(extra_strings)
    cursor = 0x200
    for index, text in enumerate(strings):
        data[cursor:cursor + len(text)] = text
        record = 0x700 if index == 0 else 0x800 + (index - 1) * 12
        isa = 0x410000 if text == b"Another class" else 0x400000
        struct.pack_into("<III", data, record, isa, 0x401000 + cursor - 0x200, len(text))
        cursor += len(text) + 1
    # This tuple points into the middle of a NUL-terminated string.
    struct.pack_into("<III", data, 0xB00, 0x400000, 0x401000, 3)
    return data


def _row(original, translation, stage=1, key="test"):
    return {"key": key, "original": original, "translation": translation, "stage": stage}


class UiStringsExtractTests(unittest.TestCase):
    def test_extracts_winning_class_from_both_sections_and_filters_noise(self):
        with tempfile.TemporaryDirectory() as temp:
            executable = Path(temp) / "game.exe"
            executable.write_bytes(_pe_with_constant_strings())
            rows = extract_ui_strings(executable)
            self.assertEqual(extract_ui_strings(executable), rows)

        self.assertEqual(
            [(row["original"], row["context"]) for row in rows],
            [
                ("Caf\u00e9", "type=exact"),
                ("Cancel", "type=exact"),
                ("DAY", "type=exact"),
                ("DAY %d", "type=format"),
                ("Gold 100% complete", "type=exact"),
                ("Volume 100%%", "type=exact"),
            ],
        )
        for row in rows:
            prefix = "fmt" if row["context"] == "type=format" else "exact"
            self.assertRegex(row["key"], rf"^ui\.{prefix}\.[0-9a-f]{{8}}$")
            self.assertEqual(row["translation"], "")
            self.assertEqual(row["stage"], 0)

    def test_rejects_truncated_executable(self):
        with tempfile.TemporaryDirectory() as temp:
            executable = Path(temp) / "game.exe"
            executable.write_bytes(_pe_with_constant_strings()[:0x200])
            with self.assertRaisesRegex(ValueError, "section exceeds file bounds"):
                extract_ui_strings(executable)

    def test_u_polish_filters_native_noise_and_release_ignores_native_ui(self):
        unwanted = (
            b"AIDefault", b"EnemyWonCombat", b"EnemyWonCombat2", b"GreaterThanOrEqualTo",
            b"LogicContextDiff", b"LogicContextDiff_1",
            b"Baskerville-", b"Helvetica-", b"Baskerville", b"Helvetica",
            b"ShangriLaNF", b"Zapfino", b"<ClassName: ...>", b"GL_", b"OpenGL",
            b"OpenGL extensions:", b"Renderer initialized with OpenGL", b"enabled GL_EXT_texture",
            b"SDL_GL_MakeCurrent...",
            b"Compressed %d bytes", b"Decompressed %d bytes", b"Initializing ",
            b"Missing expansion file", b"Failed to load part", b"No back blocks",
            b"Expecting only letters", b"support@inklestudios.com",
        )
        with tempfile.TemporaryDirectory() as temporary:
            temporary_path = Path(temporary)
            executable = temporary_path / "game.exe"
            executable.write_bytes(_pe_with_constant_strings(unwanted))
            originals = {row["original"] for row in extract_ui_strings(executable)}
            self.assertIn("Cancel", originals)
            self.assertTrue(set(map(bytes.decode, unwanted)).isdisjoint(originals))

            localization = temporary_path / "Localization"
            (localization / "common").mkdir(parents=True)
            (localization / "common/native_ui.json").write_text("[]", encoding="utf-8")
            registry = temporary_path / "registry.json"
            registry.write_text(json.dumps({"translation_paths": [], "entries": [],
                                            "shadowed_entries": []}), encoding="utf-8")
            validate_release_localization(localization, registry)


class UiStringsCompileTests(unittest.TestCase):
    def test_compiles_exact_and_compatible_printf_formats(self):
        rows = [
            _row("Cancel", "\u53d6\u6d88"),
            _row("DAY %d", "\u7b2c %d \u5929"),
            _row("Rate %.1f%% (%ld / %u)", "%.2f%%, %ld / %u"),
            _row("Name: %1$@, ID: %2$08X", "%1$@ (%2$X)"),
            _row("Format %hd %lld %zu %s %c %g", "%hd / %lld / %zu / %s / %c / %g"),
            _row("Literal 100% complete", "100% \u5b8c\u6210"),
        ]
        dictionary, rejected = compile_ui_strings(rows)
        self.assertEqual(rejected, [])
        self.assertEqual(dictionary, {
            "schema": "sorcery-ui-strings/v1",
            "exact": {"Cancel": "\u53d6\u6d88", "Literal 100% complete": "100% \u5b8c\u6210"},
            "format": {row["original"]: row["translation"] for row in rows[1:-1]},
        })

    def test_rejects_unsafe_formats(self):
        for original, translation in [
            ("DAY %d", "Day %@"),
            ("DAY %d", "Day"),
            ("DAY %d", "Day %d%"),
            ("DAY %d", "Day %*d"),
            ("DAY %d", "Day %d %n"),
            ("Value %ld", "Value %d"),
            ("Value %d / %@", "Value %@ / %d"),
            ("%1$d %2$@", "%2$@ %1$d"),
            ("%1$d %2$@", "%1$d %3$@"),
            ("%2$d", "%2$d translated"),
            ("%1$d %d", "%1$d %d translated"),
            ("%1$d %1$@", "%1$d %1$@ translated"),
        ]:
            with self.subTest(original=original, translation=translation):
                dictionary, rejected = compile_ui_strings([_row(original, translation, key="ui.fmt.input")])
                self.assertEqual(dictionary["format"], {})
                self.assertEqual(dictionary["exact"], {})
                self.assertEqual([item["key"] for item in rejected], ["ui.fmt.input"])

    def test_preview_admits_drafts_but_never_overrides_with_empty_or_whitespace(self):
        rows = [
            _row("Draft", "Translated draft", 0),
            _row("Empty", "", 3),
            _row("Whitespace", " ", 3),
            _row("Same", "Same", 3),
            _row("Rejected", "Translation", -1),
        ]
        self.assertEqual(compile_ui_strings(rows)[0]["exact"], {})
        self.assertEqual(compile_ui_strings(rows, preview_templates=True)[0]["exact"], {
            "Draft": "Translated draft",
        })
