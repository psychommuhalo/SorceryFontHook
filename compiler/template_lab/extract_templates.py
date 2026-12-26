"""Export the compiler's native Ink rows as ParaTranz translation routes."""

from pathlib import Path

import orjson

from compiler.packager.locale_compiler import native_documents, native_entries, read_native_document


ROUTE_SIZE_LIMIT = 15_000_000


def extract_rows(doc, adapter, *, member) -> list[dict]:
    """Extract translator rows for one native AST with any indexed story already expanded."""
    return [entry.row for entry in native_entries(doc, adapter, member=member)]


def _write_route(output_dir, route, rows):
    path = output_dir / route
    rows = list(rows)
    data = orjson.dumps(rows, option=orjson.OPT_APPEND_NEWLINE)
    if len(data) >= ROUTE_SIZE_LIMIT:
        raise ValueError(f"Native Ink route exceeds the size limit: {route} ({len(data)} bytes)")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return len(rows)


def extract_templates(repo_root: Path, source_root: Path, output_dir: Path, *,
                      volumes=(3, 4), kinds=("story", "fight")) -> dict[str, int]:
    """Write the selected routes and return the number of rows in each output JSON file."""
    counts = {}
    for adapter, member, route in native_documents(repo_root, source_root, volumes=volumes, kinds=kinds):
        doc, _ = read_native_document(source_root, adapter, member)
        rows = extract_rows(doc, adapter, member=member)
        counts[route] = _write_route(output_dir, route, rows)
    return counts
