"""Build deterministic per-profile fallback subsets from one source font."""

from __future__ import annotations

import argparse
import configparser
import hashlib
import io
import re
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Mapping

from fontTools import subset
from fontTools.ttLib import TTFont, TTLibError, newTable
from fontTools.ttLib.tables._c_m_a_p import CmapSubtable

if __name__ == "__main__" and __package__ is None:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from packages.packager.font_converter.calibration import REFERENCE_CODEPOINTS, CJK_REFERENCE_CODEPOINTS
from packages.packager.font_converter.charset import TextSource, collect_codepoints
from packages.packager.font_converter.profile_config import STANDARD_CJK_PUNCTUATION, resolve_profile_input
from packages.packager.font_converter.publication import PublicationArtifact, publish_artifacts


_INI_NAME = "font-converter.ini"
_SAFE_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]*\Z")
_FALLBACK = re.compile(r"(?i)(?:U\+)?([0-9a-f]{1,6})\Z")
_SEPARATE_SYMBOLS = frozenset({0x22A2})
_OUTPUT_MARKER_ID = 256
_OUTPUT_MARKER = "SorceryFontHook build_profile_fallbacks v1"


@dataclass(frozen=True)
class ProfileFallbackResult:
    profile_name: str
    requested_count: int
    primary_missing_count: int
    subset_count: int
    unresolved: tuple[int, ...]
    output_path: Path


def _comma_values(value: str, key: str) -> tuple[str, ...]:
    if not value.strip():
        return ()
    values = tuple(part.strip() for part in value.split(","))
    if any(not part for part in values):
        raise ValueError(f"{key}: empty comma-separated value")
    return values


def _hash_file(path: Path) -> bytes:
    return hashlib.sha256(path.read_bytes()).digest()


def _record_input(
    path: Path, inputs: dict[str, tuple[Path, bytes]]
) -> Path:
    resolved = path.resolve()
    key = str(resolved).casefold()
    if key not in inputs:
        inputs[key] = (resolved, _hash_file(resolved))
    return resolved


def _has_tool_output_marker(data: bytes) -> bool:
    try:
        with TTFont(io.BytesIO(data), lazy=False, checkChecksums=2) as font:
            names = font["name"].names
            return any(
                record.nameID == _OUTPUT_MARKER_ID
                and record.toUnicode() == _OUTPUT_MARKER
                for record in names
            )
    except (KeyError, OSError, TTLibError, UnicodeError):
        return False


def _snapshot_output(path: Path) -> tuple[Path, bool, bytes | None]:
    resolved = path.resolve()
    if not resolved.exists():
        return (resolved, False, None)
    if not resolved.is_file():
        raise ValueError(f"refusing to replace unknown existing output: {path}")
    data = resolved.read_bytes()
    if not _has_tool_output_marker(data):
        raise ValueError(f"refusing to replace unknown existing output: {path}")
    return (resolved, True, hashlib.sha256(data).digest())


def _read_profile(
    directory: Path,
    output_path: Path,
    inputs: dict[str, tuple[Path, bytes]],
    character_source_override: Path | None,
    source_font_override: Path | None,
) -> tuple[Path, tuple[int, ...]]:
    path = directory / _INI_NAME
    _record_input(path, inputs)
    parser = configparser.ConfigParser(interpolation=None, strict=True)
    parser.optionxform = str
    parser.read_string(
        path.read_text(encoding="utf-8", errors="strict"), source=str(path)
    )
    if parser.defaults() or parser.sections() != ["profile"]:
        raise ValueError(f"{path}: exactly one [profile] section is required")
    section = parser["profile"]
    if "source_font" not in section:
        raise ValueError(f"{path}: missing profile key: source_font")
    source_font = source_font_override or resolve_profile_input(
        directory, section["source_font"].strip(), "source_font", shared=True
    )
    _record_input(source_font, inputs)
    if source_font.suffix.lower() not in (".ttf", ".otf"):
        raise ValueError("source_font has unsupported suffix")

    sources: list[TextSource] = []
    for value in _comma_values(section.get("characters", ""), "characters"):
        characters = (
            character_source_override if value == "characters.txt" and character_source_override is not None
            else resolve_profile_input(directory, value, "characters", shared=True)
        )
        _record_input(characters, inputs)
        sources.append(TextSource("file", str(characters)))
    for value in _comma_values(section.get("ranges", ""), "ranges"):
        sources.append(TextSource("range", value))
    direct_text = section.get("text", "")
    if direct_text.strip():
        sources.append(TextSource("text", direct_text))
    punctuation = section.get("punctuation", "").strip()
    if punctuation == "standard-cjk":
        sources.append(TextSource("text", STANDARD_CJK_PUNCTUATION))
    elif punctuation:
        raise ValueError("punctuation must be empty or 'standard-cjk'")

    template_value = section.get("template_font", "").strip()
    if template_value:
        _record_input(
            resolve_profile_input(directory, template_value, "template_font"), inputs
        )
    for value in _comma_values(
        section.get("fallback_source_fonts", ""), "fallback_source_fonts"
    ):
        fallback_source = resolve_profile_input(
            directory, value, "fallback_source_fonts", shared=True, required=False
        )
        if (
            fallback_source.resolve() == output_path.resolve()
            or fallback_source.name == output_path.name
        ):
            continue
        if not fallback_source.is_file():
            raise ValueError(
                f"fallback_source_fonts: file does not exist: {value}"
            )
        _record_input(fallback_source, inputs)

    fallback_value = section.get("fallback", "").strip()
    match = _FALLBACK.fullmatch(fallback_value)
    if match is None:
        raise ValueError("fallback must be one BMP hexadecimal codepoint")
    requested = list(collect_codepoints(tuple(sources), int(match.group(1), 16)))
    seen = set(requested)
    for codepoint in REFERENCE_CODEPOINTS:
        if codepoint not in seen:
            seen.add(codepoint)
            requested.append(codepoint)
    return source_font, tuple(requested)


def _coverage(font: TTFont, description: str) -> frozenset[int]:
    cmap = font.getBestCmap()
    if cmap is None:
        raise ValueError(f"{description} has no Unicode cmap")
    return frozenset(
        codepoint
        for codepoint, glyph_name in cmap.items()
        if font.getGlyphID(glyph_name) != 0
    )


def _subset_bytes(font_path: Path, codepoints: tuple[int, ...]) -> bytes:
    options = subset.Options()
    options.layout_features = []
    options.name_IDs = ["*"]
    options.name_languages = ["*"]
    options.name_legacy = True
    options.notdef_outline = True
    options.recalc_timestamp = False
    options.canonical_order = True
    with TTFont(font_path, lazy=True, checkChecksums=0) as font:
        subsetter = subset.Subsetter(options=options)
        subsetter.populate(unicodes=codepoints)
        subsetter.subset(font)
        if not codepoints and font.getBestCmap() is None:
            cmap = font["cmap"] if "cmap" in font else newTable("cmap")
            if "cmap" not in font:
                cmap.tableVersion = 0
                cmap.tables = []
                font["cmap"] = cmap
            empty_unicode_cmap = CmapSubtable.newSubtable(4)
            empty_unicode_cmap.platformID = 3
            empty_unicode_cmap.platEncID = 1
            empty_unicode_cmap.language = 0
            empty_unicode_cmap.cmap = {}
            cmap.tables.append(empty_unicode_cmap)
        font["name"].setName(_OUTPUT_MARKER, _OUTPUT_MARKER_ID, 3, 1, 0x409)
        font.recalcTimestamp = False
        output = io.BytesIO()
        font.save(output, reorderTables=True)
        return output.getvalue()


def _validate_subset(data: bytes, codepoints: tuple[int, ...]) -> None:
    with TTFont(io.BytesIO(data), lazy=False, checkChecksums=2) as font:
        if not any(
            record.nameID == _OUTPUT_MARKER_ID
            and record.toUnicode() == _OUTPUT_MARKER
            for record in font["name"].names
        ):
            raise ValueError("fallback subset is missing the tool output marker")
        if _coverage(font, "fallback subset") != frozenset(codepoints):
            raise ValueError("fallback subset codepoints differ from the requested set")


def build_profile_fallbacks(
    profiles_root: Path,
    fallback_font: Path,
    output_name: str,
    output_root: Path | None = None,
    output_subdir: str | None = None,
    *,
    profile_names: Iterable[str] | None = None,
    character_source_override: Path | None = None,
    source_fonts: Mapping[str, Path] | None = None,
) -> tuple[ProfileFallbackResult, ...]:
    """Create primary-missing subsets for direct-child converter profiles."""

    root = Path(profiles_root)
    fallback_path = Path(fallback_font)
    staged_root = Path(output_root) if output_root is not None else None
    if staged_root is not None and output_subdir is not None:
        raise ValueError("output_root and output_subdir are mutually exclusive")
    if output_subdir is not None and (
        not output_subdir
        or Path(output_subdir).name != output_subdir
        or output_subdir in {".", ".."}
    ):
        raise ValueError("output_subdir must be a safe directory name")
    if not root.is_dir():
        raise ValueError(f"profiles root is not a directory: {root}")
    if (
        not _SAFE_NAME.fullmatch(output_name)
        or Path(output_name).name != output_name
        or Path(output_name).suffix.lower() not in (".ttf", ".otf")
    ):
        raise ValueError("output name must be a safe .ttf or .otf filename")
    if not fallback_path.is_file():
        raise ValueError(f"fallback font is not a file: {fallback_path}")

    inputs: dict[str, tuple[Path, bytes]] = {}
    _record_input(fallback_path, inputs)

    selected_names = set(profile_names) if profile_names is not None else None
    directories = sorted(
        (
            entry
            for entry in root.iterdir()
            if entry.is_dir() and (entry / _INI_NAME).is_file()
            and (selected_names is None or entry.name in selected_names)
        ),
        key=lambda path: (path.name.casefold(), path.name),
    )
    if not directories:
        raise ValueError(f"no converter profiles found in {root}")
    if selected_names is not None and selected_names != {path.name for path in directories}:
        missing = sorted(selected_names - {path.name for path in directories})
        raise ValueError(f"converter profile is missing: {missing[0]}")

    with TTFont(fallback_path, lazy=True, checkChecksums=0) as fallback:
        fallback_coverage = _coverage(fallback, "fallback font")

    pending: list[tuple[ProfileFallbackResult, bytes, tuple[int, ...]]] = []
    output_snapshots: dict[str, tuple[Path, bool, bytes | None]] = {}
    coverage_by_font = {}
    subset_by_codepoints = {}
    for directory in directories:
        output_path = (
            staged_root / directory.name / output_name
            if staged_root is not None
            else directory / output_subdir / output_name
            if output_subdir is not None
            else directory / output_name
        )
        source_font, requested = _read_profile(
            directory, output_path, inputs, character_source_override,
            source_fonts.get(directory.name) if source_fonts is not None else None,
        )
        output_key = str(output_path.resolve()).casefold()
        if output_key in inputs:
            raise ValueError(f"output path conflicts with an input: {output_path}")
        output_snapshots[output_key] = _snapshot_output(output_path)
        if source_font not in coverage_by_font:
            with TTFont(source_font, lazy=True, checkChecksums=0) as primary:
                coverage_by_font[source_font] = _coverage(primary, f"{directory.name} primary font")
        primary_coverage = coverage_by_font[source_font]
        primary_missing = tuple(
            codepoint for codepoint in requested if codepoint not in primary_coverage
        )
        # Retain CJK ink references even when the primary owns these letters.
        # They calibrate rare fallback glyphs to the same visual scale/baseline;
        # ownership of the rendered text still follows primary-first selection.
        selected = tuple(sorted(
            (set(primary_missing) | set(CJK_REFERENCE_CODEPOINTS)) & fallback_coverage
        ))
        unresolved = tuple(
            sorted(
                codepoint
                for codepoint in primary_missing
                if codepoint not in fallback_coverage
            )
        )
        unsupported = tuple(
            codepoint for codepoint in unresolved if codepoint not in _SEPARATE_SYMBOLS
        )
        if unsupported:
            display = ", ".join(f"U+{codepoint:04X}" for codepoint in unsupported)
            raise ValueError(
                f"{directory.name}: fallback font is missing codepoints: {display}"
            )
        result = ProfileFallbackResult(
            profile_name=directory.name,
            requested_count=len(requested),
            primary_missing_count=len(primary_missing),
            subset_count=len(selected),
            unresolved=unresolved,
            output_path=output_path,
        )
        if selected not in subset_by_codepoints:
            subset_by_codepoints[selected] = _subset_bytes(fallback_path, selected)
        pending.append((result, subset_by_codepoints[selected], selected))

    for path, digest in inputs.values():
        try:
            current = _hash_file(path)
        except OSError as error:
            raise ValueError(f"input changed before publication: {path}") from error
        if current != digest:
            raise ValueError(f"input changed before publication: {path}")

    for path, existed, digest in output_snapshots.values():
        if not existed:
            if path.exists():
                raise ValueError(f"output changed before publication: {path}")
            continue
        try:
            data = path.read_bytes()
        except OSError as error:
            raise ValueError(f"output changed before publication: {path}") from error
        if (
            hashlib.sha256(data).digest() != digest
            or not _has_tool_output_marker(data)
        ):
            raise ValueError(f"output changed before publication: {path}")

    artifacts = tuple(
        PublicationArtifact(
            result.output_path,
            data,
            lambda candidate, expected=selected: _validate_subset(candidate, expected),
        )
        for result, data, selected in pending
    )
    publish_artifacts(artifacts)
    return tuple(result for result, _, _ in pending)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Build deterministic per-profile fallback font subsets"
    )
    parser.add_argument("--profiles-root", type=Path, required=True)
    parser.add_argument("--fallback-font", type=Path, required=True)
    parser.add_argument("--output-name", required=True)
    options = parser.parse_args()
    try:
        results = build_profile_fallbacks(
            options.profiles_root, options.fallback_font, options.output_name
        )
    except (OSError, UnicodeError, ValueError, configparser.Error, TTLibError) as error:
        parser.error(str(error))
    for result in results:
        unresolved = (
            ",".join(f"U+{codepoint:04X}" for codepoint in result.unresolved)
            if result.unresolved
            else "none"
        )
        print(
            f"{result.profile_name}: requested={result.requested_count} "
            f"primary_missing={result.primary_missing_count} "
            f"subset={result.subset_count} unresolved={unresolved}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
