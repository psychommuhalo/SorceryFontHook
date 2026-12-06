"""Deterministic source kerning and ligature extraction."""

from __future__ import annotations

import math
from collections.abc import Iterable

from .format_profiles.base import GeneratedKerning, GeneratedLigature
from .model import Calibration, round_away


def _requested(source, codepoints: Iterable[int]):
    ordered = []
    seen = set()
    names = {}
    reverse: dict[str, list[int]] = {}
    for codepoint in codepoints:
        if codepoint in seen:
            continue
        glyph_name = source.glyph_name(codepoint)
        seen.add(codepoint)
        ordered.append(codepoint)
        names[codepoint] = glyph_name
        reverse.setdefault(glyph_name, []).append(codepoint)
    return tuple(ordered), names, {name: tuple(values) for name, values in reverse.items()}


def _scaled_amount(amount, calibration: Calibration, uv_scale: float) -> int:
    if isinstance(amount, bool) or not isinstance(amount, (int, float)):
        raise ValueError("kerning amount must be numeric")
    amount = float(amount)
    if not math.isfinite(amount):
        raise ValueError("kerning amount must be finite")
    return round_away(amount * calibration.pixels_per_unit / uv_scale)


def _validated_scaled_amount(amount, calibration: Calibration, uv_scale: float) -> int:
    scaled = _scaled_amount(amount, calibration, uv_scale)
    if not -0x8000 <= scaled <= 0x7FFF:
        raise ValueError("scaled kerning amount outside signed int16")
    return scaled


def _feature_lookups(font, table_tag: str, feature_tags: frozenset[str]):
    if table_tag not in font:
        return ()
    table = font[table_tag].table
    feature_list = getattr(table, "FeatureList", None)
    lookup_list = getattr(table, "LookupList", None)
    if feature_list is None or lookup_list is None:
        return ()
    indices = []
    seen = set()
    for record in feature_list.FeatureRecord:
        if record.FeatureTag not in feature_tags:
            continue
        for index in record.Feature.LookupListIndex:
            if index not in seen:
                seen.add(index)
                indices.append(index)
    try:
        return tuple(lookup_list.Lookup[index] for index in indices)
    except (IndexError, TypeError) as error:
        raise ValueError(f"invalid {table_tag} lookup index") from error


def _pair_subtables(lookup):
    if lookup.LookupType == 2:
        return tuple(lookup.SubTable)
    if lookup.LookupType == 9:
        return tuple(
            extension.ExtSubTable
            for extension in lookup.SubTable
            if getattr(extension, "ExtensionLookupType", None) == 2
        )
    return ()


def _ligature_subtables(lookup):
    if lookup.LookupType == 4:
        return tuple(lookup.SubTable)
    if lookup.LookupType == 7:
        return tuple(
            extension.ExtSubTable
            for extension in lookup.SubTable
            if getattr(extension, "ExtensionLookupType", None) == 4
        )
    return ()


def _add_kerning(
    records: dict[tuple[int, int], int],
    pair: tuple[int, int],
    amount,
    calibration: Calibration,
    uv_scale: float,
) -> None:
    scaled = _validated_scaled_amount(amount, calibration, uv_scale)
    if scaled == 0:
        return
    _add_scaled_kerning(records, pair, scaled)


def _add_scaled_kerning(
    records: dict[tuple[int, int], int], pair: tuple[int, int], scaled: int
) -> None:
    previous = records.get(pair)
    if previous is not None and previous != scaled:
        raise ValueError(f"conflicting kerning amounts for U+{pair[0]:04X}/U+{pair[1]:04X}")
    if previous is None and len(records) == 0xFFFF:
        raise ValueError("too many kernings")
    records[pair] = scaled


def _accumulate_kerning(
    records: dict[tuple[int, int], int],
    pair: tuple[int, int],
    amount,
    calibration: Calibration,
    uv_scale: float,
) -> None:
    scaled = _validated_scaled_amount(amount, calibration, uv_scale)
    if scaled == 0:
        return
    combined = records.get(pair, 0) + scaled
    if not -0x8000 <= combined <= 0x7FFF:
        raise ValueError("scaled kerning amount outside signed int16")
    if pair not in records and len(records) == 0xFFFF:
        raise ValueError("too many kernings")
    if combined == 0:
        records.pop(pair, None)
    else:
        records[pair] = combined


def _legacy_kernings(font, reverse, records, calibration, uv_scale) -> None:
    if "kern" not in font:
        return
    for subtable in font["kern"].kernTables:
        coverage = getattr(subtable, "coverage", 0)
        if getattr(subtable, "format", None) != 0 or not coverage & 1 or coverage & 0x6:
            continue
        for (left_name, right_name), amount in subtable.kernTable.items():
            for left in reverse.get(left_name, ()):
                for right in reverse.get(right_name, ()):
                    _add_kerning(records, (left, right), amount, calibration, uv_scale)


def _gpos_kernings(font, ordered, names, reverse, records, calibration, uv_scale) -> None:
    for lookup in _feature_lookups(font, "GPOS", frozenset(("kern",))):
        for subtable in _pair_subtables(lookup):
            format_value = getattr(subtable, "Format", None)
            if format_value == 1:
                coverage = tuple(subtable.Coverage.glyphs)
                pair_sets = tuple(subtable.PairSet)
                if len(coverage) != len(pair_sets):
                    raise ValueError("PairPos format 1 coverage mismatch")
                for left_name, pair_set in zip(coverage, pair_sets):
                    left_codepoints = reverse.get(left_name, ())
                    if not left_codepoints:
                        continue
                    for pair_record in pair_set.PairValueRecord:
                        right_codepoints = reverse.get(pair_record.SecondGlyph, ())
                        value_one = getattr(pair_record, "Value1", None)
                        amount = getattr(value_one, "XAdvance", 0) if value_one is not None else 0
                        for left in left_codepoints:
                            for right in right_codepoints:
                                _accumulate_kerning(
                                    records, (left, right), amount, calibration, uv_scale
                                )
            elif format_value == 2:
                coverage = frozenset(subtable.Coverage.glyphs)
                class_one = subtable.ClassDef1.classDefs
                class_two = subtable.ClassDef2.classDefs
                left_classes: dict[int, list[int]] = {}
                for left in ordered:
                    left_name = names[left]
                    if left_name not in coverage:
                        continue
                    left_classes.setdefault(class_one.get(left_name, 0), []).append(left)
                right_classes: dict[int, list[int]] = {}
                for right in ordered:
                    right_classes.setdefault(class_two.get(names[right], 0), []).append(right)
                for first_class, left_codepoints in left_classes.items():
                    try:
                        row = subtable.Class1Record[first_class].Class2Record
                    except (IndexError, TypeError) as error:
                        raise ValueError("PairPos format 2 class 1 outside matrix") from error
                    for second_class, right_codepoints in right_classes.items():
                        try:
                            value_one = getattr(row[second_class], "Value1", None)
                        except (IndexError, TypeError) as error:
                            raise ValueError("PairPos format 2 class 2 outside matrix") from error
                        amount = getattr(value_one, "XAdvance", 0) if value_one is not None else 0
                        scaled = _validated_scaled_amount(
                            amount, calibration, uv_scale
                        )
                        if scaled == 0:
                            continue
                        for left in left_codepoints:
                            for right in right_codepoints:
                                combined = records.get((left, right), 0) + scaled
                                if not -0x8000 <= combined <= 0x7FFF:
                                    raise ValueError("scaled kerning amount outside signed int16")
                                if (left, right) not in records and len(records) == 0xFFFF:
                                    raise ValueError("too many kernings")
                                if combined == 0:
                                    records.pop((left, right), None)
                                else:
                                    records[(left, right)] = combined


def _gsub_ligatures(font, reverse, records) -> None:
    for lookup in _feature_lookups(font, "GSUB", frozenset(("liga", "clig"))):
        for subtable in _ligature_subtables(lookup):
            for first_name, ligatures in subtable.ligatures.items():
                left_codepoints = reverse.get(first_name, ())
                if not left_codepoints:
                    continue
                for ligature in ligatures:
                    components = tuple(ligature.Component)
                    if len(components) != 1:
                        continue
                    right_codepoints = reverse.get(components[0], ())
                    if not right_codepoints:
                        continue
                    result_codepoints = reverse.get(ligature.LigGlyph, ())
                    if not result_codepoints:
                        continue
                    if len(result_codepoints) != 1:
                        raise ValueError(
                            f"ambiguous requested cmap for ligature result {ligature.LigGlyph!r}"
                        )
                    result = result_codepoints[0]
                    for left in left_codepoints:
                        for right in right_codepoints:
                            pair = (left, right)
                            previous = records.get(pair)
                            if previous is not None and previous != result:
                                raise ValueError(
                                    f"conflicting ligature results for U+{left:04X}/U+{right:04X}"
                                )
                            if previous is None and len(records) == 0xFFFF:
                                raise ValueError("too many ligatures")
                            records[pair] = result


def extract_relationships(
    source,
    codepoints: Iterable[int],
    calibration: Calibration,
    uv_scale: float,
) -> tuple[tuple[GeneratedLigature, ...], tuple[GeneratedKerning, ...]]:
    """Extract representable source relationships in requested-codepoint order."""

    if not isinstance(calibration, Calibration):
        raise ValueError("calibration must be Calibration")
    if isinstance(uv_scale, bool) or not isinstance(uv_scale, (int, float)):
        raise ValueError("uv_scale must be numeric")
    uv_scale = float(uv_scale)
    if not math.isfinite(uv_scale) or uv_scale <= 0:
        raise ValueError("uv_scale must be positive and finite")

    ordered, names, reverse = _requested(source, codepoints)
    ranks = {codepoint: index for index, codepoint in enumerate(ordered)}
    font = source.layout_font
    kerning_records: dict[tuple[int, int], int] = {}
    gpos_records: dict[tuple[int, int], int] = {}
    ligature_records: dict[tuple[int, int], int] = {}
    _legacy_kernings(font, reverse, kerning_records, calibration, uv_scale)
    _gpos_kernings(
        font, ordered, names, reverse, gpos_records, calibration, uv_scale
    )
    kerning_records.update(gpos_records)
    _gsub_ligatures(font, reverse, ligature_records)
    if len(kerning_records) > 0xFFFF:
        raise ValueError("too many kernings")
    if len(ligature_records) > 0xFFFF:
        raise ValueError("too many ligatures")
    pair_order = lambda pair: (ranks[pair[0]], ranks[pair[1]])
    ligatures = tuple(
        GeneratedLigature(left, right, ligature_records[(left, right)])
        for left, right in sorted(ligature_records, key=pair_order)
    )
    kernings = tuple(
        GeneratedKerning(left, right, kerning_records[(left, right)])
        for left, right in sorted(kerning_records, key=pair_order)
    )
    return ligatures, kernings


__all__ = (
    "GeneratedKerning",
    "GeneratedLigature",
    "extract_relationships",
)
