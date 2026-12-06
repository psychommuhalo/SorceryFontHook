import struct
import unittest
from pathlib import Path

from packages.packager.font_converter.calibration import (
    REFERENCE_CODEPOINTS,
    adaptive_line_metrics,
    calibrate,
)
from packages.packager.font_converter.model import (
    CalibrationTarget,
    CalibrationRatio,
    PixelBox,
    ReferenceMetric,
    SourceGlyphMetric,
)
from packages.packager.font_converter.source_font import SourceFont


ARIAL = Path(r"C:\Windows\Fonts\arial.ttf")


def _find_template_root():
    for ancestor in Path(__file__).resolve().parents:
        candidate = ancestor / "unpacked" / "common"
        if candidate.is_dir():
            return candidate
    raise RuntimeError("cannot locate unpacked/common test templates")


TEMPLATE_ROOT = _find_template_root()
_HEADER = struct.Struct("<8sHHHhhHHHfhh")
_GLYPH = struct.Struct("<IhhhhhHHH")


def _audited_target(name):
    data = (TEMPLATE_ROOT / f"{name}.font").read_bytes()
    (
        magic,
        glyph_count,
        _ligature_count,
        _kerning_count,
        line_height,
        baseline,
        padding,
        units_per_em,
        atlas_size,
        uv_scale,
        _missing_a,
        _missing_b,
    ) = _HEADER.unpack_from(data)
    if magic != b"fontex02":
        raise AssertionError(f"{name} has unexpected test fixture magic")
    references = {}
    for index in range(glyph_count):
        codepoint, advance, left, top, right, bottom, _x, _y, _tail = (
            _GLYPH.unpack_from(data, _HEADER.size + index * _GLYPH.size)
        )
        if (
            codepoint not in REFERENCE_CODEPOINTS
            or advance <= 0
            or right <= left
            or bottom <= top
        ):
            continue
        references[codepoint] = ReferenceMetric(
            advance * uv_scale,
            PixelBox(left * uv_scale, top * uv_scale, right * uv_scale, bottom * uv_scale),
        )
    return CalibrationTarget(
        line_height,
        baseline,
        padding,
        uv_scale,
        int.from_bytes(data[24:28], "little"),
        units_per_em,
        atlas_size,
        0,
        references,
    )


class FakeSource:
    def __init__(self, ascender=800, descender=-200, units_per_em=1000):
        self.units_per_em = units_per_em
        self.ascender = ascender
        self.descender = descender

    def has_codepoint(self, codepoint):
        return True

    def glyph_metric(self, codepoint):
        return SourceGlyphMetric(codepoint, f"g{codepoint}", 100, PixelBox(0, 0, 100, 100))

    def render_bounds(self, codepoint, pixel_size):
        return PixelBox(0, -0.8 * pixel_size, pixel_size * 0.1, 0)


def _fake_target(ratios, line_height=1000, uv_scale=0.1):
    references = {}
    for codepoint, ratio in ratios.items():
        top = -37
        references[codepoint] = ReferenceMetric(
            100 * ratio,
            PixelBox(0, top, 100 * ratio, top + 100 * ratio),
        )
    return CalibrationTarget(line_height, 800, 4, uv_scale, 1, 256, 256, 0, references)


class CalibrationTests(unittest.TestCase):
    def test_cjk_alignment_uses_ink_height_not_unrelated_latin_width(self):
        class CjkSource(FakeSource):
            def __init__(self, height, bottom):
                super().__init__()
                self.height,self.bottom=height,bottom
            def glyph_metric(self, codepoint):
                if codepoint >= 0x4E00:
                    return SourceGlyphMetric(codepoint,f'g{codepoint}',1000,
                        PixelBox(0,self.bottom,1000,self.bottom+self.height))
                return super().glyph_metric(codepoint)
        target=_fake_target(dict.fromkeys(REFERENCE_CODEPOINTS,.7))
        target_center=-2.0 # Fake target capitals span -37..33.
        for height,bottom in ((700,0),(1000,-200)):
            source=CjkSource(height,bottom)
            result=calibrate(target,source,None,align_cjk=True)
            self.assertEqual(result.method,'cjk-ink')
            self.assertAlmostEqual(height*result.pixels_per_unit,73.5,delta=.6)
            center=-(bottom+height/2)*result.pixels_per_unit+result.baseline_shift_px
            self.assertAlmostEqual(center,target_center)
            italic=calibrate(target,source,None,align_cjk=True,oblique=True)
            ratio=italic.pixels_per_unit/result.pixels_per_unit
            # The integer raster size can round by one pixel in either face.
            self.assertGreater(ratio,1.02)
            self.assertLess(ratio,1.06)
            italic_center=-(bottom+height/2)*italic.pixels_per_unit+italic.baseline_shift_px
            self.assertAlmostEqual(italic_center,center)
        explicit=calibrate(target,CjkSource(700,0),33,align_cjk=True)
        self.assertEqual(explicit.pixel_size,33)
        self.assertEqual(explicit.method,'explicit-size')
        self.assertEqual(explicit,calibrate(target,CjkSource(700,0),33,
                                           align_cjk=True,oblique=True))

    @classmethod
    def setUpClass(cls):
        cls.source = SourceFont.open(ARIAL)

    @classmethod
    def tearDownClass(cls):
        cls.source.close()

    def test_calibrates_three_audited_scale_families(self):
        cases = (
            ("Baskerville", 100, 0.7397060394287109),
            ("Helvetica-Bold", 105, 0.35921287536621094),
            ("Journal", 99, -7.436525344848633),
        )
        for name, pixel_size, shift in cases:
            with self.subTest(name=name):
                target = _audited_target(name)
                result = calibrate(target, self.source, None)
                self.assertEqual(result.pixel_size, pixel_size)
                self.assertAlmostEqual(result.pixels_per_unit, pixel_size / 2048)
                self.assertAlmostEqual(result.baseline_shift_px, shift)
                self.assertGreaterEqual(len(result.reference_codepoints), 16)
                self.assertFalse(result.fallback_used)

    def test_zero_mad_rejects_only_nonmedian_reference(self):
        codepoints = list(map(ord, "0123456789ABCDEFG"))
        ratios = {codepoint: 0.05 for codepoint in codepoints}
        ratios[codepoints[-1]] = 0.5

        result = calibrate(_fake_target(ratios), FakeSource(), None)

        self.assertEqual(result.pixel_size, 50)
        self.assertEqual(result.rejected_codepoints, (codepoints[-1],))
        self.assertNotIn(codepoints[-1], result.reference_codepoints)

    def test_nonzero_mad_removes_values_beyond_two_point_five_mad(self):
        codepoints = list(map(ord, "0123456789ABCDEFGH"))
        values = [0.048, 0.049, 0.05, 0.051, 0.052] * 3 + [0.049, 0.05, 0.051]
        ratios = dict(zip(codepoints, values))
        ratios[codepoints[-1]] = 0.2

        result = calibrate(_fake_target(ratios), FakeSource(), None)

        self.assertEqual(result.rejected_codepoints, (codepoints[-1],))
        self.assertFalse(result.fallback_used)

    def test_falls_back_to_line_metrics_and_rounds_ties_away(self):
        source = FakeSource()
        target = CalibrationTarget(21, 16, 0, 0.5, 1, 64, 64, 0, {})

        result = calibrate(target, source, None)

        self.assertEqual(result.pixel_size, 11)
        self.assertAlmostEqual(result.pixels_per_unit, 0.011)
        self.assertAlmostEqual(result.baseline_shift_px, 8.0 - 8.8)
        self.assertTrue(result.fallback_used)
        self.assertEqual(result.reference_codepoints, ())

    def test_falls_back_below_reference_and_category_thresholds(self):
        cases = (
            dict.fromkeys(map(ord, "0123456789ABCDE"), 0.05),
            dict.fromkeys(map(ord, "ABCDEFGHIJKLMNOPQRST"), 0.05),
        )
        for ratios in cases:
            with self.subTest(codepoints=tuple(ratios)):
                result = calibrate(_fake_target(ratios), FakeSource(), None)
                self.assertTrue(result.fallback_used)
                self.assertEqual(result.pixel_size, 100)
                self.assertEqual(result.reference_codepoints, ())

    def test_explicit_size_overrides_scale_but_keeps_reference_alignment(self):
        target = _audited_target("Baskerville")

        result = calibrate(target, self.source, 33)

        self.assertEqual(result.pixel_size, 33)
        self.assertAlmostEqual(result.pixels_per_unit, 33 / 2048)
        self.assertFalse(result.fallback_used)
        with self.assertRaises(ValueError):
            calibrate(target, self.source, 0)

    def test_explicit_size_can_align_from_a_sparse_reference_set(self):
        ratios = {ord("A"): 0.05}

        result = calibrate(_fake_target(ratios), FakeSource(), 50)

        self.assertEqual(result.reference_codepoints, (ord("A"),))
        self.assertAlmostEqual(result.baseline_shift_px, 3.0)
        self.assertFalse(result.fallback_used)

    def test_adaptive_line_metrics_include_ascender_and_descender_span(self):
        source = FakeSource(ascender=800, descender=-200, units_per_em=1000)
        target = _fake_target({}, uv_scale=0.1)
        calibration = calibrate(target, source, 24)

        line_height, baseline = adaptive_line_metrics(target, source, calibration)

        self.assertEqual((line_height, baseline), (240, -48))
        self.assertGreater(line_height, abs(baseline))

    def test_skips_only_absent_references_and_propagates_broken_metrics(self):
        target = _fake_target({ord("A"): 0.05})

        class AbsentSource(FakeSource):
            def has_codepoint(self, codepoint):
                return False

            def glyph_metric(self, codepoint):
                raise AssertionError("absent glyph metric must not be read")

        absent_result = calibrate(target, AbsentSource(), None)
        self.assertTrue(absent_result.fallback_used)

        class BrokenSource(FakeSource):
            def glyph_metric(self, codepoint):
                raise ValueError("broken hmtx entry")

        with self.assertRaisesRegex(ValueError, "broken hmtx"):
            calibrate(target, BrokenSource(), None)

    def test_records_immutable_ratio_and_method_evidence(self):
        referenced = calibrate(_audited_target("Baskerville"), self.source, None)
        self.assertEqual(referenced.method, "references")
        self.assertTrue(referenced.ratios)
        self.assertTrue(all(isinstance(item, CalibrationRatio) for item in referenced.ratios))
        self.assertTrue(
            set(referenced.reference_codepoints).issubset(
                {item.codepoint for item in referenced.ratios}
            )
        )

        fallback = calibrate(CalibrationTarget(21, 16, 0, 0.5, 1, 64, 64, 0, {}), FakeSource(), None)
        self.assertEqual(fallback.method, "line-metrics")
        self.assertEqual(fallback.ratios, ())

        overridden = calibrate(_audited_target("Baskerville"), self.source, 33)
        self.assertEqual(overridden.method, "explicit-size")


if __name__ == "__main__":
    unittest.main()
