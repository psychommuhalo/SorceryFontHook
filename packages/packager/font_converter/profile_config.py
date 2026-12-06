"""Strict discovery and selection of converter profile INI files."""

from __future__ import annotations

import configparser
import hashlib
import math
import re
from dataclasses import replace
from pathlib import Path
from typing import Sequence

from .charset import TextSource, collect_codepoints
from .model import ProfileConfig


INI_NAME = "font-converter.ini"
STANDARD_CJK_PUNCTUATION = (
    "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"
    "、。〈〉《》「」『』【】〔〕（）［］｛｝，．！？：；“”‘’…—·～"
)
_KEYS = {
    "format",
    "template_font",
    "source_font",
    "fallback_source_fonts",
    "output_name",
    "size",
    "atlas_density",
    "max_atlas_size",
    "line_height",
    "synthetic_oblique",
    "synthetic_bold",
    "characters",
    "ranges",
    "text",
    "punctuation",
    "fallback",
    "preview_text",
}
_REQUIRED_KEYS = {
    "format",
    "template_font",
    "source_font",
    "output_name",
    "size",
    "characters",
    "ranges",
    "punctuation",
    "fallback",
    "preview_text",
}
_RESOURCE_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]*\Z")
_HOOK_RESOURCE_NAME = re.compile(r"[A-Za-z0-9_-]+\Z")
_FALLBACK = re.compile(r"(?i)(?:U\+)?([0-9a-f]{1,6})\Z")


def _comma_values(value: str, key: str) -> tuple[str, ...]:
    if not value.strip():
        return ()
    values = tuple(part.strip() for part in value.split(","))
    if any(not part for part in values):
        raise ValueError(f"{key}: empty comma-separated value")
    return values


def resolve_profile_input(
    directory: Path, value: str, key: str, *, shared: bool = False, required: bool = True
) -> Path:
    if not value or "\x00" in value:
        raise ValueError(f"{key}: path is empty or unsafe")
    relative = Path(value)
    if shared and len(relative.parts) == 4 and relative.parts[:3] == ("..", "..", "font-shared"):
        return resolve_profile_input(directory.parent.parent / "font-shared", relative.name, key)
    if relative.is_absolute() or relative.drive or any(part in (".", "..") for part in relative.parts):
        raise ValueError(f"{key}: path must be safe and relative")
    resolved_directory = directory.resolve()
    resolved = (directory / relative).resolve()
    try:
        resolved.relative_to(resolved_directory)
    except ValueError as error:
        raise ValueError(f"{key}: path escapes profile directory") from error
    if resolved.is_file():
        return resolved
    if shared and len(relative.parts) == 1:
        shared_dir = (directory.parent.parent / "font-shared").resolve()
        shared_path = (shared_dir / relative).resolve()
        try:
            shared_path.relative_to(shared_dir)
        except ValueError as error:
            raise ValueError(f"{key}: path escapes shared font directory") from error
        if shared_path.is_file():
            return shared_path
    if required:
        raise ValueError(f"{key}: file does not exist: {value}")
    return resolved


def profile_input_name(directory: Path, path: Path) -> str:
    shared = (directory.parent.parent / "font-shared").resolve()
    if path.is_relative_to(directory):
        return path.relative_to(directory).as_posix()
    if path.is_relative_to(shared):
        return (Path("../../font-shared") / path.relative_to(shared)).as_posix()
    return path.name


def profile_with_inputs(
    profile: ProfileConfig,
    character_source_override: Path | None = None,
    generated_fallback_dir: Path | None = None,
) -> ProfileConfig:
    if character_source_override is None and generated_fallback_dir is None:
        return profile
    sources = profile.sources
    if character_source_override is not None:
        defaults = (profile.directory / "characters.txt", profile.directory.parent.parent / "font-shared" / "characters.txt")
        original = [source for source in sources if source.kind == "file" and Path(source.value) in defaults]
        if len(original) != 1:
            raise ValueError(f"release profile {profile.name} must reference exactly one characters.txt")
        override = TextSource("file", str(Path(character_source_override).resolve()))
        sources = tuple(override if source == original[0] else source for source in sources)
    fallbacks = profile.fallback_source_fonts
    if generated_fallback_dir is not None and fallbacks:
        subset = Path(generated_fallback_dir) / profile.name / fallbacks[0].name
        fallbacks = (subset.resolve(), *fallbacks[1:])
    return replace(profile, sources=sources, fallback_source_fonts=fallbacks)


def _parse_size(value: str) -> int | None:
    if value == "auto":
        return None
    try:
        size = int(value, 10)
    except ValueError as error:
        raise ValueError("size must be 'auto' or a positive integer") from error
    if size <= 0:
        raise ValueError("size must be 'auto' or a positive integer")
    return size


def _parse_atlas_density(value: str) -> float:
    try:
        density = float(value)
    except ValueError as error:
        raise ValueError("atlas_density must be finite and in (0, 1]") from error
    if not math.isfinite(density) or not 0.0 < density <= 1.0:
        raise ValueError("atlas_density must be finite and in (0, 1]")
    return density


def _parse_max_atlas_size(value: str) -> int:
    try:
        size = int(value, 10)
    except ValueError as error:
        raise ValueError("max_atlas_size must be 1024, 2048, or 4096") from error
    if size not in (1024, 2048, 4096):
        raise ValueError("max_atlas_size must be 1024, 2048, or 4096")
    return size


def _parse_line_height(value: str) -> str:
    if value not in ("template", "auto"):
        raise ValueError("line_height must be 'template' or 'auto'")
    return value


def _parse_synthetic_style(value: str, name: str) -> str:
    if value not in ("none", "auto"):
        raise ValueError(f"{name} must be 'none' or 'auto'")
    return value


def _parse_fallback(value: str) -> int:
    match = _FALLBACK.fullmatch(value)
    if match is None:
        raise ValueError("fallback must be one BMP hexadecimal codepoint")
    fallback = int(match.group(1), 16)
    collect_codepoints((TextSource("text", "A"),), fallback)
    return fallback


def _read_ini(path: Path) -> tuple[configparser.SectionProxy, str]:
    parser = configparser.ConfigParser(interpolation=None, strict=True)
    parser.optionxform = str
    try:
        data = path.read_bytes()
        parser.read_string(data.decode("utf-8", errors="strict"), source=str(path))
    except (configparser.Error, UnicodeError) as error:
        raise ValueError(f"{path}: invalid profile INI: {error}") from error
    if parser.defaults():
        raise ValueError(f"{path}: DEFAULT keys are not allowed")
    if parser.sections() != ["profile"]:
        raise ValueError(f"{path}: exactly one [profile] section is required")
    section = parser["profile"]
    names = tuple(section)
    folded_names: dict[str, str] = {}
    for name in names:
        folded = name.casefold()
        if folded in folded_names:
            raise ValueError(
                f"{path}: case-fold duplicate profile key: {folded_names[folded]!r} and {name!r}"
            )
        folded_names[folded] = name
    names = set(names)
    unknown = names - _KEYS
    missing = _REQUIRED_KEYS - names
    if unknown:
        raise ValueError(f"{path}: unknown profile key: {sorted(unknown)[0]}")
    if missing:
        raise ValueError(f"{path}: missing profile key: {sorted(missing)[0]}")
    return section, hashlib.sha256(data).hexdigest()


def _load_profile(directory: Path, *, character_source_override: Path | None = None) -> ProfileConfig:
    section, ini_sha256 = _read_ini(directory / INI_NAME)
    format_name = section["format"].strip()
    if not format_name or not _RESOURCE_NAME.fullmatch(format_name):
        raise ValueError("format must be a safe non-empty name")

    template_font = resolve_profile_input(directory, section["template_font"].strip(), "template_font")
    if template_font.suffix.lower() != ".font":
        raise ValueError("template_font has unsupported suffix")
    source_font = resolve_profile_input(directory, section["source_font"].strip(), "source_font", shared=True)
    if source_font.suffix.lower() not in (".ttf", ".otf"):
        raise ValueError("source_font has unsupported suffix")
    fallback_source_fonts = []
    for value in _comma_values(
        section.get("fallback_source_fonts", ""), "fallback_source_fonts"
    ):
        path = resolve_profile_input(directory, value, "fallback_source_fonts", shared=True)
        if path.suffix.lower() not in (".ttf", ".otf"):
            raise ValueError("fallback_source_fonts has unsupported suffix")
        fallback_source_fonts.append(path)

    output_name = section["output_name"].strip()
    if not _HOOK_RESOURCE_NAME.fullmatch(output_name):
        raise ValueError("output_name is not a safe extensionless resource name")

    sources: list[TextSource] = []
    for value in _comma_values(section["characters"], "characters"):
        path = resolve_profile_input(
            directory, value, "characters", shared=True,
            required=value != "characters.txt" or character_source_override is None,
        )
        sources.append(TextSource("file", str(path)))
    for value in _comma_values(section["ranges"], "ranges"):
        sources.append(TextSource("range", value))
    direct_text = section.get("text", "")
    if direct_text.strip():
        sources.append(TextSource("text", direct_text))
    punctuation = section["punctuation"].strip()
    if punctuation == "standard-cjk":
        sources.append(TextSource("text", STANDARD_CJK_PUNCTUATION))
    elif punctuation:
        raise ValueError("punctuation must be empty or 'standard-cjk'")

    fallback = _parse_fallback(section["fallback"].strip())
    preview_text = section["preview_text"]
    collect_codepoints((TextSource("text", preview_text),), fallback)

    profile = ProfileConfig(
        name=directory.name,
        directory=directory.resolve(),
        format_name=format_name,
        template_font=template_font,
        source_font=source_font,
        fallback_source_fonts=tuple(fallback_source_fonts),
        output_name=output_name,
        pixel_size=_parse_size(section["size"].strip()),
        sources=tuple(sources),
        fallback=fallback,
        preview_text=preview_text,
        line_height_mode=_parse_line_height(section.get("line_height", "template").strip()),
        synthetic_oblique=_parse_synthetic_style(
            section.get("synthetic_oblique", "none").strip(), "synthetic_oblique"
        ),
        synthetic_bold=_parse_synthetic_style(
            section.get("synthetic_bold", "none").strip(), "synthetic_bold"
        ),
        ini_sha256=ini_sha256,
        atlas_density=_parse_atlas_density(section.get("atlas_density", "1.0").strip()),
        max_atlas_size=_parse_max_atlas_size(
            section.get("max_atlas_size", "4096").strip()
        ),
    )
    effective = profile_with_inputs(profile, character_source_override)
    collect_codepoints(effective.sources, fallback)
    return profile


def discover_profiles(
    root: Path, *, profile_names: Sequence[str] | None = None, character_source_override: Path | None = None,
) -> tuple[ProfileConfig, ...]:
    """Discover valid direct-child profiles in deterministic name order."""

    root = Path(root)
    if not root.is_dir():
        raise ValueError(f"profiles root is not a directory: {root}")
    directories = sorted(
        (entry for entry in root.iterdir() if entry.is_dir() and (entry / INI_NAME).is_file()
         and (profile_names is None or entry.name in profile_names)),
        key=lambda entry: (entry.name.casefold(), entry.name),
    )
    profiles = tuple(_load_profile(directory, character_source_override=character_source_override)
                     for directory in directories)
    outputs: dict[str, str] = {}
    for profile in profiles:
        folded = profile.output_name.casefold()
        if folded in outputs:
            raise ValueError(
                f"duplicate output_name {profile.output_name!r} in {outputs[folded]!r} and {profile.name!r}"
            )
        outputs[folded] = profile.name
    return profiles


def select_profiles(
    profiles: Sequence[ProfileConfig], name: str | None, all_profiles: bool
) -> tuple[ProfileConfig, ...]:
    """Select either one exact profile name or the complete discovered set."""

    if name is not None and all_profiles:
        raise ValueError("--profile cannot be combined with --all")
    if all_profiles:
        return tuple(profiles)
    if name is None:
        raise ValueError("select exactly one of --profile or --all")
    matches = tuple(profile for profile in profiles if profile.name == name)
    if len(matches) != 1:
        raise ValueError(f"profile name is missing or ambiguous: {name!r}")
    return matches
