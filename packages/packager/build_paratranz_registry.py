"""Build the immutable exact-identity registry for a packaged ParaTranz export."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from packages.packager.build_contracts import canonical_json_bytes
from packages.packager.branch_flush import load_story_documents
from packages.packager.registry_v3 import build_registry_v3


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--translations-root", type=Path, required=True)
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--obb-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--branch-flush-inventory", type=Path)
    parser.add_argument("--branch-flush-source-root", type=Path)
    args = parser.parse_args()
    inventory_path = args.branch_flush_inventory or args.source_root.parent / "body-branch-flush-v1-inventory.json"
    branch_options = {}
    if args.branch_flush_inventory is not None or inventory_path.exists():
        branch_options = {
            "frozen_inventory": json.loads(inventory_path.read_text(encoding="utf-8")),
            "story_documents": load_story_documents(args.branch_flush_source_root or args.source_root),
        }
    elif args.branch_flush_source_root is not None:
        parser.error("--branch-flush-source-root requires a branch-flush inventory")
    registry = build_registry_v3(args.translations_root, args.source_root, args.obb_root, **branch_options)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(canonical_json_bytes(registry))
    counts = registry["counts"]
    print(
        f"OK legacy_leaf_rows={counts['legacy_leaf_rows']} "
        f"legacy_active_leaf_targets={counts['legacy_active_leaf_targets']} "
        f"template_owned_rows={counts['template_owned_rows']} "
        f"shadowed_aliases={counts['shadowed_aliases']} "
        f"template_rows={counts['template_rows']} "
        f"v3_active_targets={counts['v3_active_targets']} "
        f"branch_flush_windows={counts['branch_flush_windows']} "
        f"files={counts['physical_files']} output={args.output}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
