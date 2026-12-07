import json
import struct
import unittest
import tempfile
import zlib
from pathlib import Path
from types import SimpleNamespace
from unittest import mock
from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw
from packages.packager.font_converter.distance import pack_distance_font, glyphs_from_atlas, prepare_vector_font
from packages.packager.font_converter.ktx import decode_rgb8_ktx, decode_distance_atlas, encode_rgb8_png, PNG_SIGNATURE
from packages.packager.build_symbol_fallback_font import build_symbol_font
from packages.packager.build_distance_fonts import build_distance_fonts
from packages.packager.font_converter.model import GeneratedGlyph

HEADER = struct.Struct('<8sHHHhhHHHfhh')
GLYPH = struct.Struct('<IhhhhhHHH')

def font(records, uv=0.1):
    return HEADER.pack(b'fontex02', len(records), 0, 0, 1800, -400, 0, 2048, 64, uv, 0, 0) + b''.join(GLYPH.pack(*r) for r in records)

class DistanceFontTests(unittest.TestCase):
    def test_rgb8_png_uses_up_filter_without_changing_pixels(self):
        stride, height = 9, 131
        pixels = bytes(index % 256 for index in range(stride * height))
        image = Image.frombytes("RGB", (3, height), pixels)
        encoded = encode_rgb8_png(image)
        idat = encoded.index(b"IDAT")
        size = struct.unpack_from(">I", encoded, idat - 4)[0]
        self.assertEqual(zlib.decompress(encoded[idat + 4:idat + 4 + size]),
                         b"\x02" + pixels[:stride] + (b"\x02" + bytes([stride]) * stride) * (height - 1))
        self.assertEqual(decode_distance_atlas(encoded).tobytes(), pixels)

    def test_native_expanded_quad_cannot_sample_neighbor_or_next_plane(self):
        native = font([(65,200,0,-200,200,0,4,4,0),
                       (66,200,0,-200,200,0,4,4,0)])
        glyph = GeneratedGlyph(0x4E2D,200,0,-200,200,0,0,0,0,20,20,bytes([180])*400)
        output, texture, _ = pack_distance_font((65, 66, 0x4E2D),native,
            Image.new('L',(64,64),255),{0x4E2D:glyph},.1)
        atlas = decode_distance_atlas(texture)
        for i in range(3):
            g = GLYPH.unpack_from(output,32+i*20)
            encoded_x,y = g[6:8]
            plane = max(0,encoded_x//4096-1)
            x = encoded_x%4096
            # AP_Font_Run expands UVs by four texels on ALL four sides;
            # one more guard texel isolates the bilinear filter footprint.
            self.assertGreaterEqual(x,5)
            self.assertGreaterEqual(y,5)
            expanded = atlas.getchannel(plane).crop((x-5,y-5,x+25,y+25))
            expanded.paste(0,(5,5,25,25))
            self.assertIsNone(expanded.getbbox())

    def test_mixed_runs_retain_native_line_height_and_baseline(self):
        native=font([(65,640,0,-320,320,0,4,4,0)])
        output,_,_=pack_distance_font((65,),native,Image.new('L',(64,64)),{},.05)
        self.assertEqual(HEADER.unpack_from(output)[4:8],HEADER.unpack_from(native)[4:8])

    def test_native_non_bmp_records_and_relationships_survive(self):
        native=font([(0x10409,100,0,0,100,100,0,0,0)])
        output,_,_=pack_distance_font((),native,Image.new('L',(64,64)),{},.05)
        self.assertEqual(GLYPH.unpack_from(output,32)[:6],(0x10409,100,0,0,100,100))

    def test_bold_changes_distance_threshold_without_blurring_or_advancing(self):
        document={'atlas':{'size':64,'yOrigin':'top'},'glyphs':[{'unicode':65,
            'planeBounds':{'left':0,'top':0,'right':.0625,'bottom':.0625},
            'atlasBounds':{'left':0,'top':0,'right':4,'bottom':4}}]}
        image=Image.frombytes('L',(4,4),bytes([0,100,128,255])*4)
        args=(document,image,{'pixel_size':64,'baseline_shift_px':0},.1,{65:640})
        regular=glyphs_from_atlas(*args)[65]
        bold=glyphs_from_atlas(*args,bold=True)[65]
        self.assertEqual(bold.x_advance,regular.x_advance)
        self.assertEqual(bold.mask_bytes,bytes([20,120,148,255])*4)

    def test_oblique_transforms_vector_outline_before_rasterization(self):
        with tempfile.TemporaryDirectory() as directory:
            source=Path(directory)/'source.ttf'; output=Path(directory)/'oblique.ttf'
            build_symbol_font(source)
            with TTFont(source) as original:
                original['hmtx']['uni22A2']=(1000,180)
                original.save(source)
            prepare_vector_font(source,output,[0x22A2],oblique=True)
            with TTFont(output) as font:
                glyph=font['glyf']['uni22A2']
                self.assertEqual(tuple(glyph.coordinates[0]),(200,100))
                self.assertIn((440,900),map(tuple,glyph.coordinates))
                self.assertEqual(font['hmtx']['uni22A2'][0],1000)

    def test_vector_bounds_keep_baseline_advance_and_half_pixel_padding(self):
        document={'atlas':{'size':4,'yOrigin':'top'},'glyphs':[{'unicode':0x6C38,'advance':1.1,
            'planeBounds':{'left':-.1,'top':-.8,'right':.9,'bottom':.2},
            'atlasBounds':{'left':1.5,'top':1.5,'right':5.5,'bottom':5.5}}]}
        glyphs=glyphs_from_atlas(document,Image.new('L',(8,8),128),
            {'pixel_size':100,'baseline_shift_px':-20},.1,{0x6C38:1050})
        self.assertEqual(set(glyphs),{0x6C38})
        g=glyphs[0x6C38]
        self.assertEqual((g.x_advance,g.offset_x,g.offset_y,g.box_right,g.box_bottom),
            (1050,-225,-1125,1025,125))
        self.assertEqual((g.mask_width,g.mask_height),(5,5))
    def test_preserves_native_western_shape_and_metrics_and_packs_chinese(self):
        native = font([(65,640,0,-320,320,0,4,4,7)])
        image = Image.new('L',(64,64))
        ImageDraw.Draw(image).polygon([(4,35),(20,4),(35,35)],fill=255)
        glyph = GeneratedGlyph(0x6C38,1500,0,-1280,1280,0,0,0,0,64,64,bytes([190])*4096)
        output, png, report = pack_distance_font((65, 0x6C38),native,image,{0x6C38:glyph},0.05)
        # Distance atlases are stored on disk as lossless RGB8 PNG and expanded
        # to raw RGB8 KTX in memory by SorceryFontHook.dll before the game loads them.
        self.assertEqual(png[:8], PNG_SIGNATURE)
        self.assertEqual(report['container'], 'PNG_RGB8')
        h = HEADER.unpack_from(output)
        self.assertEqual(h[0], b'sfhsdf01')
        self.assertEqual(h[1],2)
        self.assertEqual(h[8],4096)
        records = [GLYPH.unpack_from(output,32+i*20) for i in range(2)]
        self.assertEqual(records[0][:6], (65,640,0,-320,320,0))
        self.assertLess(records[0][6],4096)
        self.assertGreaterEqual(records[1][6],4096)
        self.assertLess(records[1][6],16384)
        atlas=decode_distance_atlas(png)
        self.assertEqual(atlas.mode,'RGB')
        x,y=records[0][6:8]
        expected=image.crop((4,4,36,36)).resize((16,16),Image.Resampling.LANCZOS)
        self.assertEqual(atlas.getchannel('R').crop((x,y,x+16,y+16)).tobytes(),expected.tobytes())
        self.assertEqual(report['native_glyphs'],1)
        self.assertEqual(report['distance_glyphs'],1)

    def test_missing_chinese_is_rejected_instead_of_lost(self):
        native=font([(65,640,0,0,0,0,0,0,0)])
        with self.assertRaisesRegex(ValueError,'6C38'):
            pack_distance_font((65, 0x6C38),native,Image.new('L',(64,64)),{},0.05)

    def test_builds_sdf_from_profiles_with_no_bitmap_outputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            profiles = root / "profiles"
            profile = profiles / "Demo"
            profile.mkdir(parents=True)
            build_symbol_font(profile / "source.ttf")
            (profile / "template.font").write_bytes(font([(65, 640, 0, 0, 0, 0, 0, 0, 7)]))
            (profile / "characters.txt").write_text("⊢", encoding="utf-8")
            (profile / "font-converter.ini").write_text(
                "[profile]\nformat=auto\ntemplate_font=template.font\nsource_font=source.ttf\n"
                "output_name=demo\nsize=60\ncharacters=characters.txt\nranges=\n"
                "punctuation=\nfallback=22A2\npreview_text=⊢\n", encoding="utf-8",
            )
            obb = root / "common.obb"
            Image.new("L", (64, 64)).save(obb, format="PNG")
            entry = SimpleNamespace(name="template.ktx", data_offset=0,
                                    packed_size=obb.stat().st_size, compressed=False)
            tool = root / "msdf-atlas-gen.exe"
            tool.touch()

            def run(command, **_):
                charset = Path(command[command.index("-charset") + 1])
                self.assertEqual(charset.read_text("ascii"), "0x22A2")
                Image.new("L", (4, 4), 180).save(command[command.index("-imageout") + 1])
                row = {"unicode": 0x22A2, "planeBounds": {"left": 0, "top": -0.5, "right": 0.5, "bottom": 0},
                       "atlasBounds": {"left": 0, "top": 0, "right": 4, "bottom": 4}}
                Path(command[command.index("-json") + 1]).write_text(json.dumps({
                    "atlas": {"size": 60, "yOrigin": "top"}, "glyphs": [row],
                }), encoding="utf-8")
                return SimpleNamespace(returncode=0)

            output = root / "output"
            with mock.patch("packages.packager.build_distance_fonts.read_obb_index", return_value=(entry,)), mock.patch(
                "packages.packager.build_distance_fonts.subprocess.run", side_effect=run,
            ), mock.patch("packages.packager.font_converter.distance.SIDE", 64):
                report = build_distance_fonts(profiles, output, obb, tool)

            self.assertEqual(sorted(path.name for path in output.iterdir()), ["distance"])
            self.assertEqual(sorted(path.name for path in (output / "distance").iterdir()),
                             ["build-report.json", "demo.font", "demo.ktx"])
            self.assertEqual(report["fonts"][0]["distance_glyphs"], 1)

    def test_default_png_preserves_independent_distance_channels(self):
        pixels = bytes(range(18))
        image = Image.frombytes('RGB', (3, 2), pixels)
        encoded = encode_rgb8_png(image)
        self.assertEqual(encoded[:8], PNG_SIGNATURE)
        decoded = decode_distance_atlas(encoded)
        self.assertEqual(decoded.mode, image.mode)
        self.assertEqual(decoded.size, image.size)
        self.assertEqual(decoded.tobytes(), pixels)

    def test_ktx_preserves_independent_distance_channels_and_row_padding(self):
        data = bytes(range(18))
        header = struct.pack('<12s14I', b'\xABKTX 11\xBB\r\n\x1A\n', 0x04030201,
                             0x1401, 1, 0x1907, 0x8051, 0x1907, 3, 2, 0, 0, 1, 1, 0, 24)
        encoded = header + data[:9] + bytes(3) + data[9:] + bytes(3)
        self.assertEqual(decode_rgb8_ktx(encoded).tobytes(), data)
        for offset, value in ((16,0), (20,2), (24,0x1908), (28,0x83F3),
                              (32,0x1908), (36,0), (40,4097), (44,1),
                              (48,1), (52,6), (56,0), (60,4), (64,8)):
            bad = bytearray(encoded)
            struct.pack_into('<I',bad,offset,value)
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                decode_rgb8_ktx(bad)
        for bad in (encoded[:63],encoded[:-1],encoded+b'\0'):
            with self.assertRaises(ValueError):decode_rgb8_ktx(bad)

if __name__=='__main__': unittest.main()
