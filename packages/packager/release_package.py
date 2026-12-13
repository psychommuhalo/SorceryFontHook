"""Build and atomically publish the verified player package."""

from __future__ import annotations

import shutil
import tempfile
from pathlib import Path
from typing import Any

from packages.packager import release_verify
from packages.packager.build_contracts import canonical_json_bytes
from packages.packager.build_graph import (
    _FONT_CONFIG, _RELEASE_LOCALIZATION, _build, _fallback_font, _game_root,
    _layout, _resolve, _snapshot, _translations,
)
from packages.packager.incremental_selection import _replace_package_directory


def _stage_final_template_artifacts(staged: Path, built: dict[str, Any]) -> None:
    """Copy final template evidence into the release handoff beside build-report.json."""

    sources = built.get("final_artifacts", {})
    render_inventory = built.get("render_inventory")
    if render_inventory is None:
        if sources not in ({}, None):
            raise ValueError("build has unexpected final template artifacts")
        return
    if not isinstance(render_inventory, dict) or not isinstance(sources, dict):
        raise ValueError("build omitted final template artifacts")
    destinations = {
        "template_artifacts_receipt": Path("build-artifacts/template-artifacts-receipt.json"),
        "render_inventory_report": Path("build-artifacts/render-inventory.json"),
        "render_inventory_text_report": Path("build-artifacts/render-inventory.txt"),
    }
    if set(sources) != set(destinations):
        raise ValueError("build omitted final template artifacts")
    for name, destination in destinations.items():
        source = Path(sources[name]).resolve(strict=True)
        if not source.is_file():
            raise ValueError("build final template artifact is not a file")
        target = staged.joinpath(*destination.parts)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)

    developer_sources = built.get("developer_artifacts")
    if developer_sources is None:
        return
    if not isinstance(developer_sources, dict):
        raise ValueError("build developer artifacts are invalid")
    developer_destinations = {
        "coverage_report": Path("build-artifacts/coverage.json"),
        "coverage_text_report": Path("build-artifacts/coverage.txt"),
        "migration_report": Path("build-artifacts/migration.json"),
        "migration_text_report": Path("build-artifacts/migration.txt"),
        "diff_report": Path("build-artifacts/diff.json"),
        "diff_text_report": Path("build-artifacts/diff.txt"),
    }
    missing = set(developer_destinations) - set(developer_sources)
    if missing:
        raise ValueError("build developer artifacts are incomplete")
    for name, destination in developer_destinations.items():
        source = Path(developer_sources[name]).resolve(strict=True)
        if not source.is_file():
            raise ValueError("build developer artifact is not a file")
        target = staged.joinpath(*destination.parts)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)


def package(
    project_root: Path,
    output_dir: Path,
    *,
    fallback_font: Path | None = None,
    no_cache: bool = False,
    ci_evidence: bool = False,
    preview_templates: bool = False,
) -> dict:
    """Build the verified archives before replacing the release directory."""
    from packages.packager.build_vector_fonts import build_vector_fonts

    root = Path(project_root).resolve(strict=True)
    output = Path(output_dir).resolve(strict=False)
    _, font, localization, modules = _layout(root)
    fallback = _fallback_font(fallback_font or root / "config/font-shared/ChillDuanHeiSongPro_Regular.otf")
    game_root = _game_root(root)
    translation_context = _translations(root, localization)
    snapshot = _snapshot(
        root,
        localization,
        fallback,
        localization_source=translation_context[1],
    )
    built = _build(
        root,
        font,
        localization,
        modules,
        snapshot,
        fallback_font=fallback,
        no_cache=no_cache,
        translation_context=translation_context,
        preview_templates=preview_templates,
        release_package=True,
    )
    localization_output = _resolve(root, _RELEASE_LOCALIZATION)
    font_output = _resolve(root, font.output_dir)
    profile_root = _resolve(root, font.profile_root)
    authoritative_characters = localization_output / "characters.txt"
    vector_fonts = build_vector_fonts(
        root / _FONT_CONFIG, profile_root, font_output, game_root / "common.obb",
        authoritative_characters, fallback_font=fallback,
    )
    built["vector_fonts"] = {name: str(path) for name, path in vector_fonts.items()}
    output.parent.mkdir(parents=True, exist_ok=True)
    staged = Path(tempfile.mkdtemp(prefix=f".{output.name}.stage-", dir=output.parent))
    try:
        built["payload"] = release_verify.stage_release(
            root, game_root, staged, localization_output, translation_context[1],
            vector_fonts=vector_fonts, ci_evidence=ci_evidence,
        )
        _stage_final_template_artifacts(staged, built)
        (staged / "build-report.json").write_bytes(canonical_json_bytes(built))
        _replace_package_directory(staged, output)
    finally:
        if staged.exists():
            shutil.rmtree(staged, ignore_errors=True)
    result = {
        "status": "ok",
        "output_dir": str(output),
        "package": str(output / release_verify.PLAYER_DIR),
        "archive": str(output / release_verify.PLAYER_ARCHIVE),
        "locale_update": str(output / release_verify.UPDATE_ARCHIVE),
        "steamdeck": str(output / release_verify.STEAMDECK_ARCHIVE),
        "build": built,
    }
    if ci_evidence:
        result["attestation"] = str(output / release_verify.ATTESTATION)
    return result
