from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from .paratranz_api import DEFAULT_MAX_BYTES, add_paratranz_commands, export_paratranz_shards, restore_paratranz_shards


_SOURCE_ROOT = Path(__file__).resolve().parents[2] / "localization" / "source"


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m compiler.template_lab")
    commands = parser.add_subparsers(dest="command", required=True)
    add_paratranz_commands(commands)
    for name in ("extract-extras", "extract-fight-names"):
        extract = commands.add_parser(name)
        extract.add_argument("--source-root", type=Path, default=_SOURCE_ROOT)
        extract.add_argument("--output-dir", type=Path, required=True)
    ui = commands.add_parser("extract-ui-strings")
    ui.add_argument("--exe", type=Path, required=True)
    ui.add_argument("--output", type=Path, required=True)
    textures = commands.add_parser("list-ui-textures")
    textures.add_argument("--source-root", type=Path, default=_SOURCE_ROOT)
    textures.add_argument("--output", type=Path, required=True)
    export = commands.add_parser("export-paratranz-shards")
    export.add_argument("--translations-root", required=True, type=Path)
    export.add_argument("--output-dir", required=True, type=Path)
    export.add_argument("--max-bytes", default=DEFAULT_MAX_BYTES, type=int)
    restore = commands.add_parser("restore-paratranz-shards")
    source = restore.add_mutually_exclusive_group(required=True)
    source.add_argument("--input-dir", type=Path)
    source.add_argument("--archive", type=Path)
    restore.add_argument("--output-dir", required=True, type=Path)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        if hasattr(args, "run_paratranz"):
            return args.run_paratranz(args)
        if args.command in {"extract-extras", "extract-fight-names"}:
            from .extras_extract import extract_extras, extract_fight_names

            extract = extract_fight_names if args.command == "extract-fight-names" else extract_extras
            counts = extract(args.source_root, args.output_dir)
            for route, count in counts.items():
                print(f"{route}: {count}")
            print(f"OK files={len(counts)} rows={sum(counts.values())} output={args.output_dir}")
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
        return 0
    except (OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
