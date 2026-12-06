"""Stable reports for the cached Sorcery! font build pipeline."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any


def canonical_report_bytes(report: dict[str, Any]) -> bytes:
    """Serialize a report deterministically for cache and release review."""

    return (
        json.dumps(report, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
        + "\n"
    ).encode("utf-8")


def write_font_build_report(report: dict[str, Any], output: Path) -> Path:
    """Write one canonical JSON report after its caller has completed a batch."""

    path = Path(output)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(canonical_report_bytes(report))
    return path


def format_font_build_report(report: dict[str, Any]) -> str:
    """Produce a concise deterministic human-readable summary."""

    lines = [f"status={report.get('status', 'unknown')}"]
    for profile in report.get("profiles", []):
        unresolved = ",".join(profile.get("unresolved", ())) or "none"
        cache = "hit" if profile.get("cache_hit") else "miss"
        lines.append(
            f"{profile['profile']}: cache={cache} unresolved={unresolved}"
        )
    return "\n".join(lines) + "\n"


__all__ = (
    "canonical_report_bytes",
    "format_font_build_report",
    "write_font_build_report",
)
