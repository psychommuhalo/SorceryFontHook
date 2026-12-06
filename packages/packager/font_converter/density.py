"""Plan coupled raster and UV scaling for bounded atlases."""

from __future__ import annotations

import dataclasses
import math
from dataclasses import dataclass
from struct import error as StructError
from struct import pack, unpack

from .model import Calibration, CalibrationTarget, PixelBox, ReferenceMetric, round_away


@dataclass(frozen=True)
class DensityPlan:
    target: CalibrationTarget
    calibration: Calibration
    requested_density: float
    effective_density: float


def _float32(value: float) -> tuple[float, int]:
    try:
        encoded = pack("<f", value)
    except (OverflowError, StructError) as error:
        raise ValueError("scaled UV must fit a finite positive float32") from error
    bits = unpack("<I", encoded)[0]
    return unpack("<f", pack("<I", bits))[0], bits


def build_density_plan(
    target: CalibrationTarget,
    calibration: Calibration,
    density: float,
) -> DensityPlan:
    if not isinstance(target, CalibrationTarget):
        raise ValueError("target must be CalibrationTarget")
    if not isinstance(calibration, Calibration):
        raise ValueError("calibration must be Calibration")
    if isinstance(density, bool) or not isinstance(density, (int, float)):
        raise ValueError("density must be numeric")
    density = float(density)
    if not math.isfinite(density) or not 0.0 < density <= 1.0:
        raise ValueError("density must be finite and in (0, 1]")

    output_uv, output_bits = _float32(target.uv_scale * density)
    if not math.isfinite(output_uv) or output_uv <= 0.0:
        raise ValueError("scaled UV must fit a finite positive float32")
    if density == 1.0:
        output_bits = target.uv_bits
    effective_density = output_uv / target.uv_scale
    references = {
        codepoint: ReferenceMetric(
            reference.advance_px * effective_density,
            PixelBox(
                reference.box_px.left * effective_density,
                reference.box_px.top * effective_density,
                reference.box_px.right * effective_density,
                reference.box_px.bottom * effective_density,
            ),
        )
        for codepoint, reference in target.references.items()
    }
    output_target = dataclasses.replace(
        target,
        uv_scale=output_uv,
        uv_bits=output_bits,
        references=references,
    )
    raster = dataclasses.replace(
        calibration,
        pixel_size=max(1, round_away(calibration.pixel_size * effective_density)),
        pixels_per_unit=calibration.pixels_per_unit * effective_density,
        baseline_shift_px=calibration.baseline_shift_px * effective_density,
    )
    return DensityPlan(output_target, raster, density, effective_density)
