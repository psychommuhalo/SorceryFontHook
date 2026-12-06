"""Cached, audited orchestration around the existing font converter."""

from __future__ import annotations

import hashlib
import platform
from pathlib import Path
from typing import Any, Iterable

import PIL
import fontTools

from packages.packager.build_contracts import _sha256_file, load_font_build_config
from packages.packager.build_profile_fallbacks import build_profile_fallbacks
from packages.packager.font_converter.charset import collect_codepoints
from packages.packager.font_converter.converter import convert_profiles
from packages.packager.font_converter.profile_config import INI_NAME, discover_profiles, profile_input_name, profile_with_inputs
from packages.packager.font_converter.source_font import read_font_codepoints
from packages.packager.incremental_tasks import ContentAddressedCache, materialize_task

from .font_build_report import canonical_report_bytes, write_font_build_report


_TOOL_ROOT = Path(__file__).resolve().parent


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _relative_to_profile(profile_dir: Path, path: Path) -> str:
    return profile_input_name(profile_dir.resolve(), Path(path).resolve())


def _tool_source_hash() -> str:
    """Hash the converter implementation rather than relying on source timestamps."""

    paths = [
        _TOOL_ROOT / "build_profile_fallbacks.py",
        *sorted(
            (_TOOL_ROOT / "font_converter").rglob("*.py"),
            key=lambda path: path.relative_to(_TOOL_ROOT).as_posix(),
        ),
    ]
    digest = hashlib.sha256()
    for path in paths:
        relative = path.relative_to(_TOOL_ROOT).as_posix()
        digest.update(relative.encode("utf-8"))
        digest.update(b"\0")
        digest.update(bytes.fromhex(_sha256_file(path)))
        digest.update(b"\0")
    return digest.hexdigest()


def _input_paths(profile_dir: Path, config) -> tuple[Path, ...]:
    paths = [profile_dir / INI_NAME, config.template_font, config.source_font]
    paths.extend(config.fallback_source_fonts)
    paths.extend(Path(source.value) for source in config.sources if source.kind == "file")
    ordered: list[Path] = []
    seen: set[Path] = set()
    for value in paths:
        path = Path(value).resolve()
        if path in seen:
            continue
        seen.add(path)
        ordered.append(path)
    return tuple(ordered)


def font_fingerprint(profile_dir: Path, config) -> str:
    """Return the complete content/environment identity for one profile build."""

    profile_dir = Path(profile_dir).resolve()
    if config.directory.resolve() != profile_dir:
        raise ValueError("profile_dir must match config.directory")
    inputs = []
    for path in _input_paths(profile_dir, config):
        if not path.is_file():
            raise ValueError(f"font build input is not a file: {path}")
        inputs.append({"path": _relative_to_profile(profile_dir, path), "sha256": _sha256_file(path)})
    source_specs = [
        {
            "kind": source.kind,
            "value": (
                _relative_to_profile(profile_dir, Path(source.value))
                if source.kind == "file"
                else source.value
            ),
        }
        for source in config.sources
    ]
    document = {
        "schema_version": 1,
        "profile": config.name,
        "output_name": config.output_name,
        "inputs": inputs,
        "sources": source_specs,
        "fallback_sources": [
            _relative_to_profile(profile_dir, path)
            for path in config.fallback_source_fonts
        ],
        "config": {
            "atlas_density": config.atlas_density,
            "max_atlas_size": config.max_atlas_size,
            "synthetic_oblique": config.synthetic_oblique,
            "synthetic_bold": config.synthetic_bold,
            "pixel_size": config.pixel_size,
            "line_height": config.line_height_mode,
            "fallback": config.fallback,
            "format": config.format_name,
        },
        "dependencies": {
            "converter_sha256": _tool_source_hash(),
            "python": platform.python_version(),
            "Pillow": PIL.__version__,
            "fontTools": fontTools.__version__,
        },
    }
    return _sha256_bytes(canonical_report_bytes(document))


def _display(codepoint: int) -> str:
    return f"U+{codepoint:04X}"


def _coverage_report(config) -> dict[str, Any]:
    requested = collect_codepoints(config.sources, config.fallback)
    sources = (config.source_font, *config.fallback_source_fonts)
    coverages = tuple(read_font_codepoints(path) for path in sources)
    names = ("primary", *(f"fallback-{index}" for index in range(1, len(sources))))
    selected: dict[str, str] = {}
    covered: dict[str, list[str]] = {name: [] for name in names}
    unresolved: list[str] = []
    for codepoint in requested:
        source_name = next(
            (name for name, coverage in zip(names, coverages) if codepoint in coverage),
            None,
        )
        if source_name is None:
            unresolved.append(_display(codepoint))
        else:
            display = _display(codepoint)
            selected[display] = source_name
            covered[source_name].append(display)
    return {
        "profile": config.name,
        "requested": [_display(codepoint) for codepoint in requested],
        "coverage": covered,
        "sources": selected,
        "fallback_sources": [str(path) for path in config.fallback_source_fonts],
        "provenance": {
            "primary_font": {
                "path": _relative_to_profile(config.directory, config.source_font)
            },
            "template_font": {
                "path": _relative_to_profile(config.directory, config.template_font)
            },
            "charset_inputs": [
                (
                    {
                        "kind": "file",
                        "path": _relative_to_profile(config.directory, Path(source.value)),
                    }
                    if source.kind == "file"
                    else {"kind": source.kind, "value": source.value}
                )
                for source in config.sources
            ],
        },
        "unresolved": unresolved,
    }


def _find_config_path(profiles_root: Path, config_path: Path | None) -> Path:
    if config_path is not None:
        return Path(config_path)
    root = Path(profiles_root).resolve()
    candidates = (root.parent / "font-build.toml", root.parent.parent / "config" / "font-build.toml")
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise ValueError("font-build.toml is required for font pipeline execution")


def _project_root(config_path: Path) -> Path:
    return (
        config_path.parent.parent
        if config_path.parent.name.casefold() == "config"
        else config_path.parent
    )


def _authoritative_character_source(
    build_config,
    config_path: Path,
    override: Path | None,
) -> Path:
    if len(build_config.character_sources) != 1:
        raise ValueError("font-build.toml must define exactly one character source")
    source = (
        Path(override)
        if override is not None
        else _project_root(config_path) / build_config.character_sources[0]
    )
    try:
        resolved = source.resolve(strict=True)
    except OSError as error:
        raise ValueError(f"authoritative character source is missing: {source}") from error
    if not resolved.is_file():
        raise ValueError(f"authoritative character source is not a file: {resolved}")
    return resolved


def _load_context(
    profiles_root: Path,
    output_dir: Path | None,
    config_path: Path | None,
    allow_staging_output: bool = False,
):
    profiles_root = Path(profiles_root).resolve()
    if output_dir is not None:
        try:
            Path(output_dir).resolve().relative_to(profiles_root)
        except ValueError:
            pass
        else:
            raise ValueError("output_dir must not be inside profiles_root")
    config_path = _find_config_path(profiles_root, config_path).resolve()
    build_config = load_font_build_config(config_path)
    project_root = _project_root(config_path)
    configured_root = (project_root / build_config.profile_root).resolve()
    if configured_root != profiles_root:
        raise ValueError("profiles_root does not match font-build.toml profile_root")
    if output_dir is not None and not allow_staging_output:
        configured_output = (project_root / build_config.output_dir).resolve()
        if Path(output_dir).resolve() != configured_output:
            raise ValueError("output_dir does not match font-build.toml output_dir")
    return build_config, config_path


def _select(profiles_root: Path, profiles: Iterable[str] | None, build_config, character_source: Path):
    names = build_config.release_profiles if profiles is None else tuple(profiles)
    if names != build_config.release_profiles:
        raise ValueError("profiles must exactly match font-build.toml release_profiles")
    discovered = discover_profiles(Path(profiles_root), profile_names=names, character_source_override=character_source)
    available = {config.name: config for config in discovered}
    missing = [name for name in names if name not in available]
    if missing:
        raise ValueError(f"font-build.toml release profile is missing: {missing[0]}")
    return tuple(available[name] for name in names)


def _prepare_fallback_inputs(
    profiles_root: Path,
    configs,
    fallback_font: Path | None,
    fallback_subset_name: str | None,
    symbol_font_paths: Iterable[Path] | None,
    generated_fallback_dir: Path,
    character_source: Path,
) -> None:
    if not any(config.fallback_source_fonts for config in configs):
        if fallback_font is not None or fallback_subset_name is not None or symbol_font_paths:
            raise ValueError("fallback builder inputs require configured fallback sources")
        return
    if fallback_font is None:
        raise ValueError("fallback_font is required for configured fallback sources")
    expected_subset_names = {
        config.fallback_source_fonts[0].name
        for config in configs
        if config.fallback_source_fonts
    }
    if fallback_subset_name is None:
        if len(expected_subset_names) != 1:
            raise ValueError("release profiles disagree on the first fallback source")
        fallback_subset_name = next(iter(expected_subset_names))
    if expected_subset_names != {fallback_subset_name}:
        raise ValueError("fallback_subset_name must match the first configured fallback")
    expected_symbols = {
        path.resolve()
        for config in configs
        for path in config.fallback_source_fonts[1:]
    }
    if symbol_font_paths is not None and {Path(path).resolve() for path in symbol_font_paths} != expected_symbols:
        raise ValueError("symbol_font_paths must match configured fallback sources after the subset")
    build_profile_fallbacks(
        Path(profiles_root), Path(fallback_font), fallback_subset_name,
        output_root=generated_fallback_dir,
        profile_names=tuple(config.name for config in configs if config.fallback_source_fonts),
        character_source_override=character_source,
    )


def run_font_doctor(
    profiles_root: Path,
    profiles: Iterable[str] | None = None,
    *,
    config_path: Path | None = None,
    character_source_override: Path | None = None,
) -> dict:
    """Read inputs and coverage only; never creates or changes an artifact."""

    build_config, resolved_config_path = _load_context(
        profiles_root, None, config_path
    )
    character_source = _authoritative_character_source(
        build_config, resolved_config_path, character_source_override
    )
    results = []
    for config in _select(profiles_root, profiles, build_config, character_source):
        config = profile_with_inputs(config, character_source)
        profile = _coverage_report(config)
        profile["fingerprint"] = font_fingerprint(config.directory, config)
        profile["cache_hit"] = False
        profile["outputs"] = {}
        results.append(profile)
    return {
        "schema_version": 1,
        "status": "ok" if not any(item["unresolved"] for item in results) else "failed",
        "release_profiles": list(build_config.release_profiles),
        "profiles": results,
    }


def build_font_batch(
    profiles_root: Path,
    output_dir: Path,
    profiles: Iterable[str] | None = None,
    *,
    use_cache: bool = True,
    no_cache: bool = False,
    deploy_dir: Path | None = None,
    report_path: Path | None = None,
    config_path: Path | None = None,
    fallback_font: Path | None = None,
    fallback_subset_name: str | None = None,
    symbol_font_paths: Iterable[Path] | None = None,
    allow_staging_output: bool = False,
    character_source_override: Path | None = None,
    generated_fallback_dir: Path | None = None,
    progress=None,
) -> dict:
    """Build a selected batch, reusing only fully revalidated cached results."""

    output_dir = Path(output_dir)
    build_config, resolved_config_path = _load_context(
        profiles_root, output_dir, config_path, allow_staging_output
    )
    character_source = _authoritative_character_source(
        build_config, resolved_config_path, character_source_override
    )
    configs = _select(profiles_root, profiles, build_config, character_source)
    fallback_dir = generated_fallback_dir
    if fallback_font is not None or fallback_subset_name is not None or symbol_font_paths:
        fallback_dir = fallback_dir or output_dir.parent / "font-fallbacks"
        _prepare_fallback_inputs(
            profiles_root, configs, fallback_font, fallback_subset_name, symbol_font_paths,
            fallback_dir, character_source,
        )
    effective = tuple(profile_with_inputs(config, character_source, fallback_dir) for config in configs)
    coverage_reports = {config.name: _coverage_report(config) for config in effective}
    unresolved = [f"{name}: {', '.join(coverage['unresolved'])}"
                  for name, coverage in coverage_reports.items() if coverage["unresolved"]]
    if unresolved:
        raise ValueError("unresolved codepoints: " + "; ".join(unresolved))
    fingerprints = {config.name: font_fingerprint(config.directory, config) for config in effective}

    def convert(destination: Path) -> dict:
        built = convert_profiles(
            configs, destination, deploy_dir, progress,
            character_source_override=character_source, generated_fallback_dir=fallback_dir,
        )
        hashes = {result.profile: dict(result.hashes) for result in built}
        if hashes.keys() != fingerprints.keys():
            raise RuntimeError("converter did not return exactly the selected profiles")
        return hashes

    cache_hit = False
    if use_cache and deploy_dir is None:
        cache = ContentAddressedCache(
            _project_root(resolved_config_path) / ".generated/cache/localization-toolchain",
            "bitmap-fonts-v1",
        )
        result = cache.run("bitmap-fonts", fingerprints, convert, no_cache=no_cache)
        files = {entry["path"]: entry["sha256"] for entry in result.outputs}
        extensions = {"font": ".font", "atlas": ".ktx", "manifest": ".manifest.json", "preview": ".preview.png"}
        hashes = {config.name: {kind: files[config.output_name + extension]
                               for kind, extension in extensions.items()} for config in configs}
        materialize_task(result, output_dir)
        cache_hit = result.hit
    else:
        hashes = convert(output_dir)
    reports = []
    for config in configs:
        coverage = coverage_reports[config.name]
        coverage["fingerprint"] = fingerprints[config.name]
        coverage["cache_hit"] = cache_hit
        coverage["outputs"] = hashes[config.name]
        reports.append(coverage)
    report = {
        "schema_version": 1,
        "status": "ok",
        "release_profiles": list(build_config.release_profiles),
        "profiles": reports,
    }
    report_path = Path(report_path) if report_path is not None else output_dir / "font-build-report.json"
    write_font_build_report(report, report_path)
    report["report_path"] = str(report_path)
    return report


__all__ = ("build_font_batch", "font_fingerprint", "run_font_doctor")
