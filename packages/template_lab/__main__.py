from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

from packages.packager.core import ImportValidationError, _parse_json_bytes, load_translation_snapshot
from packages.packager.template_compiler import (
    build_template_report, compile_publication_groups, write_report_pair, write_runtime_layouts,
)
from .paratranz_api import add_paratranz_commands
from .paratranz_exchange import DEFAULT_MAX_BYTES, export_candidate, export_paratranz_shards, restore_paratranz_shards


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m packages.template_lab")
    commands = parser.add_subparsers(dest="command", required=True)
    add_paratranz_commands(commands)
    for name in ("extract-extras", "extract-fight-names"):
        extract = commands.add_parser(name)
        extract.add_argument("--source-root", type=Path, required=True)
        extract.add_argument("--output-dir", type=Path, required=True)
    ui = commands.add_parser("extract-ui-strings")
    ui.add_argument("--exe", type=Path, required=True)
    ui.add_argument("--output", type=Path, required=True)
    textures = commands.add_parser("list-ui-textures")
    textures.add_argument("--source-root", type=Path, required=True)
    textures.add_argument("--output", type=Path, required=True)
    trace = commands.add_parser("analyze-branch-trace")
    trace.add_argument("--trace", type=Path, nargs="+", action="extend", required=True)
    trace.add_argument("--source-root", type=Path, required=True)
    trace.add_argument("--registry", type=Path, required=True)
    trace.add_argument("--output-dir", type=Path, required=True)
    compile_templates = commands.add_parser("compile-templates")
    compile_templates.add_argument("--translations-root", type=Path, required=True)
    compile_templates.add_argument("--source-root", type=Path, required=True)
    compile_templates.add_argument("--registry", type=Path, required=True)
    compile_templates.add_argument("--output", type=Path, required=True)
    compile_templates.add_argument("--report-out", type=Path, required=True)
    export = commands.add_parser("export-paratranz-shards")
    export.add_argument("--translations-root", required=True, type=Path)
    export.add_argument("--registry", required=True, type=Path)
    export.add_argument("--output-dir", required=True, type=Path)
    export.add_argument("--max-bytes", default=DEFAULT_MAX_BYTES, type=int)
    export.add_argument("--lossless", action="store_true")
    candidate = commands.add_parser("export-paratranz-candidate")
    candidate.add_argument("--candidate", required=True, type=Path)
    candidate.add_argument("--output-dir", "--output", required=True, type=Path)
    candidate.add_argument("--max-bytes", default=DEFAULT_MAX_BYTES, type=int)
    candidate.add_argument("--groups", type=Path)
    restore = commands.add_parser("restore-paratranz-shards")
    restore.add_argument("--input-dir", required=True, type=Path)
    restore.add_argument("--manifest", required=True, type=Path)
    restore.add_argument("--baseline-root", required=True, type=Path)
    restore.add_argument("--output-dir", required=True, type=Path)
    restore.add_argument("--lossless", action="store_true")
    return parser


def _compile(args: argparse.Namespace) -> None:
    data = args.registry.read_bytes()
    registry = _parse_json_bytes(data, str(args.registry))
    paths = registry.get("translation_paths") if isinstance(registry, dict) else None
    if not isinstance(paths, list) or not all(isinstance(path, str) for path in paths):
        raise ImportValidationError("localization registry translation_paths must be an array")
    snapshot = load_translation_snapshot(args.translations_root, allowlist=tuple(paths))
    compilation = compile_publication_groups(
        snapshot, registry, args.source_root, preview_templates=registry.get("preview_templates") is True,
    )
    write_runtime_layouts(args.output, compilation, hashlib.sha256(data).hexdigest())
    report, _ = write_report_pair(args.report_out, build_template_report(registry, compilation))
    print(f"OK layouts={len(compilation.layouts) + len(compilation.branch_layouts)} output={args.output} report={report}")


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
        elif args.command == "analyze-branch-trace":
            from .branch_trace_report import analyze_branch_trace

            analyze_branch_trace(args.trace, args.source_root, args.registry, args.output_dir)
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
            result = export_paratranz_shards(args.translations_root, args.registry, args.output_dir,
                                             max_bytes=args.max_bytes, lossless=args.lossless)
            print(f"OK files={result['files']} rows={result['rows']} parts={result['parts']} output={args.output_dir}")
        elif args.command == "export-paratranz-candidate":
            result = export_candidate(args.candidate, args.output_dir, max_bytes=args.max_bytes, groups_path=args.groups)
            print(json.dumps(result, ensure_ascii=False))
        elif args.command == "restore-paratranz-shards":
            result = restore_paratranz_shards(args.input_dir, args.manifest, args.baseline_root, args.output_dir,
                                              lossless=args.lossless)
            print(f"OK files={result['files']} rows={result['rows']} output={args.output_dir}")
        else:
            _compile(args)
        return 0
    except (ImportValidationError, OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
