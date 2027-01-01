from __future__ import annotations

import argparse
import json
import sys
import zlib
from pathlib import Path

from .paratranz_api import (
    DEFAULT_MAX_BYTES, add_paratranz_commands, export_paratranz_shards, restore_paratranz_shards, stage_paratranz_routes,
)


_REPO_ROOT = Path(__file__).resolve().parents[2]
_SOURCE_ROOT = _REPO_ROOT / "localization" / "source"
_AUDIT_OUTPUT = _REPO_ROOT / ".generated" / "m7-audit" / "s12-coverage-audit.md"


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m compiler.template_lab")
    commands = parser.add_subparsers(dest="command", required=True)
    add_paratranz_commands(commands)
    for name in ("extract-extras", "extract-fight-names"):
        extract = commands.add_parser(name)
        extract.add_argument("--source-root", type=Path, default=_SOURCE_ROOT)
        extract.add_argument("--output-dir", type=Path, required=True)
        extract.add_argument("--obb-dir", type=Path, help="read original resources from the game archives")
        if name == "extract-extras":
            extract.add_argument("--volumes", type=int, nargs="+", choices=(1, 2, 3, 4))
    for name in ("extract-story-templates", "extract-fight-templates"):
        extract = commands.add_parser(name)
        extract.add_argument("--source-root", type=Path, default=_SOURCE_ROOT)
        extract.add_argument("--output-dir", type=Path, required=True)
        extract.add_argument("--volumes", type=int, nargs="+", choices=(1, 2, 3, 4), default=(3, 4))
    audit = commands.add_parser("audit-s12-coverage")
    audit.add_argument("--obb-dir", type=Path, default=_REPO_ROOT.parent)
    audit.add_argument("--translations-root", type=Path, default=_REPO_ROOT / "utf8" / "模版句")
    audit.add_argument("--output", type=Path, default=_AUDIT_OUTPUT)
    ui = commands.add_parser("extract-ui-strings")
    ui.add_argument("--exe", type=Path, required=True)
    ui.add_argument("--output", type=Path, required=True)
    textures = commands.add_parser("list-ui-textures")
    textures.add_argument("--source-root", type=Path, default=_SOURCE_ROOT)
    textures.add_argument("--output", type=Path, required=True)
    export_textures = commands.add_parser("export-ui-textures")
    export_textures.add_argument("--obb", type=Path, default=_REPO_ROOT.parent / "common.obb")
    export_textures.add_argument("--output-dir", type=Path, required=True)
    verify_textures = commands.add_parser("verify-ui-textures")
    verify_textures.add_argument("--obb", type=Path, default=_REPO_ROOT.parent / "common.obb")
    verify_textures.add_argument("--input-dir", type=Path, required=True)
    export = commands.add_parser("export-paratranz-shards")
    export.add_argument("--translations-root", required=True, type=Path)
    export.add_argument("--output-dir", required=True, type=Path)
    export.add_argument("--max-bytes", default=DEFAULT_MAX_BYTES, type=int)
    restore = commands.add_parser("restore-paratranz-shards")
    source = restore.add_mutually_exclusive_group(required=True)
    source.add_argument("--input-dir", type=Path)
    source.add_argument("--archive", type=Path)
    restore.add_argument("--output-dir", required=True, type=Path)
    stage = commands.add_parser("stage-paratranz-routes")
    stage.add_argument("--input-dir", required=True, type=Path)
    stage.add_argument("--output-dir", required=True, type=Path)
    return parser


def _print_counts(counts: dict[str, int], output_dir: Path) -> None:
    for route, count in counts.items():
        print(f"{route}: {count}")
    print(f"OK files={len(counts)} rows={sum(counts.values())} output={output_dir}")


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        if hasattr(args, "run_paratranz"):
            return args.run_paratranz(args)
        if args.command in {"extract-story-templates", "extract-fight-templates"}:
            from .extract_templates import extract_templates

            kind = args.command.split("-")[1]
            counts = extract_templates(_REPO_ROOT, args.source_root, args.output_dir,
                                       volumes=tuple(dict.fromkeys(args.volumes)), kinds=(kind,))
            _print_counts(counts, args.output_dir)
        elif args.command == "audit-s12-coverage":
            from .extras_extract import audit_s12_coverage

            counts = audit_s12_coverage(_REPO_ROOT, args.obb_dir, args.translations_root, args.output)
            print("OK " + " ".join(f"{key}={count}" for key, count in counts.items()) + f" output={args.output}")
        elif args.command in {"export-ui-textures", "verify-ui-textures"}:
            from . import ui_textures

            if args.command == "export-ui-textures":
                count = ui_textures.export_textures(args.obb, args.output_dir)
                print(f"OK textures={count} output={args.output_dir} Exported {count} textures")
            else:
                errors = ui_textures.verify_textures(args.obb, args.input_dir)
                if errors:
                    print("\n".join(errors), file=sys.stderr)
                    return 1
                count = len(ui_textures.TEXTURES)
                print(f"OK textures={count} input={args.input_dir} Verified {count} PNGs")
        elif args.command in {"extract-extras", "extract-fight-names"}:
            from .extras_extract import extract_extras, extract_fight_names

            if args.command == "extract-fight-names":
                counts = extract_fight_names(args.source_root, args.output_dir, obb_dir=args.obb_dir)
            else:
                volumes = {"volumes": tuple(dict.fromkeys(args.volumes))} if args.volumes else {}
                counts = extract_extras(args.source_root, args.output_dir, obb_dir=args.obb_dir, **volumes)
            _print_counts(counts, args.output_dir)
        elif args.command in {"extract-ui-strings", "list-ui-textures"}:
            if args.command == "extract-ui-strings":
                from .ui_strings_extract import extract_ui_strings

                records = extract_ui_strings(args.exe)
            else:
                from .extras_extract import list_ui_textures

                records = list_ui_textures(args.source_root)
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(json.dumps(records, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            print(f"OK records={len(records)} output={args.output}")
        elif args.command == "export-paratranz-shards":
            count = export_paratranz_shards(args.translations_root, args.output_dir, max_bytes=args.max_bytes)
            print(f"OK parts={count} output={args.output_dir}")
        elif args.command == "restore-paratranz-shards":
            result = restore_paratranz_shards(args.archive or args.input_dir, args.output_dir)
            print(f"OK files={result['routes']} output={args.output_dir}")
        elif args.command == "stage-paratranz-routes":
            stage_paratranz_routes(_REPO_ROOT, args.input_dir, args.output_dir)
        return 0
    except (OSError, ValueError, zlib.error) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
