"""Boundary-aware classification of conditional body render windows.

This module is deliberately source-only.  It re-proves each inventory identity
against the authoritative joined story, classifies the visible structure, and
creates review-only candidates for every addressable dynamic body window.  Predicate
objects are retained as hashes in machine evidence and are never copied to a
translator-facing field.
"""

from __future__ import annotations

from packages.packager.source_order import _visible_expression

from dataclasses import dataclass, replace
from typing import Any, Mapping, Sequence

from packages.packager.primitives import _canonical_sha256 as _sha, child_pointer as _child
from .body_boundary_templates import (
    BodySlot,
    BodyTemplateCandidate,
    BodyWindowIdentity,
    canonical_identity_record,
    has_body_visible_output,
    is_body_sentence_boundary,
    reproof_body_window,
)
from packages.packager.ast_schema import (
    BARRIER_KEYS,
    is_condition_node as _condition_node,
    is_nullable_node as _nullable,
    is_read_only_expr as _read_only_expression,
    is_render_node as _render_node,
    slot_token_name as body_visible_slot_name,
)
from packages.packager.primitives import ImportValidationError, _pointer_tokens, resolve_pointer
from packages.packager.structured_templates import disambiguate_condition_token_names
from packages.packager.structured_templates import _representative, canonical_structure_fingerprint


_CONDITIONAL_KIND = "conditional-render-window"
_SOURCE_ONLY = "source-only-draft:condition-literals"
_CONDITION_RENDER = "needs-probe:condition+render"
_DESC_LITERAL = "needs-probe:descendant-literal-branch"
_DESC_RENDER = "needs-probe:descendant-render-alternative"
_BARRIER = "permanent-barrier:non-read-only-condition"
_RENDER_ONLY = "source-only-draft:render-only"
_SINGLE_DYNAMIC = "source-only-draft:single-dynamic-wrapper"
_OPAQUE_CONDITION = "source-only-draft:opaque-condition"
_OPAQUE_DYNAMIC = "source-only-draft:opaque-dynamic"
_STATIC_CONTROL = "no-template-needed:source-control-fixed"
_GUARDED_FALSE = "source-only-draft:guarded-false-fallthrough"
_CATEGORIES = (_SOURCE_ONLY, _CONDITION_RENDER, _DESC_LITERAL, _DESC_RENDER,
               _BARRIER, _RENDER_ONLY, _SINGLE_DYNAMIC, _OPAQUE_CONDITION,
               _OPAQUE_DYNAMIC, _STATIC_CONTROL, _GUARDED_FALSE)
_BODY_WINDOW_KINDS = frozenset((
    "building-block-source-review-window",
    _CONDITIONAL_KIND, "render-window", "render-fragment", "render-window-barrier",
))
_HEX64 = set("0123456789abcdef")
_SPECIAL_PATH = {"then", "otherwise", "tag", "cycle", "random", "sequence"}
# Any mapping other than the small set of source render nodes/condition nodes
# is executable or opaque source.  Keep the names in the evidence so callers
# can explain why a window was rejected, but classify every such node as a
# barrier instead of silently dropping it from the visible walk.
_CONTROL_BARRIER_KEYS = BARRIER_KEYS | {"buildingBlock", "control"}


def canonical_body_owner(route: str) -> str:
    """Canonicalize the deliberately narrow body route aliases."""
    aliases = {"s1": "s1", "s1-reference": "s1", "s2": "s2", "s2-reference": "s2"}
    try:
        return aliases[route]
    except (KeyError, TypeError) as exc:
        raise ImportValidationError(f"unsupported body owner route: {route!r}") from exc


@dataclass(frozen=True)
class ConditionalWindowClassification:
    identity: BodyWindowIdentity
    category: str
    owner: str
    source_expression: str
    control_evidence: Mapping[str, object]
    candidate: BodyTemplateCandidate | None = None


@dataclass(frozen=True)
class ConditionalBodyCoverage:
    classifications: tuple[ConditionalWindowClassification, ...]
    candidates: tuple[BodyTemplateCandidate, ...]
    coverage: Mapping[str, int]
    owner_counts: Mapping[str, Mapping[str, int]]
    probe_inventory: tuple[ConditionalWindowClassification, ...]
    barrier_inventory: tuple[ConditionalWindowClassification, ...]

    @property
    def category_counts(self) -> Mapping[str, int]:
        return self.coverage

    @property
    def omitted_counts(self) -> Mapping[str, int]:
        return {key: value for key, value in self.coverage.items() if key != _SOURCE_ONLY}


# A descriptive alias is useful to callers that use the static body wrapper's
# naming convention.
ConditionalBodyDiscovery = ConditionalBodyCoverage


def _routes_by_document(routes: object) -> dict[str, str]:
    if routes is None:
        return {"s1": "s1", "s2": "s2"}
    entries: list[tuple[object, object]] = []
    if isinstance(routes, Mapping):
        entries.extend(routes.items())
    elif isinstance(routes, Sequence) and not isinstance(routes, (str, bytes, bytearray)):
        for route in routes:
            if isinstance(route, Mapping):
                entries.append((route.get("name"), route.get("document_id")))
            else:
                entries.append((getattr(route, "name", None), getattr(route, "document_id", None)))
    else:
        raise ImportValidationError("body routes must be a mapping or sequence")
    result: dict[str, str] = {}
    for route, document in entries:
        if not isinstance(route, str) or not isinstance(document, str):
            raise ImportValidationError("body route is invalid")
        owner = canonical_body_owner(route)
        if document not in {"s1", "s2"}:
            raise ImportValidationError(f"unsupported body document route: {document}")
        if document != owner:
            raise ImportValidationError(f"body route owner mismatch: {route} -> {document}")
        prior = result.get(document)
        if prior is not None and prior != owner:
            raise ImportValidationError(f"conflicting body owners for {document}")
        result[document] = owner
    return result


def _identity_from_record(record: Mapping[str, object]) -> BodyWindowIdentity:
    raw = record.get("identity", record)
    if not isinstance(raw, Mapping):
        raise ImportValidationError("conditional record identity is invalid")
    try:
        document_id = raw["document_id"]
        pointer = raw["source_pointer"]
        window = raw["window"]
        execution_path = raw["execution_path"]
        if isinstance(window, list):
            window = tuple(window)
        identity = BodyWindowIdentity(document_id, pointer, window, execution_path)
        for field, expected in canonical_identity_record(identity).items():
            if field not in record:
                continue
            actual = record[field]
            if field == "window" and isinstance(actual, tuple):
                actual = list(actual)
            if actual != expected:
                raise ImportValidationError(f"conditional record top-level {field} drift")
        return identity
    except (KeyError, TypeError, ValueError) as exc:
        raise ImportValidationError("conditional record identity is invalid") from exc


_SOURCE_ONLY_FLAGS = {
    "evidence_scope": "source-only",
    "runtime_probe_evidence_bound": False,
    "runtime_publication_claim": False,
    "emitted": False,
    "runtime_runnable": False,
    "source_only": True,
    "publication": "review-only",
    "runtime_probe_status": "not-probed",
}


def _strict_record(
    record: Mapping[str, object],
    identity: BodyWindowIdentity,
    document: object,
    source_tree_sha256: str,
) -> Mapping[str, object]:
    """Build the strict proof overlay from authoritative source and inventory metadata.

    The body-render inventory intentionally carries descriptive fields only.  This
    adapter binds the complete source-only proof contract without requiring callers
    to manufacture it, while rejecting any supplied value that drifts from the
    authoritative slice or fixed publication flags.
    """
    try:
        content = resolve_pointer(document, identity.source_pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError) as exc:
        raise ImportValidationError(f"source pointer is stale: {identity.source_pointer}") from exc
    if not isinstance(content, list):
        raise ImportValidationError("source pointer must resolve to a list")
    start, end = identity.window
    if start < 0 or end > len(content):
        raise ImportValidationError("source window is stale")
    source_window = list(content[start:end])
    window_sha = _sha(source_window)
    structure_fp = canonical_structure_fingerprint(source_window)
    strict_input = record.get("strict_record")
    if strict_input is not None and not isinstance(strict_input, Mapping):
        raise ImportValidationError("conditional record strict_record is invalid")
    strict_input = strict_input if isinstance(strict_input, Mapping) else record

    supplied_identity = strict_input.get("identity", record.get("identity"))
    if supplied_identity is not None:
        if not isinstance(supplied_identity, Mapping):
            raise ImportValidationError("strict_record identity is invalid")
        stripped = {key: value for key, value in supplied_identity.items() if key != "boundary_kind"}
        if stripped != canonical_identity_record(identity):
            raise ImportValidationError("strict_record identity mismatch")
    checks = {
        "window_canonical_sha256": window_sha,
        "window_structure_fingerprint": structure_fp,
        "source_tree_sha256": source_tree_sha256,
        **_SOURCE_ONLY_FLAGS,
    }
    for field, expected in checks.items():
        supplied_values: list[object] = []
        if field in strict_input:
            supplied_values.append(strict_input[field])
        if strict_input is not record and field in record:
            supplied_values.append(record[field])
        for actual in supplied_values:
            if type(actual) is not type(expected) or actual != expected:
                raise ImportValidationError(f"strict_record {field} drift")
    return {"identity": canonical_identity_record(identity), **checks}


def _validate_execution_ancestors(identity: BodyWindowIdentity, document: object) -> None:
    tokens = _pointer_tokens(identity.source_pointer)
    special: list[str] = []
    current = document
    prefix = ""
    for index, token in enumerate(tokens):
        if isinstance(current, list):
            try:
                current = current[int(token)]
            except (ValueError, IndexError, TypeError) as exc:
                raise ValueError("execution path source pointer is stale") from exc
            if special and special[-1] in {"tag", "cycle", "random", "sequence"}:
                special.append(token)
            prefix = _child(prefix, token)
            continue
        if not isinstance(current, Mapping) or token not in current:
            raise ValueError("execution path source pointer is stale")
        current = current[token]
        if token in _SPECIAL_PATH:
            parent = resolve_pointer(document, prefix)
            if token in {"then", "otherwise"}:
                if _condition_node(parent):
                    special.append(token)
            elif _render_node(parent) == token:
                special.append(token)
        prefix = _child(prefix, token)
    expected = identity.execution_path.split("/")[1:]
    if special != expected:
        raise ValueError("execution path does not match source pointer ancestors")


def _walk_conditions(value: object, pointer: str, result: list[tuple[str, Mapping[str, object]]], index_offset: int = 0) -> None:
    if isinstance(value, list):
        for index, item in enumerate(value):
            _walk_conditions(item, _child(pointer, index + index_offset), result)
        return
    if not isinstance(value, Mapping):
        return
    if _condition_node(value):
        result.append((pointer, value))
        _walk_conditions(value.get("then"), _child(pointer, "then"), result)
        if "otherwise" in value:
            _walk_conditions(value.get("otherwise"), _child(pointer, "otherwise"), result)
        return
    dynamic = _render_node(value)
    if dynamic is not None:
        for index, item in enumerate(value[dynamic]):
            _walk_conditions(item, _child(_child(pointer, dynamic), index), result)


def _walk_render_nodes(value: object, result: list[str]) -> None:
    if isinstance(value, list):
        for item in value:
            _walk_render_nodes(item, result)
    elif isinstance(value, Mapping):
        dynamic = _render_node(value)
        if dynamic is not None:
            result.append(dynamic)
            for item in value[dynamic]:
                _walk_render_nodes(item, result)
        elif _condition_node(value):
            _walk_render_nodes(value.get("then"), result)
            _walk_render_nodes(value.get("otherwise", ""), result)


def _walk_control_barriers(value: object, result: list[str]) -> None:
    """Find effectful controls inside the visible body AST.

    Condition predicates are opaque expressions and are intentionally skipped;
    controls in either visible branch still make the enclosing window unsafe
    for runtime publication. They remain machine-only evidence while a direct
    dynamic node can own one opaque source-review slot.
    """
    if isinstance(value, list):
        for item in value:
            _walk_control_barriers(item, result)
        return
    if not isinstance(value, Mapping):
        return
    if _condition_node(value):
        _walk_control_barriers(value.get("then"), result)
        _walk_control_barriers(value.get("otherwise", ""), result)
        return
    dynamic = _render_node(value)
    if dynamic is not None:
        _walk_control_barriers(value[dynamic], result)
        return
    keys = set(value)
    barriers = keys & _CONTROL_BARRIER_KEYS
    # Reaching this point means the mapping was neither a valid condition nor a
    # valid render wrapper.  Even a mapping containing a familiar field such as
    # ``then`` is malformed in this position and must fail closed.
    result.extend(sorted(barriers or {"unknown"}))


def _predicate_evidence(conditions: Sequence[Mapping[str, object]], blocks: Mapping[str, object]) -> tuple[bool, tuple[str, ...]]:
    fingerprints: list[str] = []
    readable = True
    for condition in conditions:
        predicate = condition.get("condition")
        fingerprints.append(_sha(predicate))
        readable = readable and _read_only_expression(predicate, blocks, set())
    return readable, tuple(fingerprints)


def _reproof_validator(identity: BodyWindowIdentity, document: object, source_window: object) -> bool:
    if not isinstance(document, Mapping):
        raise ValueError("authoritative document is not an object")
    _validate_execution_ancestors(identity, document)
    # Predicate semantics are never evaluated during source proof.  Their
    # machine-only fingerprints are computed later for classification evidence.
    return True


def _classify_source(source_window: object, document: Mapping[str, object], identity: BodyWindowIdentity, *, allow_static_review: bool = False) -> tuple[str, list[tuple[str, Mapping[str, object]]], tuple[str, ...], bool, tuple[str, ...]]:
    conditions: list[tuple[str, Mapping[str, object]]] = []
    _walk_conditions(source_window, identity.source_pointer, conditions, identity.window[0])
    renders: list[str] = []
    _walk_render_nodes(source_window, renders)
    controls: list[str] = []
    _walk_control_barriers(source_window, controls)
    blocks = document.get("buildingBlocks", {})
    if not isinstance(blocks, Mapping):
        blocks = {}
    readable, predicate_hashes = _predicate_evidence([node for _, node in conditions], blocks)
    control_nodes = tuple(sorted(set(controls)))
    if control_nodes:
        from .body_render_inventory import body_window_may_exit
        if body_window_may_exit(source_window, blocks):
            # Old inventory inputs must also fail closed: visible branch text
            # does not prove the parent fixed continuation executes.
            return _BARRIER, conditions, tuple(renders), readable, control_nodes
        direct_dynamic = any(
            _condition_node(item) or _render_node(item) is not None
            for item in source_window
        )
        direct_control = any(
            not isinstance(item, str) and not _condition_node(item)
            and _render_node(item) is None for item in source_window
        )
        # BuildingBlock-containing windows are owned by the independent BB
        # producer. A forged window swallowing a direct control is still a
        # barrier; only descendants behind a direct dynamic slot are opaque.
        category = (_OPAQUE_DYNAMIC if direct_dynamic and not direct_control
                    and "buildingBlock" not in control_nodes else _BARRIER)
        return category, conditions, tuple(renders), readable, control_nodes
    if (allow_static_review and not conditions and not renders
            and isinstance(source_window, list)
            and all(isinstance(item, str) for item in source_window)):
        # A freshly proved control projection may leave only fixed prose or
        # formatting. Preserve the exact identity/proof explicitly; there is
        # no dynamic slot and no template candidate to invent.
        return _STATIC_CONTROL, conditions, (), readable, control_nodes
    if conditions and not readable:
        # Source-only review captures the exact predicate-bearing AST node as
        # one opaque slot. It neither calls the predicate nor claims that the
        # branch is runtime-safe. A missing runtime proof must not erase the
        # complete sentence from translator review.
        return _OPAQUE_CONDITION, conditions, tuple(renders), readable, control_nodes
    if conditions and renders:
        return _CONDITION_RENDER, conditions, tuple(renders), readable, control_nodes
    if conditions:
        return _SOURCE_ONLY, conditions, tuple(renders), readable, control_nodes
    if identity.execution_path != "root" and renders:
        direct_count = sum(_render_node(item) is not None for item in source_window)
        category = (_SINGLE_DYNAMIC if direct_count == 1 and not _has_fixed_body_text(source_window)
                    else _DESC_RENDER)
        return category, conditions, tuple(renders), readable, control_nodes
    if identity.execution_path != "root" and not renders:
        return _DESC_LITERAL, conditions, tuple(renders), readable, control_nodes
    if renders:
        direct_count = sum(_render_node(item) is not None for item in source_window)
        category = (_SINGLE_DYNAMIC if direct_count == 1 and not _has_fixed_body_text(source_window)
                    else _RENDER_ONLY)
        return category, conditions, tuple(renders), readable, control_nodes
    raise ImportValidationError(
        f"unsupported conditional window shape: {identity.document_id}{identity.source_pointer} {identity.window} {identity.execution_path}"
    )


def _has_fixed_body_text(source_window: Sequence[object]) -> bool:
    """Whether a non-source-only window has owned fixed prose/markup.

    Empty/whitespace-only wrappers are intentionally not materialized: they do
    not give a translator a fixed body to own.  Paragraph markers such as
    ``<br><br>`` are non-whitespace fixed source and therefore stay with the
    dynamic slot in the same candidate.
    """
    return any(
        isinstance(item, str)
        and (bool(item.strip()) or is_body_sentence_boundary(item))
        for item in source_window
    )


def _slot_payload(source_window: object, base_pointer: str, start: int) -> tuple[str, tuple[BodySlot, ...]]:
    """Replace only direct dynamic AST nodes with slots.

    A direct condition/render wrapper is one translator slot.  Its alternatives
    remain in ``BodySlot.source_expression``; they are never flattened into the
    parent candidate.  Nested condition branches are separate inventory windows
    and therefore retain their own source identity.
    """
    if not isinstance(source_window, list):
        return _visible_expression(source_window), ()

    direct: list[tuple[str, object, str | None]] = []
    for index, item in enumerate(source_window, start):
        pointer = _child(base_pointer, index)
        condition = _condition_node(item)
        dynamic = _render_node(item)
        if condition:
            direct.append((pointer, item, "condition"))
        elif dynamic is not None:
            direct.append((pointer, item, dynamic))

    condition_payloads: list[tuple[str, Mapping[str, object], str, str]] = []
    for pointer, item, kind in direct:
        if kind != "condition":
            continue
        assert isinstance(item, Mapping)
        then = _visible_expression(item.get("then", ""))
        otherwise = _visible_expression(item.get("otherwise", ""))
        condition_payloads.append((pointer, item, then, otherwise))
    condition_names = disambiguate_condition_token_names(
        tuple((then, otherwise) for _, _, then, otherwise in condition_payloads)
    )
    condition_name_by_pointer = {
        pointer: name
        for (pointer, _, _, _), name in zip(condition_payloads, condition_names)
    }

    slots: list[BodySlot] = []
    parts: list[str] = []
    direct_by_pointer = {pointer: (item, kind) for pointer, item, kind in direct}
    for index, item in enumerate(source_window, start):
        if isinstance(item, str):
            parts.append(item)
            continue
        pointer = _child(base_pointer, index)
        direct_item = direct_by_pointer.get(pointer)
        if direct_item is None:
            # This is either an opaque value already rejected by the barrier
            # classifier or an impossible non-visible value.  Do not invent a
            # slot and do not copy control text to translators.
            parts.append(_visible_expression(item))
            continue
        value, kind = direct_item
        number = len(slots) + 1
        if kind == "condition":
            assert isinstance(value, Mapping)
            then = _visible_expression(value.get("then", ""))
            otherwise = _visible_expression(value.get("otherwise", ""))
            name = condition_name_by_pointer[pointer]
            expression = "{" + then + "|" + otherwise + "}"
            behavior = "condition"
        else:
            name = body_visible_slot_name(_representative(value))
            expression = _visible_expression(value)
            behavior = kind
        token = f"⟦{name}:{number:02d}⟧"
        slots.append(BodySlot(number, token, pointer, behavior, _nullable(value), expression))
        parts.append(token)
    return "".join(parts), tuple(slots)


def _candidate(identity: BodyWindowIdentity, owner: str, category: str, source_window: list[object], source_tree_sha256: str, child_identities: tuple[BodyWindowIdentity, ...], render_window: list[object] | None = None, source_guards: tuple[Mapping[str, object], ...] = ()) -> BodyTemplateCandidate | None:
    rendered = source_window if render_window is None else render_window
    original, slots = _slot_payload(rendered, identity.source_pointer, identity.window[0])
    guarded_pointers = {str(guard["source_pointer"]) for guard in source_guards}
    guarded_slots = []
    for slot in slots:
        if slot.absolute_pointer in guarded_pointers:
            token = f"⟦SourceGuard:{slot.number:02d}⟧"
            original = original.replace(slot.token, token)
            slot = replace(slot, token=token, behavior="source-guard:otherwise",
                           nullable=True, source_expression="")
        guarded_slots.append(slot)
    slots = tuple(guarded_slots)
    # A nested branch may be inventoried solely to prove that its parent does
    # not swallow the branch boundary.  Literal-only branches have no dynamic
    # slot of their own and therefore cannot satisfy BodyTemplateCandidate's
    # non-empty-slots contract.  Keep the classification as evidence, but do
    # not materialize an empty candidate. A single direct render wrapper can
    # contain a complete sentence (or nested sentence templates); retain that
    # schema as its own review parent rather than silently dropping it.
    if not slots:
        return None
    start, end = identity.window
    key_path = identity.source_pointer.strip("/").replace("/", ".") or "root"
    # Conditional source-only windows use the same translator-facing root
    # namespace as the other body review candidates.  The boundary kind and
    # category remain available in the graph/report; the key suffix must be
    # ``.__body_template__`` so the common review-row, registry, userscript,
    # and ordering paths treat this as one review-only root.  Use the stable
    # hyphenated execution spelling shared by the body-root decoder rather than
    # embedding dots which would make nested ``then/otherwise`` paths
    # ambiguous.
    path = identity.execution_path.replace("/", "-")
    key = f"{owner}.{key_path}.{start}-{end}.{path}.__body_template__"
    source_expression = _visible_expression(rendered)
    if source_guards:
        guard_indices = {guard["source_index"] for guard in source_guards}
        source_expression = _visible_expression([
            "" if identity.window[0] + index in guard_indices else value
            for index, value in enumerate(rendered)
        ])
    structure = canonical_structure_fingerprint(source_window)
    return BodyTemplateCandidate(
        identity=identity,
        boundary_kind=_CONDITIONAL_KIND,
        category=category,
        owner=owner,
        relative_path=f"Sorcery{owner[-1]}/body.json",
        key=key,
        original=original,
        source_expression=source_expression,
        source_fingerprint=structure,
        window_sha256=_sha(source_window),
        source_tree_sha256=source_tree_sha256,
        slots=slots,
        child_identities=child_identities,
        source_guards=source_guards,
    )


def _direct_child_keys(identity: BodyWindowIdentity, source_window: object) -> tuple[tuple[str, str, str], ...]:
    """Return direct branch/alternative identities in source traversal order.

    A condition is an owning skeleton boundary: its own branches belong to a
    child candidate, while nested conditions below that boundary are discovered
    when the child is visited. A list-valued render alternative is an owning
    execution boundary too; its complete candidate links to the direct render
    slot without flattening the chosen alternative into its parent.
    """
    if not isinstance(source_window, list):
        return ()
    result: list[tuple[str, str, str]] = []
    seen: set[tuple[str, str, str]] = set()
    base = identity.source_pointer
    start = identity.window[0]

    def visit(value: object, pointer: str, execution_path: str, index_offset: int = 0) -> None:
        if isinstance(value, list):
            for index, item in enumerate(value):
                visit(item, _child(pointer, index + index_offset), execution_path)
            return
        if not isinstance(value, Mapping):
            return
        if _condition_node(value):
            # Stop at the first condition boundary.  Its branch windows are
            # owned by the child candidate and will recurse independently.
            for branch in ("then", "otherwise"):
                if not isinstance(value.get(branch), list):
                    continue
                key = (
                    identity.document_id,
                    _child(pointer, branch),
                    f"{execution_path}/{branch}",
                )
                if key not in seen:
                    seen.add(key)
                    result.append(key)
            return
        dynamic = _render_node(value)
        if dynamic is not None:
            for index, item in enumerate(value[dynamic]):
                child_pointer = _child(_child(pointer, dynamic), index)
                child_path = f"{execution_path}/{dynamic}/{index}"
                if isinstance(item, list):
                    key = (identity.document_id, child_pointer, child_path)
                    if key not in seen:
                        seen.add(key)
                        result.append(key)
                    continue
                visit(
                    item,
                    child_pointer,
                    child_path,
                )

    visit(source_window, base, identity.execution_path, start)
    return tuple(result)


def _branch_contains_condition(document: object, branch_pointer: str) -> bool:
    """Return whether a branch needs its own inventory proof.

    Literal-only branches are intentionally allowed to have no child row: they
    have no dynamic identity to translate.  A branch containing a nested
    condition must have a separately re-proved branch window, otherwise the
    parent candidate would swallow an unproven condition.
    """
    try:
        branch = resolve_pointer(document, branch_pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError) as exc:
        raise ImportValidationError(f"conditional child pointer is stale: {branch_pointer}") from exc
    found: list[tuple[str, Mapping[str, object]]] = []
    _walk_conditions(branch, branch_pointer, found)
    return any(has_body_visible_output(node) for _, node in found)


def _window_covers_complete_source(
    identity: BodyWindowIdentity,
    source_window: list[object],
    classifications_by_key: Mapping[tuple[str, str, str], Sequence[BodyWindowIdentity]],
    *, source_review_supersets: Sequence[tuple[int, int]] = (),
) -> bool:
    """Return whether a nested branch has contiguous proof for its full list.

    A nested condition can only be considered proved when its owning branch is
    covered from index zero through the final source item.  A row covering a
    short prefix must not allow the parent to absorb the unproved suffix.
    Multiple adjacent rows are accepted because the inventory may split a
    branch around independent dynamic windows.
    """
    key = (identity.document_id, identity.source_pointer, identity.execution_path)
    windows = sorted(
        (candidate.window for candidate in classifications_by_key.get(key, ())),
        key=lambda window: (window[0], window[1]),
    )
    # A fresh original-slice control projection can cover an older runtime
    # prefix/suffix without erasing its candidate. Only explicitly re-proved
    # source-review supersets may replace contained intervals for coverage;
    # crossing overlaps, gaps and ordinary forged windows still fail closed.
    windows = [window for window in windows if not any(
        whole != window and whole[0] <= window[0] and window[1] <= whole[1]
        for whole in source_review_supersets
    )]
    cursor = 0
    for start, end in windows:
        if start < cursor or end > len(source_window) or end <= start:
            return False

        # The inventory keeps a complete run of leading paragraph markers in
        # the first render window of a branch.  Count that fixed prefix as
        # covered, while still requiring every non-marker source item to be
        # covered contiguously.  A later window may begin after the run when
        # the inventory split the fixed prefix away from its render window.
        # Direct controls/state-only predicates are independent boundaries,
        # not unproved prose. They may separate branch windows but must never
        # occur inside a review candidate's direct slot vector.
        while cursor < len(source_window) and not (
            isinstance(source_window[cursor], str)
            or _render_node(source_window[cursor]) is not None
            or (_condition_node(source_window[cursor])
                and has_body_visible_output(source_window[cursor]))
        ):
            cursor += 1
        marker_start = cursor
        while cursor < len(source_window) and is_body_sentence_boundary(source_window[cursor]):
            cursor += 1
        marker_end = cursor
        if start == marker_start:
            # Do not let adjacent rows split a consecutive marker run, or let
            # a marker-only row stand in for branch source text.
            if end <= marker_end:
                return False
            content_start = marker_end
        elif start == marker_end:
            content_start = start
        else:
            return False
        # Internal paragraph literals do not interrupt source coverage.
        cursor = end
    while cursor < len(source_window) and (
        is_body_sentence_boundary(source_window[cursor])
        or not (isinstance(source_window[cursor], str)
                or _render_node(source_window[cursor]) is not None
                or (_condition_node(source_window[cursor])
                    and has_body_visible_output(source_window[cursor])))
    ):
        cursor += 1
    return bool(windows) and cursor == len(source_window)


def _is_nested_condition_branch(identity: BodyWindowIdentity, document: object) -> bool:
    """Whether an explicit literal row is a branch of a nested condition.

    Literal branches at the first conditional level remain probe inventory
    rows.  Once a condition is itself nested below another branch, an explicit
    ``then``/``otherwise`` row is a materializable child boundary and must be
    represented as a candidate so its identity is not swallowed by the parent.
    """
    if identity.execution_path.count("/") < 2:
        return False
    pointer = identity.source_pointer
    if "/" not in pointer:
        return False
    parent_pointer, branch = pointer.rsplit("/", 1)
    if branch not in {"then", "otherwise"}:
        return False
    try:
        parent = resolve_pointer(document, parent_pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return False
    return _condition_node(parent)


def discover_conditional_body_coverage(
    body_records: Sequence[Mapping[str, object]],
    joined_documents: Mapping[str, object],
    source_tree_sha256: str,
    routes: object = None,
    *, source_review_records: Sequence[Mapping[str, object]] | None = None,
) -> ConditionalBodyCoverage:
    """Classify all current dynamic body identities, not a frozen subset."""
    if not isinstance(joined_documents, Mapping):
        raise ImportValidationError("joined documents must be a mapping")
    if not isinstance(source_tree_sha256, str) or len(source_tree_sha256) != 64 or any(ch not in _HEX64 for ch in source_tree_sha256):
        raise ImportValidationError("source_tree_sha256 must be a lowercase SHA-256 hex digest")
    if not isinstance(body_records, Sequence) or isinstance(body_records, (str, bytes, bytearray)):
        raise ImportValidationError("body records must be a sequence")
    owners = _routes_by_document(routes)
    # The default inventory remains runtime/barrier evidence. Source-only
    # control-continuation parents are independently discovered, never added
    # to runtime admission. BB-bearing records stay with the BB adapter below.
    from .body_render_inventory import build_building_block_source_review_records
    source_reviews = source_review_records if source_review_records is not None else [
        record
        for document_id, document in joined_documents.items()
        if document_id in owners and isinstance(document, Mapping)
        and isinstance(document.get("stitches"), Mapping)
        for record in build_building_block_source_review_records(document_id, document)
    ]
    generated_reviews = [
        record for record in source_reviews
        if isinstance(record.get("provenance"), Mapping)
        and (record["provenance"].get("source_review_controls")
             or record["provenance"].get("source_review_guards"))
        and not any(record["identity"].get(key) for key in (
            "building_blocks", "nested_building_blocks"))
    ]
    supplied_review_ids = {
        _identity_from_record(record) for record in body_records
        if record.get("boundary_kind") == "building-block-source-review-window"
    }
    body_records = [*body_records, *(record for record in generated_reviews
                                   if _identity_from_record(record) not in supplied_review_ids)]
    identities: list[BodyWindowIdentity] = []
    records_by_identity: dict[BodyWindowIdentity, Mapping[str, object]] = {}
    for record in body_records:
        if not isinstance(record, Mapping):
            continue
        nested_identity = record.get("identity")
        boundary_kind = record.get("boundary_kind")
        if boundary_kind is None and isinstance(nested_identity, Mapping):
            boundary_kind = nested_identity.get("boundary_kind")
        if boundary_kind in _BODY_WINDOW_KINDS and isinstance(nested_identity, Mapping) and nested_identity.get("boundary_kind") not in (None, boundary_kind):
            raise ImportValidationError("conditional record identity boundary_kind drift")
        if boundary_kind not in _BODY_WINDOW_KINDS:
            continue
        if isinstance(nested_identity, Mapping) and (
            "building_blocks" in nested_identity or "nested_building_blocks" in nested_identity
        ):
            # Exact BB invocation/closure identities belong to the BB adapter,
            # regardless of the containing window's condition/render kind.
            continue
        identity = _identity_from_record(record)
        if boundary_kind != _CONDITIONAL_KIND:
            document = joined_documents.get(identity.document_id)
            try:
                content = resolve_pointer(document, identity.source_pointer)
            except (ImportValidationError, KeyError, IndexError, TypeError, ValueError) as exc:
                raise ImportValidationError(f"source pointer is stale: {identity.source_pointer}") from exc
            start, end = identity.window
            if not isinstance(content, list) or end > len(content):
                raise ImportValidationError("source window is stale")
            # Literal-only runs remain ordinary translations. BB-containing
            # windows belong to the opaque BB producer, whose independent
            # closure proof must not be bypassed by this non-BB adapter.
            source_window = content[start:end]
            if (not any(_condition_node(item) or _render_node(item) is not None
                        for item in source_window)
                    and identity.execution_path == "root"
                    and boundary_kind != "building-block-source-review-window"):
                continue
            controls: list[str] = []
            _walk_control_barriers(source_window, controls)
            if "buildingBlock" in controls:
                continue
        if identity in records_by_identity:
            raise ImportValidationError("duplicate conditional body identity")
        if identity.document_id not in owners or identity.document_id not in joined_documents:
            raise ImportValidationError(f"missing body owner/document: {identity.document_id}")
        records_by_identity[identity] = record
        identities.append(identity)
    identities.sort(key=lambda item: (item.document_id, item.source_pointer, item.window[0], item.window[1], item.execution_path))
    classifications: list[ConditionalWindowClassification] = []
    source_windows: dict[BodyWindowIdentity, list[object]] = {}
    render_windows: dict[BodyWindowIdentity, list[object]] = {}
    for identity in identities:
        record = records_by_identity[identity]
        document = joined_documents[identity.document_id]
        strict = _strict_record(record, identity, document, source_tree_sha256)
        provenance = record.get("provenance")
        declared_guards = provenance.get("source_review_guards", []) if isinstance(provenance, Mapping) else []
        def validator(current_identity, current_document, current_window):
            if not declared_guards:
                return _reproof_validator(current_identity, current_document, current_window)
            if (record.get("boundary_kind") != "building-block-source-review-window"
                    or not isinstance(declared_guards, list) or len(declared_guards) != 1
                    or not isinstance(declared_guards[0], Mapping)):
                raise ValueError("source-review guard proof has unsupported shape")
            from .source_review_control import classify_source_review_guard, classify_source_review_control
            guard = declared_guards[0]
            index = guard.get("source_index")
            start, end = current_identity.window
            if not isinstance(index, int) or isinstance(index, bool) or not start <= index < end:
                raise ValueError("source-review guard index is outside original window")
            blocks = current_document.get("buildingBlocks", {})
            blocks = blocks if isinstance(blocks, Mapping) else {}
            fresh = classify_source_review_guard(
                current_window[index - start], blocks,
                source_pointer=_child(current_identity.source_pointer, index),
                source_index=index, base_execution_path=str(guard.get("base_execution_path", "")),
            )
            if fresh != guard or fresh is None or fresh["execution_path"] != current_identity.execution_path:
                raise ValueError("source-review guard proof or execution drift")
            # A guard is not permission to swallow an unrelated executable
            # node or a second conditional. This first source contract covers
            # fixed caller prose plus already-proved zero-output controls.
            for offset, value in enumerate(current_window):
                absolute_index = start + offset
                if absolute_index == index:
                    continue
                if isinstance(value, str):
                    if is_body_sentence_boundary(value):
                        raise ValueError("source-review guard crosses a source paragraph boundary")
                    continue
                if not classify_source_review_control(value, blocks,
                        source_pointer=_child(current_identity.source_pointer, absolute_index))["transparent"]:
                    raise ValueError("source-review guard contains unknown control or another dynamic node")
            left = current_window[:index - start]
            right = current_window[index - start + 1:]
            if not (any(isinstance(value, str) and value.strip() for value in left)
                    and any(isinstance(value, str) and value.strip() for value in right)):
                raise ValueError("source-review guard has no complete caller context")
            base_identity = BodyWindowIdentity(current_identity.document_id,
                current_identity.source_pointer, current_identity.window, str(fresh["base_execution_path"]))
            _validate_execution_ancestors(base_identity, current_document)
            return True
        try:
            proof = reproof_body_window(identity, joined_documents, strict, validator)
        except (ValueError, TypeError, KeyError, IndexError) as exc:
            raise ImportValidationError(str(exc)) from exc
        if not isinstance(document, Mapping):
            raise ImportValidationError("authoritative document is not a mapping")
        source_window = proof["source_window"]
        if isinstance(source_window, tuple):
            source_window = list(source_window)
        if not isinstance(source_window, list):
            raise ImportValidationError("source window is not a list")
        source_windows[identity] = source_window
        render_window = source_window
        control_proofs: list[dict[str, object]] = []
        if record.get("boundary_kind") == "building-block-source-review-window":
            from .source_review_control import project_source_review_window
            blocks = document.get("buildingBlocks", {})
            blocks = blocks if isinstance(blocks, Mapping) else {}
            _, control_proofs = project_source_review_window(
                source_window, blocks, source_pointer=identity.source_pointer,
                start=identity.window[0],
            )
            provenance = record.get("provenance")
            declared = provenance.get("source_review_controls", [] if declared_guards else None) if isinstance(provenance, Mapping) else None
            if declared != control_proofs:
                raise ImportValidationError("source-review control proof drift")
            omitted = {proof["source_index"] for proof in control_proofs}
            # Empty placeholders preserve absolute source indexes. The
            # original full slice remains the SHA/fingerprint owner.
            render_window = ["" if identity.window[0] + index in omitted else value
                             for index, value in enumerate(source_window)]
            for guard in declared_guards:
                offset = guard["source_index"] - identity.window[0]
                value = source_window[offset]
                render_window[offset] = {"condition": value["condition"], "then": [], "otherwise": []}
        render_windows[identity] = render_window
        category, conditions, renders, readable, control_nodes = _classify_source(
            render_window, document, identity, allow_static_review=bool(control_proofs),
        )
        if category == _DESC_LITERAL and _is_nested_condition_branch(identity, document):
            category = _SOURCE_ONLY
        if declared_guards:
            if control_nodes:
                raise ImportValidationError("source-review guard projection retains unsupported control")
            category = _GUARDED_FALSE
        predicate_hashes = tuple(_sha(condition.get("condition")) for _, condition in conditions)
        evidence = {
            "predicate_sha256": predicate_hashes,
            "predicate_read_only": readable,
            "condition_count": len(conditions),
            "render_kinds": renders,
            "control_nodes": control_nodes,
            "execution_path": identity.execution_path,
            "source_review_controls": control_proofs,
            "source_review_guards": declared_guards,
            "window_canonical_sha256": proof["window_canonical_sha256"],
            "window_structure_fingerprint": proof["window_structure_fingerprint"],
            "source_tree_sha256": source_tree_sha256,
        }
        owner = owners[identity.document_id]
        visible = _visible_expression(render_window)
        if declared_guards:
            guard_indices = {guard["source_index"] for guard in declared_guards}
            visible = _visible_expression([
                "" if identity.window[0] + index in guard_indices else value
                for index, value in enumerate(render_window)
            ])
        classifications.append(ConditionalWindowClassification(identity, category, owner, visible, evidence, None))
    materializable_categories = {
        _SOURCE_ONLY, _CONDITION_RENDER, _DESC_RENDER,
        _RENDER_ONLY, _SINGLE_DYNAMIC, _OPAQUE_CONDITION, _OPAQUE_DYNAMIC, _GUARDED_FALSE,
    }
    materializable_by_key: dict[tuple[str, str, str], list[BodyWindowIdentity]] = {}
    classifications_by_key: dict[tuple[str, str, str], list[BodyWindowIdentity]] = {}
    materializable: set[BodyWindowIdentity] = set()
    for item in classifications:
        classification_key = (item.identity.document_id, item.identity.source_pointer, item.identity.execution_path)
        classifications_by_key.setdefault(classification_key, []).append(item.identity)
        if item.category not in materializable_categories:
            continue
        original, slots = _slot_payload(
            render_windows[item.identity],
            item.identity.source_pointer,
            item.identity.window[0],
        )
        del original
        if slots:
            materializable.add(item.identity)
            materializable_by_key.setdefault(classification_key, []).append(item.identity)
    for identities_for_key in materializable_by_key.values():
        identities_for_key.sort(key=lambda identity: (identity.window, identity.source_pointer, identity.execution_path))
    candidates: list[BodyTemplateCandidate] = []
    patched: list[ConditionalWindowClassification] = []
    for item in classifications:
        candidate = None
        # Validate direct branch proofs for every conditional window category.
        # A barrier nested below a parent must fail closed instead of being
        # hidden by the parent's own unsafe classification.
        source_window = source_windows[item.identity]
        keys = _direct_child_keys(item.identity, render_windows[item.identity])
        guard_pointers = tuple(str(guard["source_pointer"]) + "/"
                               for guard in item.control_evidence.get("source_review_guards", ()))
        if guard_pointers:
            # The projected empty arms are guard witnesses, not new AST
            # branches. In particular an omitted else must stay omitted.
            keys = tuple(key for key in keys if not key[1].startswith(guard_pointers))
        for document_id, branch_pointer, execution_path in (() if item.category == _BARRIER else keys):
            key = (document_id, branch_pointer, execution_path)
            if _branch_contains_condition(joined_documents[document_id], branch_pointer):
                branch_proofs = classifications_by_key.get(key, ())
                if not branch_proofs:
                    raise ImportValidationError(
                        "missing proof for nested conditional branch: "
                        f"{document_id}{branch_pointer} ({execution_path})"
                    )
                try:
                    branch_source = resolve_pointer(
                        joined_documents[document_id], branch_pointer
                    )
                except (ImportValidationError, KeyError, IndexError, TypeError, ValueError) as exc:
                    raise ImportValidationError(
                        f"conditional child pointer is stale: {branch_pointer}"
                    ) from exc
                if not isinstance(branch_source, list) or not _window_covers_complete_source(
                    branch_proofs[0], branch_source, classifications_by_key,
                    source_review_supersets=[
                        branch_identity.window for branch_identity in branch_proofs
                        if records_by_identity[branch_identity].get("boundary_kind") == "building-block-source-review-window"
                    ],
                ):
                    raise ImportValidationError(
                        "nested conditional branch proof does not cover the complete window: "
                        f"{document_id}{branch_pointer} ({execution_path})"
                    )
                branch_categories = tuple(
                    next(
                        branch_item.category
                        for branch_item in classifications
                        if branch_item.identity == branch_identity
                    )
                    for branch_identity in branch_proofs
                )
                if _BARRIER in branch_categories:
                    raise ImportValidationError(
                        "nested conditional branch proof is not source-only: "
                        f"{document_id}{branch_pointer} ({execution_path})"
                    )
        if item.identity in materializable:
            child_ids = tuple(
                child
                for key in keys
                for child in materializable_by_key.get(key, ())
                if child != item.identity and child in materializable
            )
            candidate = _candidate(item.identity, item.owner, item.category, source_window, source_tree_sha256, child_ids, render_windows[item.identity], tuple(item.control_evidence.get("source_review_guards", ())))
            if candidate is not None:
                candidates.append(candidate)
        patched.append(ConditionalWindowClassification(item.identity, item.category, item.owner, item.source_expression, item.control_evidence, candidate))
    classifications = patched
    coverage = {category: sum(item.category == category for item in classifications) for category in _CATEGORIES}
    owner_counts = {
        owner: {category: sum(item.owner == owner and item.category == category for item in classifications) for category in _CATEGORIES}
        for owner in ("s1", "s2")
    }
    probes = tuple(item for item in classifications if item.category.startswith("needs-probe:"))
    barriers = tuple(item for item in classifications if item.category.startswith("permanent-barrier:"))
    return ConditionalBodyCoverage(tuple(classifications), tuple(candidates), coverage, owner_counts, probes, barriers)


# Short aliases used by callers that mirror the generic discovery API.
classify_conditional_body_windows = discover_conditional_body_coverage
discover_conditional_body_windows = discover_conditional_body_coverage


__all__ = (
    "ConditionalBodyCoverage", "ConditionalBodyDiscovery", "ConditionalWindowClassification",
    "canonical_body_owner", "classify_conditional_body_windows",
    "discover_conditional_body_coverage", "discover_conditional_body_windows",
)
