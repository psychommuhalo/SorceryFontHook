"""Command line entry point for the SorceryFontHook build toolchain."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

from packages.packager.build_graph import build, doctor
from packages.packager.incremental_selection import changed_path_policy
from packages.packager.locale_update_package import package_locale_update
from packages.packager.release_package import package


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Build SorceryFontHook developer artifacts")
    subcommands = parser.add_subparsers(dest="command", required=True)
    for name in ("doctor", "build", "package", "package-locale-update"):
        command = subcommands.add_parser(name)
        command.add_argument("--project-root", type=Path, default=Path.cwd())
        if name == "build":
            command.add_argument("--profile", action="append", dest="profiles")
            command.add_argument(
                "--incremental",
                nargs="+",
                metavar="PATH",
                help="execute selected localization tasks for changed repository paths",
            )
            command.add_argument(
                "--full",
                action="store_true",
                help="maintenance/bootstrap mode: execute the complete staged build",
            )
        if name in ("build", "package", "package-locale-update"):
            command.add_argument("--preview-templates", action="store_true",
                help="enable structurally validated FightScenes layouts and translated stage-zero templates")
            command.add_argument("--no-cache", action="store_true")
        if name in ("build", "package"):
            command.add_argument("--fallback-font", type=Path)
        if name in ("package", "package-locale-update"):
            command.add_argument("--output-dir", type=Path, required=True)
        if name == "package-locale-update":
            command.add_argument("--version")
            command.add_argument("--paratranz-status-json", type=Path)
            command.add_argument("--archive-base-url")
            command.add_argument("--game-metadata", type=Path)
            command.add_argument("--locale-pak", action="store_true", default=True,
                                 help="emit a single G2 overlay archive in the update ZIP (default)")
            command.add_argument("--template-context-root", type=Path,
                                 help="checked-in template layer for restoring stripped binding metadata")
        if name == "package":
            command.add_argument("--distance-font-tool", type=Path, help="retired distance-font build option")
            command.add_argument("--emit-bitmap-pack", action="store_true", help="retired bitmap package option")
            command.add_argument("--emit-font-kit", action="store_true", help="retired font kit option")
            command.add_argument(
                "--ci-evidence",
                action="store_true",
                help="request CI-only SHA256SUMS and external attestation evidence",
            )
    return parser


def _write_json_result(result: dict) -> None:
    """Emit a machine-readable build result independently of the console code page."""

    payload = (json.dumps(result, ensure_ascii=False, sort_keys=True) + "\n").encode("utf-8")
    buffer = getattr(sys.stdout, "buffer", None)
    if buffer is not None:
        buffer.write(payload)
        buffer.flush()
        return
    sys.stdout.write(payload.decode("utf-8"))


def main(argv: list[str] | None = None) -> int:
    options = _parser().parse_args(argv)
    root = options.project_root.resolve()
    fallback_font = getattr(options, "fallback_font", None)
    if fallback_font is not None and not fallback_font.is_absolute():
        fallback_font = root / fallback_font
    try:
        if options.command == "doctor":
            result = doctor(root)
        elif options.command == "build":
            build_options = {
                "profiles": options.profiles,
                "fallback_font": fallback_font,
            }
            if options.full and options.incremental is not None:
                print("ERROR: --full cannot be combined with --incremental", file=sys.stderr)
                return 2
            if options.incremental is not None:
                build_options["incremental_paths"] = options.incremental
            if options.full:
                build_options["full"] = True
            if options.preview_templates:
                build_options["preview_templates"] = True
            if options.no_cache:
                build_options["no_cache"] = True
            result = build(root, **build_options)
        elif options.command == "package-locale-update":
            result = package_locale_update(
                root, options.output_dir, version=options.version,
                paratranz_status_json=options.paratranz_status_json,
                archive_base_url=options.archive_base_url,
                game_metadata=options.game_metadata,
                locale_pak=options.locale_pak,
                context_root=options.template_context_root,
                preview_templates=options.preview_templates, no_cache=options.no_cache,
            )
        else:
            package_options = {
                "fallback_font": fallback_font,
                "ci_evidence": options.ci_evidence,
            }
            if options.no_cache:
                package_options["no_cache"] = True
            for flag in ("distance-font-tool", "emit-bitmap-pack", "emit-font-kit"):
                if getattr(options, flag.replace("-", "_")):
                    print(f"--{flag} is ignored. Packaging bundled vector fonts.", file=sys.stderr)
            if options.preview_templates:
                package_options["preview_templates"] = True
            result = package(root, options.output_dir, **package_options)
    except subprocess.CalledProcessError as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return error.returncode
    except (OSError, ValueError, ImportError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2
    _write_json_result(result)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
