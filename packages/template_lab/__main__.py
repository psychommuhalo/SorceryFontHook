from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

from packages.packager.apply import run_import
from packages.packager.branch_flush import load_story_documents
from .body_render_inventory import write_body_render_inventory
from packages.packager.core import (
    ImportValidationError,
    _parse_json_bytes,
    load_translation_snapshot,
)
from .paratranz_api import add_paratranz_commands
from .paratranz_exchange import (
    DEFAULT_MAX_BYTES,
    export_candidate,
    export_paratranz_shards,
    restore_paratranz_shards,
)
from .reports import (
    build_migration_report,
    build_ordering_report,
    build_template_report,
    build_template_export_diff,
    write_report_pair,
)
from .sentence_corpus import export_sentence_corpus
from packages.packager.template_compiler import compile_publication_groups, write_runtime_layouts
from packages.packager.registry_v3 import rebuild_registry_v3_for_snapshot
from .template_export import (
    build_final_render_inventory,
    build_template_export_inputs,
    export_template_snapshot,
)
from .utf8_regeneration import (
    _validate_prior_inputs,
    _validate_prior_review_inputs,
    regenerate_utf8_paratranz,
)


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m packages.template_lab")
    subparsers = parser.add_subparsers(dest="command", required=True)
    add_paratranz_commands(subparsers)
    for command, help_text in (
        ("extract-extras", "extract additional OBB translations"),
        ("extract-fight-names", "extract FightScenes names and possessives"),
    ):
        extract = subparsers.add_parser(command, help=help_text)
        extract.add_argument("--source-root", type=Path, required=True)
        extract.add_argument("--output-dir", type=Path, required=True)
    native_ui = subparsers.add_parser("extract-ui-strings", help="extract native UI strings from the game executable")
    native_ui.add_argument("--exe", type=Path, required=True)
    native_ui.add_argument("--output", type=Path, required=True)
    textures = subparsers.add_parser("list-ui-textures", help="list candidate UI textures and image dimensions")
    textures.add_argument("--source-root", type=Path, required=True)
    textures.add_argument("--output", type=Path, required=True)
    trace = subparsers.add_parser("analyze-branch-trace", help="summarize runtime branch observations")
    trace.add_argument("--trace", type=Path, nargs="+", action="extend", required=True)
    trace.add_argument("--source-root", type=Path, required=True)
    trace.add_argument("--registry", type=Path, required=True)
    trace.add_argument("--output-dir", type=Path, required=True)
    apply = subparsers.add_parser("import", help="build verified localized OBB files")
    export_templates = subparsers.add_parser(
        "export-templates", help="export human-readable structured sentence rows"
    )
    compile_templates = subparsers.add_parser(
        "compile-templates", help="compile complete structured sentence publication groups"
    )
    sentence_corpus = subparsers.add_parser(
        "export-sentence-corpus", help="write one compact full-source TXT corpus per ParaTranz file"
    )
    body_render_boundaries = subparsers.add_parser(
        "body-render-boundaries",
        help="write a source-only authoritative body render-boundary review bundle",
    )
    export_paratranz = subparsers.add_parser(
        "export-paratranz-shards", help="write size-limited ParaTranz upload files"
    )
    candidate_paratranz = subparsers.add_parser(
        "export-paratranz-candidate", help="write template-atomic ParaTranz shards from a review candidate"
    )
    candidate_paratranz.add_argument("--candidate", required=True, type=Path)
    candidate_paratranz.add_argument("--output-dir", "--output", required=True, type=Path)
    candidate_paratranz.add_argument("--max-bytes", default=DEFAULT_MAX_BYTES, type=int)
    candidate_paratranz.add_argument("--groups", type=Path, help="exact template membership report")
    restore_paratranz = subparsers.add_parser(
        "restore-paratranz-shards", help="restore ParaTranz parts to authoritative routes"
    )
    merge_utf8 = subparsers.add_parser(
        "merge-utf8",
        help="merge UTF-8 review trees and publish a staged structured ParaTranz snapshot",
    )
    merge_utf8.add_argument(
        "--complete-root", "--complete", dest="complete_root", required=True, type=Path
    )
    merge_utf8.add_argument(
        "--template-root", "--template", dest="template_root", required=True, type=Path
    )
    merge_utf8.add_argument(
        "--source-root", "--source", dest="source_root", required=True, type=Path
    )
    merge_utf8.add_argument(
        "--structure-root", "--structure", dest="structure_root", required=True, type=Path
    )
    merge_utf8.add_argument("--output-dir", "--output", dest="output_dir", required=True, type=Path)
    translation_authority = merge_utf8.add_mutually_exclusive_group()
    translation_authority.add_argument(
        "--template-authority",
        action="store_true",
        help="normal default: retain current template author values and approved empty rows; complete is exact fallback only",
    )
    translation_authority.add_argument(
        "--complete-authority",
        action="store_true",
        help="explicit compatibility mode: complete values override same exact template identity",
    )
    authority = merge_utf8.add_mutually_exclusive_group()
    authority.add_argument("--registry", type=Path)
    authority.add_argument("--expected-identities", type=Path)
    authority.add_argument("--template-snapshot", type=Path)
    merge_utf8.add_argument("--branch-flush-inventory", type=Path)
    merge_utf8.add_argument("--branch-flush-source-root", type=Path)
    merge_utf8.add_argument(
        "--prior-ownership",
        type=Path,
        help="formal fixed-literal ownership report from the previous generation",
    )
    merge_utf8.add_argument(
        "--prior-retired-archive",
        type=Path,
        help="retired fixed-translation archive paired with --prior-ownership",
    )
    merge_utf8.add_argument(
        "--prior-review-root",
        type=Path,
        help="previous UTF-8 candidate root containing review artifact reports",
    )
    merge_utf8.add_argument(
        "--prior-template-groups",
        type=Path,
        help="previous template-groups report paired with --prior-review-index",
    )
    merge_utf8.add_argument(
        "--prior-review-index",
        type=Path,
        help="previous review-index report paired with --prior-template-groups",
    )
    merge_utf8.add_argument(
        "--workers", type=int, default=8,
        help="number of independent preparation workers; final ordering remains deterministic",
    )
    apply.add_argument("--translations-root", required=True, type=Path)
    apply.add_argument("--source-root", required=True, type=Path)
    apply.add_argument("--obb-root", required=True, type=Path)
    apply.add_argument("--output-dir", required=True, type=Path)
    apply.add_argument("--report-out", type=Path)
    export_templates.add_argument("--translations-root", required=True, type=Path)
    export_templates.add_argument("--source-root", required=True, type=Path)
    export_templates.add_argument("--output-dir", required=True, type=Path)
    export_templates.add_argument("--priority-report-out", type=Path)
    export_templates.add_argument("--migration-report-out", type=Path)
    export_templates.add_argument("--diff-report-out", type=Path)
    export_templates.add_argument("--ordering-report-out", type=Path)
    export_templates.add_argument("--render-inventory-out", type=Path)
    export_templates.add_argument("--branch-flush-inventory", type=Path)
    export_templates.add_argument("--branch-flush-source-root", type=Path)
    export_templates.add_argument(
        "--allow-unresolved-templates",
        action="store_true",
        help=(
            "retain stale .__template__ rows as review-only unresolved candidates "
            "with warnings instead of failing closed"
        ),
    )
    compile_templates.add_argument("--translations-root", required=True, type=Path)
    compile_templates.add_argument("--source-root", required=True, type=Path)
    compile_templates.add_argument("--registry", required=True, type=Path)
    compile_templates.add_argument("--output", required=True, type=Path)
    compile_templates.add_argument(
        "--report-out", dest="report_output", required=True, type=Path
    )
    compile_templates.add_argument("--render-inventory-out", type=Path)
    compile_templates.add_argument("--branch-flush-inventory", type=Path)
    compile_templates.add_argument("--branch-flush-source-root", type=Path)
    sentence_corpus.add_argument("--translations-root", required=True, type=Path)
    sentence_corpus.add_argument("--registry", required=True, type=Path)
    sentence_corpus.add_argument("--output-dir", required=True, type=Path)
    body_render_boundaries.add_argument("--source-root", required=True, type=Path)
    body_render_boundaries.add_argument("--branch-flush-inventory", required=True, type=Path)
    body_render_boundaries.add_argument("--output-dir", required=True, type=Path)
    export_paratranz.add_argument("--translations-root", required=True, type=Path)
    export_paratranz.add_argument("--registry", required=True, type=Path)
    export_paratranz.add_argument("--output-dir", required=True, type=Path)
    export_paratranz.add_argument("--max-bytes", default=DEFAULT_MAX_BYTES, type=int)
    export_paratranz.add_argument(
        "--lossless",
        action="store_true",
        help="preserve context and all canonical row fields for supplemental manual merges",
    )
    restore_paratranz.add_argument("--input-dir", required=True, type=Path)
    restore_paratranz.add_argument("--manifest", required=True, type=Path)
    restore_paratranz.add_argument("--baseline-root", required=True, type=Path)
    restore_paratranz.add_argument("--output-dir", required=True, type=Path)
    restore_paratranz.add_argument(
        "--lossless",
        action="store_true",
        help="preserve downloaded context and all canonical row fields",
    )
    return parser


def _canonical_registry_bytes(registry: dict[str, object]) -> bytes:
    """Use one deterministic registry identity for runtime binding and reports."""

    return json.dumps(
        registry, ensure_ascii=False, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")


_TEMPLATE_EXPORT_REPORT_ATTRIBUTES = (
    "priority_report_out",
    "migration_report_out",
    "diff_report_out",
    "ordering_report_out",
    "render_inventory_out",
)


def _validate_template_export_report_paths(args: argparse.Namespace) -> None:
    """Fail before export if report artifacts could overwrite its inputs or outputs."""

    roots = tuple(
        path.resolve(strict=False)
        for path in (args.translations_root, args.source_root, args.output_dir)
    )
    targets = tuple(
        target
        for attribute in _TEMPLATE_EXPORT_REPORT_ATTRIBUTES
        if (stem := getattr(args, attribute)) is not None
        for target in (
            stem.with_suffix(".json").resolve(strict=False),
            stem.with_suffix(".txt").resolve(strict=False),
        )
    )
    if len(set(targets)) != len(targets):
        raise ImportValidationError("template export report targets must be distinct")
    for target in targets:
        for root in roots:
            if target.is_relative_to(root) or root.is_relative_to(target):
                raise ImportValidationError(
                    "template export report target must not overlap an input or output root: "
                    f"{target} <> {root}"
                )


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        if hasattr(args, "run_paratranz"):
            return args.run_paratranz(args)
        if args.command in {"extract-extras", "extract-fight-names"}:
            from .extras_extract import extract_extras, extract_fight_names

            fight_names = args.command == "extract-fight-names"
            extract = extract_fight_names if fight_names else extract_extras
            counts = extract(args.source_root, args.output_dir)
            for route, count in counts.items():
                print(f"{route}: {count}")
            if fight_names:
                scenes = [count for route, count in counts.items() if "/FightScenes/" in route]
                print(f"OK scenes={len(scenes)} rows={sum(scenes)} "
                      f"summary_files={len(counts) - len(scenes)} output={args.output_dir}")
            else:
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
            result = export_paratranz_shards(
                args.translations_root,
                args.registry,
                args.output_dir,
                max_bytes=args.max_bytes,
                lossless=args.lossless,
            )
            print(
                f"OK files={result['files']} rows={result['rows']} "
                f"parts={result['parts']} output={args.output_dir}"
            )
        elif args.command == "export-paratranz-candidate":
            result = export_candidate(args.candidate, args.output_dir, max_bytes=args.max_bytes,
                                      groups_path=args.groups)
            print(json.dumps(result, ensure_ascii=False))
        elif args.command == "restore-paratranz-shards":
            result = restore_paratranz_shards(
                args.input_dir,
                args.manifest,
                args.baseline_root,
                args.output_dir,
                lossless=args.lossless,
            )
            print(
                f"OK files={result['files']} rows={result['rows']} output={args.output_dir}"
            )
        elif args.command == "body-render-boundaries":
            result = write_body_render_inventory(
                args.source_root, args.branch_flush_inventory, args.output_dir
            )
            counts = result["disposition_counts"]
            print(
                f"OK output={result['output_dir']} boundary_records={result['boundary_records']} "
                f"templateable={counts['templateable']} "
                f"runtime-probe-required={counts['runtime-probe-required']} "
                f"permanent-barrier={counts['permanent-barrier']} "
                f"no-template-needed={counts['no-template-needed']} "
                f"inventory_sha256={result['canonical_sha256']}"
            )
        elif args.command == "import":
            report_out = args.report_out.resolve() if args.report_out is not None else None
            if report_out is not None and any(
                report_out.is_relative_to(root.resolve())
                for root in (args.translations_root, args.source_root, args.obb_root)
            ):
                raise ImportValidationError("import report must not overwrite input files")
            result = run_import(args.translations_root, args.source_root, args.obb_root, args.output_dir)
            if report_out is not None:
                report_out.parent.mkdir(parents=True, exist_ok=True)
                report_out.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            print(
                f"OK rows={result['rows']} applied={result['applied']} "
                f"containers={len(result['containers'])} output={args.output_dir}"
            )
        elif args.command == "export-templates":
            _validate_template_export_report_paths(args)
            branch_options = {}
            default_inventory = (
                args.source_root.parent / "body-branch-flush-v1-inventory.json"
            )
            inventory = args.branch_flush_inventory
            story_root = args.branch_flush_source_root
            if inventory is None and story_root is None and default_inventory.is_file():
                inventory = default_inventory
                story_root = args.source_root
            if (
                inventory is not None
                and story_root is not None
            ):
                branch_options = {
                    "frozen_inventory": json.loads(
                        inventory.read_text(encoding="utf-8")
                    ),
                    "story_documents": load_story_documents(
                        story_root
                    ),
                }
            elif (
                inventory is not None
                or story_root is not None
            ):
                raise ImportValidationError(
                    "branch-flush inventory and source root must be supplied together"
                )
            export_options = dict(branch_options)
            if args.allow_unresolved_templates:
                export_options["allow_unresolved_templates"] = True
            result = export_template_snapshot(
                args.translations_root,
                args.source_root,
                args.output_dir,
                **export_options,
            )
            if args.priority_report_out is not None:
                write_report_pair(
                    args.priority_report_out, result.priority_pool_report
                )
            migration_report_path = None
            if args.migration_report_out is not None:
                migration_report_path, _ = write_report_pair(
                    args.migration_report_out, build_migration_report(result)
                )
            diff_report_path = None
            if args.diff_report_out is not None:
                diff_report_path, _ = write_report_pair(
                    args.diff_report_out,
                    build_template_export_diff(result),
                )
            ordering_report_path = None
            if args.ordering_report_out is not None:
                ordering_report_path, _ = write_report_pair(
                    args.ordering_report_out, build_ordering_report(result)
                )
            render_inventory_report_path = None
            if args.render_inventory_out is not None:
                render_inventory_report_path, _ = write_report_pair(
                    args.render_inventory_out, result.render_inventory.to_report()
                )
            branch_rows = getattr(result, "branch_flush_rows", ())
            migration_report_suffix = (
                f" migration_report={migration_report_path}"
                if migration_report_path is not None
                else ""
            )
            diff_report_suffix = (
                f" diff_report={diff_report_path}"
                if diff_report_path is not None
                else ""
            )
            ordering_report_suffix = (
                f" ordering_report={ordering_report_path}"
                if ordering_report_path is not None
                else ""
            )
            render_inventory_report_suffix = (
                f" render_inventory_report={render_inventory_report_path}"
                if render_inventory_report_path is not None
                else ""
            )
            print(
                f"OK template_rows={len(result.template_specs) + len(branch_rows)} "
                f"branch_flush_rows={len(branch_rows)} files={result.physical_files} "
                f"output={args.output_dir}{migration_report_suffix}"
                f"{diff_report_suffix}{ordering_report_suffix}"
                f"{render_inventory_report_suffix}"
            )
        elif args.command == "export-sentence-corpus":
            result = export_sentence_corpus(
                args.translations_root, args.registry, args.output_dir
            )
            print(
                f"OK files={result.files} sentences={result.sentences} "
                f"direct_fallbacks={result.direct_fallbacks} "
                f"branch_windows={result.branch_windows} output={args.output_dir}"
            )
        elif args.command == "merge-utf8":
            # Validate before invoking the generator so malformed or
            # overlapping prior authority is rejected even when the command is
            # exercised with a mocked generator by callers/tests.
            _validate_prior_inputs(
                args.prior_ownership,
                args.prior_retired_archive,
                output_dir=args.output_dir,
            )
            _validate_prior_review_inputs(
                args.prior_review_root,
                args.prior_template_groups,
                args.prior_review_index,
                output_dir=args.output_dir,
            )
            frozen_inventory = None
            story_documents = None
            if args.branch_flush_inventory is not None:
                if args.branch_flush_source_root is None:
                    raise ImportValidationError(
                        "branch-flush inventory and source root must be supplied together"
                    )
                frozen_inventory = json.loads(
                    args.branch_flush_inventory.read_text(encoding="utf-8")
                )
                story_documents = load_story_documents(args.branch_flush_source_root)
            elif args.branch_flush_source_root is not None:
                raise ImportValidationError(
                    "branch-flush inventory and source root must be supplied together"
                )
            prior_options = {}
            if args.template_authority:
                prior_options["template_authority"] = True
            elif args.complete_authority:
                prior_options["template_authority"] = False
            if args.prior_ownership is not None:
                prior_options.update({
                    "prior_ownership": args.prior_ownership,
                    "prior_retired_archive": args.prior_retired_archive,
                })
            if args.prior_review_root is not None:
                prior_options["prior_review_root"] = args.prior_review_root
            elif args.prior_template_groups is not None:
                prior_options["prior_template_groups"] = args.prior_template_groups
            if args.prior_review_index is not None:
                prior_options["prior_review_index"] = args.prior_review_index
            result = regenerate_utf8_paratranz(
                args.complete_root,
                args.template_root,
                args.source_root,
                args.structure_root,
                args.output_dir,
                registry_path=args.registry,
                expected_identities=args.expected_identities,
                template_snapshot=args.template_snapshot,
                frozen_inventory=frozen_inventory,
                story_documents=story_documents,
                workers=args.workers,
                **prior_options,
            )
            print(
                f"OK routes={result.routes} rows={result.rows} "
                f"merge_conflicts={len(result.merge.conflicts)} output={result.output_dir}"
            )
        else:
            registry_bytes = args.registry.read_bytes()
            registry = _parse_json_bytes(registry_bytes, str(args.registry))
            if not isinstance(registry, dict):
                raise ImportValidationError("localization registry root must be an object")
            raw_paths = registry.get("translation_paths")
            if not isinstance(raw_paths, list) or not all(
                isinstance(path, str) for path in raw_paths
            ):
                raise ImportValidationError("localization registry translation_paths must be an array")
            export_inputs = None
            frozen_inventory = None
            story_documents = None
            template_policy = {"preview_templates": True} if registry.get("preview_templates") is True else {}
            if args.render_inventory_out is not None:
                branch_options = {}
                if args.branch_flush_inventory is not None and args.branch_flush_source_root is not None:
                    frozen_inventory = json.loads(
                        args.branch_flush_inventory.read_text(encoding="utf-8")
                    )
                    story_documents = load_story_documents(args.branch_flush_source_root)
                    branch_options = {
                        "frozen_inventory": frozen_inventory,
                        "story_documents": story_documents,
                    }
                elif args.branch_flush_inventory is not None or args.branch_flush_source_root is not None:
                    raise ImportValidationError(
                        "branch-flush inventory and source root must be supplied together"
                    )
                export_inputs = build_template_export_inputs(
                    args.translations_root, args.source_root, **branch_options, **template_policy
                )
                snapshot = getattr(export_inputs, "publication_snapshot", export_inputs.output_snapshot)
                registry = rebuild_registry_v3_for_snapshot(
                    snapshot, args.source_root, registry, **branch_options, **template_policy,
                    review_only_rows=getattr(export_inputs, "review_only_rows", None),
                )
            else:
                snapshot = load_translation_snapshot(
                    args.translations_root, allowlist=tuple(raw_paths)
                )
            compilation = compile_publication_groups(snapshot, registry, args.source_root, **template_policy)
            registry_digest_bytes = (
                _canonical_registry_bytes(registry)
                if export_inputs is not None
                else registry_bytes
            )
            registry_sha256 = hashlib.sha256(registry_digest_bytes).hexdigest()
            receipt = write_runtime_layouts(args.output, compilation, registry_sha256)
            report = build_template_report(registry, compilation)
            json_path, _ = write_report_pair(args.report_output, report)
            render_inventory_path = None
            if export_inputs is not None:
                if export_inputs.render_inventory_inputs is None:
                    raise ImportValidationError("missing authoritative render inventory inputs")
                final_inventory = build_final_render_inventory(
                    export_inputs.render_inventory_inputs, receipt.emitted_layouts
                )
                render_inventory_path, _ = write_report_pair(
                    args.render_inventory_out, final_inventory.to_report()
                )
            print(
                f"OK layouts={len(compilation.layouts) + len(compilation.branch_layouts)} "
                f"publication_groups={len(compilation.publication_groups)} "
                f"skipped_groups={len(compilation.skipped_groups)} "
                f"output={args.output} report={json_path}"
                f"{' render_inventory=' + str(render_inventory_path) if render_inventory_path is not None else ''}"
            )
        return 0
    except (ImportValidationError, OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
