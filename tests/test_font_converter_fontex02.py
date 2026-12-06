import dataclasses
import math
from pathlib import Path
import struct
import unittest

from packages.packager.font_converter.format_profiles.base import (
    GeneratedFont,
    GeneratedKerning,
    GeneratedLigature,
)
from packages.packager.font_converter.format_profiles.fontex02 import Fontex02Profile
from packages.packager.font_converter.model import GeneratedGlyph


HEADER = struct.Struct("<8s HHH hh HHH f hh")
GLYPH = struct.Struct("<I hhhhh HHH")
LIGATURE = struct.Struct("<II HH")
KERNING = struct.Struct("<II hH")
TEMPLATE_ROOT = Path(r"D:\SteamLibrary\steamapps\common\Sorcery!\unpacked\common")
TEMPLATE_NAMES = (
    "Baskerville-Bold.font",
    "Baskerville-BoldItalic.font",
    "Baskerville-Italic.font",
    "Baskerville.font",
    "Helvetica-Bold.font",
    "Helvetica-Oblique.font",
    "Helvetica.font",
    "Journal.font",
    "ShangriLaNF.font",
    "Zapfino.font",
)


def make_font(
    glyphs=None,
    ligatures=None,
    kernings=None,
    *,
    line_height=128,
    baseline=-32,
    padding=2,
    units_per_em=64,
    atlas_size=64,
    uv_scale=0.5,
    missing=(17, -23),
):
    if glyphs is None:
        glyphs = (
            (0x41, 128, -4, -8, 60, 56, 0, 0, 7),
            (0x42, 96, 0, 0, 64, 64, 32, 0, 9),
            (0xFB01, 128, 0, 0, 64, 64, 0, 32, 9),
        )
    if ligatures is None:
        ligatures = ((0x41, 0x42, 0xFB01, 11),)
    if kernings is None:
        kernings = ((0x41, 0x42, -3, 12),)
    header = HEADER.pack(
        b"fontex02",
        len(glyphs),
        len(ligatures),
        len(kernings),
        line_height,
        baseline,
        padding,
        units_per_em,
        atlas_size,
        uv_scale,
        *missing,
    )
    return b"".join(
        (
            header,
            *(GLYPH.pack(*record) for record in glyphs),
            *(LIGATURE.pack(*record) for record in ligatures),
            *(KERNING.pack(*record) for record in kernings),
        )
    )


def generated_glyph(codepoint, *, texture_x=0, texture_y=0, tail=7):
    return GeneratedGlyph(
        codepoint=codepoint,
        x_advance=128,
        offset_x=0,
        offset_y=0,
        box_right=64,
        box_bottom=64,
        texture_x=texture_x,
        texture_y=texture_y,
        tail=tail,
        mask_width=1,
        mask_height=1,
        mask_bytes=b"x",
    )


class Fontex02ParserTests(unittest.TestCase):
    def setUp(self):
        self.profile = Fontex02Profile()

    def test_struct_layouts_are_exact_little_endian_sizes(self):
        self.assertEqual((HEADER.size, GLYPH.size, LIGATURE.size, KERNING.size), (32, 20, 12, 12))

    def test_rejects_truncated_header_and_bad_length_equation(self):
        with self.assertRaisesRegex(ValueError, "truncated header"):
            self.profile.parse_template(b"fontex02")
        with self.assertRaisesRegex(ValueError, "length"):
            self.profile.parse_template(make_font() + b"\0")
        with self.assertRaisesRegex(ValueError, "length"):
            self.profile.parse_template(make_font()[:-1])

    def test_rejects_zero_glyph_count_and_duplicate_codepoints(self):
        empty = make_font(glyphs=(), ligatures=(), kernings=())
        with self.assertRaisesRegex(ValueError, "glyph count"):
            self.profile.parse_template(empty)
        duplicate = make_font(
            glyphs=(
                (0x41, 64, 0, 0, 64, 64, 0, 0, 1),
                (0x41, 64, 0, 0, 64, 64, 1, 0, 1),
            ),
            ligatures=(),
            kernings=(),
        )
        with self.assertRaisesRegex(ValueError, "duplicate glyph"):
            self.profile.parse_template(duplicate)

    def test_rejects_invalid_metrics_uv_and_atlas_dimensions(self):
        invalid_fonts = (
            (make_font(line_height=0), "line height"),
            (make_font(uv_scale=0.0), "UV scale"),
            (make_font(uv_scale=math.inf), "UV scale"),
            (make_font(units_per_em=0), "units per em"),
            (make_font(atlas_size=0), "atlas size"),
            (
                make_font(
                    glyphs=((0x41, 64, 5, 0, 4, 64, 0, 0, 1),),
                    ligatures=(),
                    kernings=(),
                ),
                "rectangle",
            ),
            (
                make_font(
                    glyphs=((0x41, 64, 0, 0, 64, 64, 64, 0, 1),),
                    ligatures=(),
                    kernings=(),
                ),
                "outside atlas",
            ),
        )
        for font_bytes, message in invalid_fonts:
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                if message == "outside atlas":
                    self.profile.validate_font(font_bytes, 64, 64)
                else:
                    self.profile.parse_template(font_bytes)

    def test_rejects_missing_and_duplicate_relationship_codepoints(self):
        cases = (
            make_font(ligatures=((0x41, 0x43, 0xFB01, 0),)),
            make_font(ligatures=((0x41, 0x42, 0x43, 0),)),
            make_font(kernings=((0x41, 0x43, -1, 0),)),
            make_font(ligatures=((0x41, 0x42, 0xFB01, 0), (0x41, 0x42, 0xFB01, 1))),
            make_font(kernings=((0x41, 0x42, -1, 0), (0x41, 0x42, -2, 1))),
        )
        for font_bytes in cases:
            with self.subTest(size=len(font_bytes)), self.assertRaisesRegex(ValueError, "relationship"):
                self.profile.parse_template(font_bytes)

    def test_all_ten_audited_templates_parse_including_non_bmp_glyphs(self):
        parsed = {
            name: self.profile.parse_template((TEMPLATE_ROOT / name).read_bytes())
            for name in TEMPLATE_NAMES
        }
        self.assertEqual(set(parsed), set(TEMPLATE_NAMES))
        self.assertTrue(any(codepoint > 0xFFFF for codepoint in parsed["Baskerville.font"].codepoint_to_index))
        self.assertEqual(parsed["Baskerville.font"].index_to_codepoint[0], 10)
        with self.assertRaises(TypeError):
            parsed["Baskerville.font"].codepoint_to_index[0x41] = 0

    def test_audited_header_fields_match_known_templates(self):
        expected = {
            "Baskerville.font": (200, 5, 425, 1839, -504, 0, 2048, 1024, 0x3D595600),
            "Helvetica-Bold.font": (190, 5, 98, 975, -217, 29, 1000, 1024, 0x3DD61880),
            "Journal.font": (170, 2, 798, 954, -378, 0, 1000, 1024, 0x3E13C580),
            "ShangriLaNF.font": (164, 0, 169, 742, -300, 0, 1000, 1024, 0x3E215B80),
            "Zapfino.font": (178, 4, 441, 750, -601, 0, 400, 1024, 0x3E024780),
        }
        for name, values in expected.items():
            template = self.profile.parse_template((TEMPLATE_ROOT / name).read_bytes())
            header = template.header
            actual = (
                header.glyph_count,
                header.ligature_count,
                header.kerning_count,
                header.line_height,
                header.baseline,
                header.padding,
                header.units_per_em,
                header.atlas_size,
                header.uv_bits,
            )
            with self.subTest(name=name):
                self.assertEqual(actual, values)

    def test_header_names_distinguish_units_per_em_from_square_atlas_size(self):
        template = self.profile.parse_template(
            make_font(units_per_em=2048, atlas_size=1024)
        )
        self.assertEqual(template.header.units_per_em, 2048)
        self.assertEqual(template.header.atlas_size, 1024)

    def test_serializer_preserves_units_per_em_and_only_rewrites_atlas_size(self):
        template_bytes = make_font(units_per_em=2048, atlas_size=1024)
        template = self.profile.parse_template(template_bytes)
        generated = GeneratedFont(
            glyphs=(generated_glyph(0x41),),
            ligatures=(),
            kernings=(),
            atlas_width=128,
            atlas_height=128,
        )
        output = self.profile.build_font(template, generated)
        self.assertEqual(output[20:22], template_bytes[20:22])
        self.assertEqual(output[22:24], struct.pack("<H", 128))
        self.assertEqual(output[:8], template_bytes[:8])
        self.assertEqual(output[14:22], template_bytes[14:22])
        self.assertEqual(output[24:32], template_bytes[24:32])

    def test_rejects_non_square_png_dimensions_and_generated_atlas(self):
        with self.assertRaisesRegex(ValueError, "square"):
            GeneratedFont(
                glyphs=(generated_glyph(0x41),),
                ligatures=(),
                kernings=(),
                atlas_width=128,
                atlas_height=96,
            )
        template_bytes = make_font(units_per_em=2048, atlas_size=1024)
        with self.assertRaisesRegex(ValueError, "square"):
            self.profile.validate_font(template_bytes, 128, 96)

    def test_rejects_png_side_that_disagrees_with_header_atlas_size(self):
        template_bytes = make_font(units_per_em=2048, atlas_size=1024)
        with self.assertRaisesRegex(ValueError, "atlas size"):
            self.profile.validate_font(template_bytes, 2048, 2048)

    def test_calibration_target_uses_exact_uv_bits_and_excludes_ligature_results_from_tail_mode(self):
        template = self.profile.parse_template(make_font())
        target = template.calibration_target()
        uv_scale = struct.unpack("<f", struct.pack("<I", target.uv_bits))[0]
        self.assertEqual(target.regular_tail, 7)
        self.assertEqual(target.uv_scale, uv_scale)
        self.assertEqual(target.references[0x41].advance_px, 128 * uv_scale)
        self.assertEqual(
            dataclasses.astuple(target.references[0x41].box_px),
            (-4 * uv_scale, -8 * uv_scale, 60 * uv_scale, 56 * uv_scale),
        )

    def test_negative_signed_advance_roundtrips_through_parser_and_serializer(self):
        template = self.profile.parse_template(
            make_font(
                glyphs=((0x41, -123, 0, 0, 64, 64, 0, 0, 7),),
                ligatures=(),
                kernings=(),
            )
        )
        generated = GeneratedFont(
            glyphs=(dataclasses.replace(generated_glyph(0x41), x_advance=-321),),
            ligatures=(),
            kernings=(),
            atlas_width=64,
            atlas_height=64,
        )
        output = self.profile.build_font(template, generated)
        self.assertEqual(template.glyphs[0].x_advance, -123)
        self.assertEqual(self.profile.parse_template(output).glyphs[0].x_advance, -321)


class Fontex02SerializerTests(unittest.TestCase):
    def setUp(self):
        self.profile = Fontex02Profile()
        self.template_bytes = make_font()
        self.template = self.profile.parse_template(self.template_bytes)

    def make_generated(self):
        return GeneratedFont(
            glyphs=(
                generated_glyph(0x42, texture_x=0),
                generated_glyph(0x41, texture_x=2),
                generated_glyph(0xFB01, texture_x=4, tail=19),
            ),
            ligatures=(GeneratedLigature(0x41, 0x42, 0xFB01, 21),),
            kernings=(GeneratedKerning(0x41, 0x42, -5, 22),),
            atlas_width=128,
            atlas_height=128,
        )

    def test_serializes_generated_order_and_preserves_coupled_header_and_uv_bits(self):
        output = self.profile.build_font(self.template, self.make_generated())
        header = HEADER.unpack_from(output)
        self.assertEqual(header[1:4], (3, 1, 1))
        self.assertEqual(header[4:7], HEADER.unpack_from(self.template_bytes)[4:7])
        self.assertEqual(header[7:9], (64, 128))
        self.assertEqual(output[24:28], self.template_bytes[24:28])
        self.assertEqual(header[10:12], HEADER.unpack_from(self.template_bytes)[10:12])
        glyphs = tuple(GLYPH.unpack_from(output, HEADER.size + index * GLYPH.size) for index in range(3))
        self.assertEqual(tuple(record[0] for record in glyphs), (0x42, 0x41, 0xFB01))
        self.assertEqual(glyphs[2][-1], 19)

    def test_serializer_writes_optional_uv_without_changing_units(self):
        generated = dataclasses.replace(self.make_generated(), uv_scale=0.25)

        output = self.profile.build_font(self.template, generated)

        self.assertEqual(HEADER.unpack_from(output)[7], HEADER.unpack_from(self.template_bytes)[7])
        self.assertEqual(HEADER.unpack_from(output)[9], 0.25)

    def test_generated_font_rejects_nonpositive_or_nonfinite_uv_override(self):
        for uv_scale in (0.0, -0.5, math.nan, math.inf):
            with self.subTest(uv_scale=uv_scale), self.assertRaises(ValueError):
                dataclasses.replace(self.make_generated(), uv_scale=uv_scale)

    def test_serializes_unicode_relationships_without_index_remapping(self):
        output = self.profile.build_font(self.template, self.make_generated())
        relationship_offset = HEADER.size + 3 * GLYPH.size
        ligature = LIGATURE.unpack_from(output, relationship_offset)
        kerning = KERNING.unpack_from(output, relationship_offset + LIGATURE.size)
        self.assertEqual(ligature, (0x41, 0x42, 0xFB01, 21))
        self.assertEqual(kerning, (0x41, 0x42, -5, 22))

    def test_serializes_only_generated_relationships_not_template_records(self):
        generated = dataclasses.replace(self.make_generated(), ligatures=(), kernings=())
        output = self.profile.build_font(self.template, generated)
        header = HEADER.unpack_from(output)
        self.assertEqual(header[2:4], (0, 0))
        self.assertEqual(len(output), HEADER.size + len(generated.glyphs) * GLYPH.size)

    def test_output_strictly_reparses_and_has_no_trailing_bytes(self):
        output = self.profile.build_font(self.template, self.make_generated())
        self.assertIsNone(self.profile.validate_font(output, 128, 128))
        header = HEADER.unpack_from(output)
        expected_length = HEADER.size + header[1] * GLYPH.size + header[2] * LIGATURE.size + header[3] * KERNING.size
        self.assertEqual(len(output), expected_length)
        with self.assertRaisesRegex(ValueError, "length"):
            self.profile.validate_font(output + b"\0", 128, 128)

    def test_rejects_duplicate_glyphs_and_invalid_relationships(self):
        invalid = (
            GeneratedFont(
                glyphs=(generated_glyph(0x41), generated_glyph(0x41)),
                ligatures=(),
                kernings=(),
                atlas_width=64,
                atlas_height=64,
            ),
            GeneratedFont(
                glyphs=(generated_glyph(0x41), generated_glyph(0x42)),
                ligatures=(GeneratedLigature(0x41, 0x42, 0x43),),
                kernings=(),
                atlas_width=64,
                atlas_height=64,
            ),
            GeneratedFont(
                glyphs=(generated_glyph(0x41), generated_glyph(0x42)),
                ligatures=(),
                kernings=(GeneratedKerning(0x41, 0x43, -1),),
                atlas_width=64,
                atlas_height=64,
            ),
            GeneratedFont(
                glyphs=(generated_glyph(0x41), generated_glyph(0x42), generated_glyph(0xFB01)),
                ligatures=(
                    GeneratedLigature(0x41, 0x42, 0xFB01),
                    GeneratedLigature(0x41, 0x42, 0xFB01),
                ),
                kernings=(),
                atlas_width=64,
                atlas_height=64,
            ),
        )
        for generated in invalid:
            with self.subTest(generated=generated), self.assertRaises(ValueError):
                self.profile.build_font(self.template, generated)

    def test_rejects_generated_rectangle_outside_final_atlas(self):
        generated = GeneratedFont(
            glyphs=(generated_glyph(0x41, texture_x=64),),
            ligatures=(),
            kernings=(),
            atlas_width=64,
            atlas_height=64,
        )
        with self.assertRaisesRegex(ValueError, "outside atlas"):
            self.profile.build_font(self.template, generated)

    def test_generated_boundary_rejects_out_of_range_signed_and_unsigned_fields(self):
        with self.assertRaises(ValueError):
            GeneratedKerning(0x41, 0x42, -32769)
        with self.assertRaises(ValueError):
            GeneratedLigature(0x41, 0x42, 0xFB01, 65536)
        with self.assertRaises(ValueError):
            GeneratedFont((), (), (), 0, 64)

    def test_generated_relationships_reject_non_bmp_boundary_codepoints(self):
        for codepoint in (0, 0xD800, 0x10000):
            constructors = (
                lambda cp=codepoint: GeneratedLigature(cp, 0x42, 0x43),
                lambda cp=codepoint: GeneratedLigature(0x41, cp, 0x43),
                lambda cp=codepoint: GeneratedLigature(0x41, 0x42, cp),
                lambda cp=codepoint: GeneratedKerning(cp, 0x42, -1),
                lambda cp=codepoint: GeneratedKerning(0x41, cp, -1),
            )
            for constructor in constructors:
                with self.subTest(codepoint=codepoint, constructor=constructor), self.assertRaises(ValueError):
                    constructor()


if __name__ == "__main__":
    unittest.main()
