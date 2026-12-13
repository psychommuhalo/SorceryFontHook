"""Joined-story traversal ordinals for physical review artifact ordering."""
from __future__ import annotations

from dataclasses import dataclass
from functools import partial
from pathlib import Path
from typing import Any, Mapping

from .ast_schema import is_condition_node as _condition_node
from .core import TranslationRow, _document_for, _indexed_stitch_names, _l_number, _read_source_document, _resolve_row
from .primitives import ImportValidationError, _pointer_tokens, canonical_pointer, resolve_pointer
from .source_window_ir import (
    execution_path as _execution_path,
    pointer_sort_key as _pointer_sort_key,
    render_children,
    visible_expression as _visible_expression,
    walk_source,
    window_bounds,
)


# ``source_pointer_ordinal`` is deliberately a structural JSON-pointer order.
# That is correct for ordinary story leaves, but BuildingBlock definitions are
# stored before ``stitches`` in the source document and therefore otherwise all
# sort at the beginning of a ParaTranz route.  The regeneration exporter uses
# the occurrence order below to anchor a definition at the first current-story
# call site while retaining the definition's own AST order for its members.
_BUILDING_BLOCK_ORDER_CACHE: dict[
    int, tuple[object, dict[str, tuple[int, ...]]]
] = {}

# Ordinal lookup is hot during a full template regeneration: every exported
# row asks for a pointer ordinal, while the same source document contains only
# a few thousand JSON nodes.  Keep one structural pointer index per document
# identity so mapping key scans and path walks happen once.  The document
# object is retained alongside its id to avoid stale results if Python reuses
# an id after an object is collected.  Source documents are immutable inputs
# for a regeneration, so identity caching is sufficient and avoids adding any
# freshness/hash gate.
_SOURCE_POINTER_ORDER_CACHE: dict[
    int, tuple[object, dict[str, tuple[int, ...]]]
] = {}
_SOURCE_OCCURRENCE_ORDER_CACHE: dict[
    int, tuple[object, dict[str, tuple[int, ...]]]
] = {}


def _build_source_pointer_index(document: object) -> dict[str, tuple[int, ...]]:
    """Index every reachable JSON pointer ordinal in one source document."""
    return {node.json_pointer: node.ordinal for node in walk_source(document)}


def _source_pointer_index(document: object) -> dict[str, tuple[int, ...]]:
    cache = _SOURCE_POINTER_ORDER_CACHE.get(id(document))
    if cache is not None and cache[0] is document:
        return cache[1]
    index = _build_source_pointer_index(document)
    _SOURCE_POINTER_ORDER_CACHE[id(document)] = (document, index)
    return index


def _source_pointer_ordinal_uncached(
    document: object, pointer: str, tokens: tuple[str, ...]
) -> tuple[int, ...]:
    """Resolve a pointer while retaining the historical validation errors."""

    current = document
    ordinal: list[int] = []
    for token in tokens:
        if isinstance(current, list):
            if not token.isascii() or not token.isdecimal() or (len(token) > 1 and token.startswith("0")):
                raise ImportValidationError(f"list pointer token is not an index: {pointer}")
            index = int(token)
            if index >= len(current):
                raise ImportValidationError(f"list pointer is out of range: {pointer}")
            ordinal.append(index)
            current = current[index]
        elif isinstance(current, Mapping):
            keys = tuple(current)
            try:
                index = keys.index(token)
            except ValueError as exc:
                raise ImportValidationError(f"mapping pointer is missing: {pointer}") from exc
            ordinal.append(index)
            current = current[token]
        else:
            raise ImportValidationError(f"pointer descends through scalar: {pointer}")
    return tuple(ordinal)


def source_pointer_ordinal(document: object, pointer: str) -> tuple[int, ...]:
    """Return the insertion/array traversal path for an RFC-6901 pointer."""
    if pointer == "":
        return ()
    if not isinstance(pointer, str) or not pointer.startswith("/"):
        raise ImportValidationError(f"invalid source pointer: {pointer}")
    # Keep ordering on the same canonical pointer contract as source
    # resolution.  A permissive ``str.replace`` decoder would otherwise
    # accept malformed escapes (for example ``/a~2``) whenever a mapping
    # happened to contain a key with that literal spelling.
    try:
        tokens = _pointer_tokens(pointer)
    except ImportValidationError as exc:
        raise ImportValidationError(f"invalid source pointer: {pointer}") from exc
    return _source_pointer_ordinal_validated(document, pointer, tokens)


def _source_pointer_ordinal_validated(
    document: object, pointer: str, tokens: tuple[str, ...]
) -> tuple[int, ...]:
    """Lookup a pointer after its RFC-6901 spelling has been validated."""

    indexed = _source_pointer_index(document)
    ordinal = indexed.get(pointer)
    if ordinal is not None:
        return ordinal
    # The index contains every reachable node for ordinary JSON documents.
    # Preserve useful diagnostics for unusual Mapping implementations and
    # malformed/missing paths rather than turning a lookup miss into a generic
    # error.
    return _source_pointer_ordinal_uncached(document, pointer, tokens)


def source_window_ordinal(document: object, pointer: str, window: tuple[int, int] | list[int]) -> tuple[int, ...]:
    """Return the occurrence ordinal of a render root at its window start.

    A root owns a bounded slice below ``pointer``; placing it at the container
    pointer would make every root on that container tie, regardless of where
    its text starts.  BuildingBlock roots also need the occurrence-aware base
    so their definition-local windows follow the block's first story call
    instead of the ``buildingBlocks`` mapping's declaration order.
    """

    start, _ = window_bounds(window)
    return (*source_occurrence_ordinal(document, pointer), start)


def _source_path(tokens: tuple[str | int, ...]) -> str:
    return canonical_pointer(tokens)


def _building_block_anchors(document: object) -> dict[str, tuple[int, ...]]:
    """Return first current-story occurrence ordinal for each BuildingBlock.

    BuildingBlocks may call one another, so direct calls under ``stitches``
    are propagated through the definition call graph.  The graph is tiny
    compared with the translation corpus and is cached by document identity;
    no source-content or freshness gate is involved.  Cycles simply use any
    reachable direct anchor and otherwise fall back to structural order.
    """

    cache = _BUILDING_BLOCK_ORDER_CACHE.get(id(document))
    if cache is not None and cache[0] is document:
        return cache[1]
    if not isinstance(document, Mapping):
        result: dict[str, tuple[int, ...]] = {}
        _BUILDING_BLOCK_ORDER_CACHE[id(document)] = (document, result)
        return result
    definitions = document.get("buildingBlocks")
    stitches = document.get("stitches")
    if not isinstance(definitions, Mapping) or not isinstance(stitches, Mapping):
        result = {}
        _BUILDING_BLOCK_ORDER_CACHE[id(document)] = (document, result)
        return result

    direct: dict[str, list[tuple[int, ...]]] = {}
    edges: dict[str, list[tuple[str, tuple[int, ...]]]] = {}

    visible_children = partial(render_children, condition_before_controls=True)

    def visit(value: Any, path: tuple[str | int, ...], owner: str | None) -> None:
        for node in walk_source(value, path, children=visible_children):
            if not isinstance(node.value, Mapping) or not isinstance(called := node.value.get("buildingBlock"), str):
                continue
            pointer = node.json_pointer
            if owner is None:
                try:
                    ordinal = source_pointer_ordinal(document, pointer)
                except ImportValidationError:
                    ordinal = ()
                direct.setdefault(called, []).append(ordinal)
                continue
            # Reuse the full structural index to retain mapping ordinals.
            try:
                full_ordinal = source_pointer_ordinal(document, pointer)
                owner_ordinal = source_pointer_ordinal(document, canonical_pointer(path))
                local = full_ordinal[len(owner_ordinal):]
            except (ImportValidationError, KeyError, TypeError):
                local = ()
            edges.setdefault(called, []).append((owner, local))

    # Only stitches are direct gameplay occurrences.  Walking the whole
    # document here would incorrectly treat calls inside definitions as direct
    # story positions and recreate the original definition-order bug.
    visit(stitches, ("stitches",), None)
    for name, definition in definitions.items():
        if isinstance(name, str):
            visit(definition, ("buildingBlocks", name), name)

    anchors: dict[str, tuple[int, ...]] = {}
    visiting: set[str] = set()

    def anchor(name: str) -> tuple[int, ...] | None:
        existing = anchors.get(name)
        if existing is not None:
            return existing
        if name in visiting:
            return None
        visiting.add(name)
        candidates = list(direct.get(name, ()))
        for parent, local in edges.get(name, ()):
            parent_anchor = anchor(parent)
            if parent_anchor is not None:
                # The marker keeps a nested call after its caller's root, and
                # the local AST ordinal preserves call order within it.  Use
                # the same root/member tier as definition rows so a parent
                # root is never placed after a child invoked by that root.
                candidates.append((*parent_anchor, 2, *local))
        visiting.remove(name)
        if not candidates:
            return None
        result = min(candidates)
        anchors[name] = result
        return result

    for name in definitions:
        if isinstance(name, str):
            anchor(name)
    _BUILDING_BLOCK_ORDER_CACHE[id(document)] = (document, anchors)
    return anchors


def source_occurrence_ordinal(document: object, pointer: str) -> tuple[int, ...]:
    """Order a pointer by current story occurrence when it is a BuildingBlock.

    Ordinary pointers retain the structural source order.  A pointer below a
    BuildingBlock definition is ordered at the first current-story invocation
    of that block, then by the definition-local AST pointer.  Uncalled blocks
    have no occurrence and retain their structural pointer order as a stable
    fallback.  This function only affects presentation order; it never alters
    identity or render semantics.
    """

    if not isinstance(pointer, str):
        raise ImportValidationError(f"invalid source pointer: {pointer}")
    cached = _SOURCE_OCCURRENCE_ORDER_CACHE.get(id(document))
    if cached is not None and cached[0] is document:
        existing = cached[1].get(pointer)
        if existing is not None:
            return existing

    if pointer == "":
        tokens: tuple[str, ...] = ()
    elif not pointer.startswith("/"):
        raise ImportValidationError(f"invalid source pointer: {pointer}")
    else:
        try:
            decoded = _pointer_tokens(pointer)
        except ImportValidationError as exc:
            raise ImportValidationError(f"invalid source pointer: {pointer}") from exc
        tokens = decoded
    if len(tokens) < 2 or tokens[0] != "buildingBlocks":
        result = _source_pointer_ordinal_validated(document, pointer, tokens)
        if cached is None or cached[0] is not document:
            cached = (document, {})
            _SOURCE_OCCURRENCE_ORDER_CACHE[id(document)] = cached
        cached[1][pointer] = result
        return result
    definitions = document.get("buildingBlocks") if isinstance(document, Mapping) else None
    name = tokens[1]
    if not isinstance(definitions, Mapping) or name not in definitions:
        result = _source_pointer_ordinal_validated(document, pointer, tokens)
        if cached is None or cached[0] is not document:
            cached = (document, {})
            _SOURCE_OCCURRENCE_ORDER_CACHE[id(document)] = cached
        cached[1][pointer] = result
        return result
    anchor = _building_block_anchors(document).get(name)
    if anchor is None:
        result = _source_pointer_ordinal_validated(document, pointer, tokens)
        if cached is None or cached[0] is not document:
            cached = (document, {})
            _SOURCE_OCCURRENCE_ORDER_CACHE[id(document)] = cached
        cached[1][pointer] = result
        return result
    # The structural ordinal is indexed once for the complete source tree.
    # Strip the definition root's structural prefix to obtain the local AST
    # path without constructing a separate index for ``definitions[name]``.
    full_ordinal = _source_pointer_ordinal_validated(document, pointer, tokens)
    root_pointer = _source_path(tokens[:2])
    root_tokens = tokens[:2]
    root_ordinal = _source_pointer_ordinal_validated(document, root_pointer, root_tokens)
    local = full_ordinal[len(root_ordinal):]
    # Root rows precede their direct leaves, and all remain anchored beside the
    # invocation rather than being emitted as a definition tail at route start.
    result = (*anchor, 2, *local)
    if cached is None or cached[0] is not document:
        cached = (document, {})
        _SOURCE_OCCURRENCE_ORDER_CACHE[id(document)] = cached
    cached[1][pointer] = result
    return result


def direct_render_leaf_pointers(document: object, pointer: str) -> tuple[str, ...]:
    """Return string leaves directly owned by a render window.

    A synthetic/review template may sit above an opaque ``buildingBlock``
    invocation.  A plain pointer-prefix test would incorrectly make the
    invocation's *definition* rows members of that template.  Walk the source
    value instead and stop at each invocation; conditions visit ``then`` and
    ``otherwise`` in source branch order while their predicate/control data is
    not render text.

    This is presentation metadata only.  It never evaluates or rewrites the
    source AST and deliberately returns only exact JSON pointers to strings.
    """

    try:
        tokens = tuple(_pointer_tokens(pointer))
        value = resolve_pointer(document, pointer)
    except (ImportValidationError, TypeError):
        return ()

    return tuple(node.json_pointer for node in walk_source(value, tokens, children=render_children)
                 if isinstance(node.value, str))


__all__ = (
    "_pointer_sort_key",
    "source_pointer_ordinal",
    "source_window_ordinal",
    "source_occurrence_ordinal",
    "direct_render_leaf_pointers",
)


@dataclass(frozen=True)
class _ResolvedRow:
    row: TranslationRow
    document_id: str
    pointer: str
    target_kind: str
    source_ordinal: tuple[int, ...] | None = None


def _source_pointer_ordinal_or_none(
    document: object, pointer: str
) -> tuple[int, ...] | None:
    try:
        return source_pointer_ordinal(document, pointer)
    except ImportValidationError:
        return None


_RESOLUTION_CACHE: tuple[tuple[TranslationRow, ...], str, tuple[dict[str, Any], dict[str, Any], tuple[_ResolvedRow, ...]]] | None = None


_RESOLVED_ITEM_CACHE: dict[tuple[str, TranslationRow], _ResolvedRow] = {}


def _resolve_rows(
    rows: tuple[TranslationRow, ...], source_root: Path
) -> tuple[dict[str, Any], dict[str, Any], tuple[_ResolvedRow, ...]]:
    global _RESOLUTION_CACHE
    cache_key = tuple(
        row for row in rows
        if not row.key.endswith((".__template__", ".__body_template__", ".__postpositive_template__"))
    )
    source_key = str(Path(source_root).resolve())
    if _RESOLUTION_CACHE is not None and _RESOLUTION_CACHE[:2] == (cache_key, source_key):
        return _RESOLUTION_CACHE[2]
    # Synthetic rows are exporter metadata, not legacy source keys.  Body
    # render-boundary rows use a distinct suffix because they are review-only,
    # but they must be excluded from the same resolver boundary as ordinary
    # sentence templates.  Otherwise a key such as
    # ``...root.__body_template__`` falls through to the complete-story
    # resolver and is reported as a zero-target story key.
    leaf_rows = tuple(
        row
        for row in rows
        if not row.key.endswith(
            (".__template__", ".__body_template__", ".__postpositive_template__")
        )
    )
    relative_specs = {row.relative_path: _document_for(row.relative_path) for row in leaf_rows}
    document_specs = {spec.id: spec for spec in relative_specs.values()}
    documents = {
        document_id: _read_source_document(source_root, spec)[1]
        for document_id, spec in document_specs.items()
    }
    l_maps = {
        relative: _indexed_stitch_names(source_root, spec)
        for relative, spec in relative_specs.items()
        if spec.adapter == "story-reference"
    }
    resolved: list[_ResolvedRow] = []
    for row in leaf_rows:
        cached = _RESOLVED_ITEM_CACHE.get((source_key, row))
        if cached is not None:
            resolved.append(cached)
            continue
        spec = relative_specs[row.relative_path]
        document = documents[spec.id]
        if spec.relative_path == "spirits.json" and row.key.endswith("_name"):
            path = ("spirits", row.key[: -len("_name")])
            leaf = row.key[: -len("_name")]
            target_kind = "display-name"
        else:
            number = _l_number(row.key)
            names = l_maps.get(row.relative_path, ())
            stitch_name = names[number] if number is not None and number < len(names) else None
            path = _resolve_row(document, row, spec, stitch_name, catalog_rows=leaf_rows)
            leaf = resolve_pointer(document, canonical_pointer(path))
            target_kind = "string"
        pointer = canonical_pointer(path)
        if not isinstance(leaf, str) or leaf != row.original:
            raise ImportValidationError(
                f"original mismatch at {pointer}: source={leaf!r}, row={row.original!r}"
            )
        # Resolution above already validated the pointer's value.  Keep
        # ordering best-effort if an unusual adapter cannot provide a
        # traversal ordinal; callers retain their input-relative order.
        source_ordinal = _source_pointer_ordinal_or_none(document, pointer)
        item = _ResolvedRow(row, spec.id, pointer, target_kind, source_ordinal)
        _RESOLVED_ITEM_CACHE[(source_key, row)] = item
        resolved.append(item)
    result = (relative_specs, documents, tuple(resolved))
    _RESOLUTION_CACHE = (cache_key, source_key, result)
    return result


def _classify_targets(
    resolved: tuple[_ResolvedRow, ...],
) -> tuple[int, tuple[TranslationRow, ...]]:
    targets: dict[tuple[str, str, str], TranslationRow] = {}
    shadowed: list[TranslationRow] = []
    for item in resolved:
        target = (item.document_id, item.pointer, item.target_kind)
        previous = targets.get(target)
        if previous is None:
            targets[target] = item.row
            continue
        previous_is_l = _l_number(previous.key) is not None
        current_is_l = _l_number(item.row.key) is not None
        if previous_is_l == current_is_l:
            raise ImportValidationError(
                f"duplicate target {item.document_id}{item.pointer}: "
                f"{previous.relative_path}::{previous.key} and "
                f"{item.row.relative_path}::{item.row.key}"
            )
        if previous_is_l:
            shadowed.append(previous)
            targets[target] = item.row
        else:
            shadowed.append(item.row)
    return len(targets), tuple(
        sorted(shadowed, key=lambda row: row.exact_identity)
    )
