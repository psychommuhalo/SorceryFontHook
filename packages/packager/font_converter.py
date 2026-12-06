"""Command-line entry point for adaptive Sorcery! font conversion."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __name__ == "__main__" and __package__ is None:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from packages.packager.font_converter.converter import convert_profiles
from packages.packager.font_converter.profile_config import discover_profiles, select_profiles


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Convert validated Sorcery! font profiles")
    parser.add_argument("--profiles-root", required=True, type=Path)
    selection = parser.add_mutually_exclusive_group(required=True)
    selection.add_argument("--profile")
    selection.add_argument("--all", action="store_true", dest="all_profiles")
    parser.add_argument("--deploy-dir", type=Path)
    return parser


def main(arguments: list[str] | None = None) -> int:
    options = _parser().parse_args(arguments)
    try:
        profiles = discover_profiles(options.profiles_root)
        selected = select_profiles(profiles, options.profile, options.all_profiles)
        generated_root = options.profiles_root.parent / "generated"

        def progress(profile: str, completed: int, total: int) -> None:
            print(f"{profile}: rasterized {completed}/{total} glyphs")

        results = convert_profiles(
            selected,
            generated_root,
            options.deploy_dir,
            progress,
        )
        for result in results:
            print(
                f"{result.profile}: committed glyphs={result.glyph_count} "
                f"atlas={result.atlas_width}x{result.atlas_height} "
                f"font_sha256={result.hashes['font']} "
                f"atlas_sha256={result.hashes['atlas']}"
            )
        return 0
    except Exception as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
