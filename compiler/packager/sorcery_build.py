"""Command line entry point for SorceryFontHook packaging."""

import argparse
import json
import subprocess
import sys
from pathlib import Path

from compiler.packager.locale_update_package import package_locale_update


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Package SorceryFontHook artifacts")
    subcommands = parser.add_subparsers(dest="command", required=True)
    player = subcommands.add_parser("package")
    update = subcommands.add_parser("package-locale-update")
    for command in (player, update):
        command.add_argument("--project-root", type=Path, default=Path.cwd())
        command.add_argument("--output-dir", type=Path, required=True)
    update.add_argument("--version")
    update.add_argument("--paratranz-status-json", type=Path)
    update.add_argument("--archive-base-url")
    update.add_argument("--source-root", type=Path)
    update.add_argument("--utf8-root", type=Path)
    options = parser.parse_args(argv)

    root = options.project_root.resolve()
    try:
        if options.command == "package":
            from compiler.packager import release_package

            result = release_package.package(root, options.output_dir)
        else:
            result = package_locale_update(
                root, options.output_dir, version=options.version,
                paratranz_status_json=options.paratranz_status_json,
                archive_base_url=options.archive_base_url,
                source_root=options.source_root, utf8_root=options.utf8_root,
            )
    except subprocess.CalledProcessError as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return error.returncode
    except (ImportError, OSError, ValueError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2
    print(json.dumps(result))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
