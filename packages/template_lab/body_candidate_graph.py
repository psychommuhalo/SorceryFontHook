"""Deterministic, source-only union of body classifier candidates."""
from __future__ import annotations

import hashlib
import json
import re
from dataclasses import dataclass, field, replace
from typing import Mapping, Sequence

from .body_boundary_templates import (
    BodySlot,
    BodyTemplateCandidate,
    BodyWindowIdentity,
    body_dynamic_leaf_indices,
    canonical_identity_record,
    is_body_dynamic_leaf,
)
from .candidate_identity import validate_body_candidate
from packages.packager.ast_schema import is_nullable_node
from packages.packager.primitives import ImportValidationError, _pointer_tokens, canonical_pointer, resolve_pointer
from packages.packager.source_order import source_window_ordinal
from packages.packager.structured_templates import canonical_structure_fingerprint
from .physical_identity_sequence import project_physical_identity_components

_HEX64 = re.compile(r"[0-9a-f]{64}\Z")
_INDEX_TOKEN = re.compile(r"(?:0|[1-9][0-9]*)\Z")
_KINDS = ("static", "conditional", "building-block", "branch")
_REVIEW_BOUNDARY_KINDS = frozenset({
    "building-block-render-window",
    "render-window-barrier",
    "nested-render-window",
    "postpositive-render-window",
})
_REVIEW_CATEGORIES = frozenset({
    "render-window",
    "nested-review",
    "postpositive-review",
})
_CONDITIONAL_REVIEW_CATEGORIES = frozenset({
    "source-only-draft:condition-literals",
    "needs-probe:condition+render",
    "needs-probe:descendant-literal-branch",
    "needs-probe:descendant-render-alternative",
    "source-only-draft:render-only",
    "source-only-draft:single-dynamic-wrapper",
    "source-only-draft:opaque-condition",
    "source-only-draft:opaque-dynamic",
})
_CONTROL_CATEGORIES = frozenset({
    "control",
    "control-node",
    "hard-control",
    "hard-control-node",
    "unknown-control",
})


class BodyCandidateGraphConflict(ValueError):
    """Fail closed once, retaining every slot/window ownership diagnostic."""

    def __init__(self, conflicts: tuple[Mapping[str, object], ...]) -> None:
        self.conflicts = conflicts
        first = str(conflicts[0]["message"])
        super().__init__(first if len(conflicts) == 1 else f"{first}; {len(conflicts)} total graph conflicts")


def _get(value: object, name: str, default: object = None) -> object:
    if isinstance(value, Mapping):
        return value.get(name, default)
    return getattr(value, name, default)


def _canon(value: object) -> str:
    return hashlib.sha256(json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False).encode()).hexdigest()


def _items(value: object, *names: str) -> tuple[object, ...]:
    for name in names:
        found = _get(value, name, None)
        if found is not None:
            if isinstance(found, Mapping):
                return tuple(found.values())
            if isinstance(found, (str, bytes, bytearray)):
                return (found,)
            try:
                return tuple(found)  # type: ignore[arg-type]
            except TypeError:
                return (found,)
    return ()


def _branch_to_common(raw: object, source_tree_sha256: str) -> tuple[BodyTemplateCandidate, tuple[str, str, tuple[int, int]] | None, Mapping[str, object]]:
    identity = _get(raw, "identity")
    document = _get(identity, "document", _get(identity, "document_id", _get(raw, "document", _get(raw, "document_id", None))))
    pointer = _get(identity, "source_pointer", _get(raw, "source_pointer", _get(raw, "pointer", None)))
    window = _get(identity, "window", _get(raw, "window", None))
    if not isinstance(document, str) or not isinstance(pointer, str) or not isinstance(window, (tuple, list)):
        raise ValueError("branch candidate has invalid identity")
    window_tuple = tuple(window)
    common_identity = BodyWindowIdentity(document, pointer, window_tuple, "root")
    raw_slots = _items(raw, "slots")
    slots: list[BodySlot] = []
    for idx, slot in enumerate(raw_slots, 1):
        number = _get(slot, "number", idx)
        token = _get(slot, "token", f"⟦Branch:{idx:02d}⟧")
        absolute = _get(slot, "absolute_pointer", _get(slot, "pointer", f"{pointer}/{window_tuple[0] + idx - 1}"))
        behavior = _get(slot, "behavior", "branch-leaf")
        nullable = _get(slot, "nullable", False)
        expression = _get(slot, "source_expression", _get(slot, "text", ""))
        slots.append(BodySlot(int(number), str(token), str(absolute), str(behavior), bool(nullable), str(expression)))
    if not slots:
        slots.append(BodySlot(1, "⟦Branch:01⟧", f"{pointer}/{window_tuple[0]}", "branch-leaf", False, str(_get(raw, "source_expression", ""))))
    original = str(_get(raw, "original", _get(raw, "source_expression", "")))
    source_expression = str(_get(raw, "source_expression", original))
    source_fp = _get(raw, "source_fingerprint", None) or _canon(source_expression)
    window_sha = _get(raw, "window_sha256", _get(raw, "window_canonical_sha256", None)) or _canon([original])
    candidate = BodyTemplateCandidate(
        identity=common_identity,
        boundary_kind="branch-window",
        category="branch",
        owner=document,
        relative_path=str(_get(raw, "relative_path", f"Sorcery{document[-1]}/body.json")),
        key=str(_get(raw, "key", f"{document}:{pointer}:{window_tuple[0]}-{window_tuple[1]}")),
        original=original,
        source_expression=source_expression,
        source_fingerprint=str(source_fp),
        window_sha256=str(window_sha),
        source_tree_sha256=source_tree_sha256,
        slots=tuple(slots),
        child_identities=(),
    )
    legacy = _get(raw, "legacy_identity", None)
    if legacy is None:
        legacy = (document, pointer, window_tuple)
    if isinstance(legacy, list):
        legacy = tuple(legacy)
    evidence = _get(raw, "control_evidence", {})
    return candidate, legacy if isinstance(legacy, tuple) else None, evidence if isinstance(evidence, Mapping) else {}


@dataclass(frozen=True)
class BodyCandidateRecord:
    candidate: BodyTemplateCandidate
    source_kind: str
    materialization: str
    legacy_identity: tuple | None = None
    control_evidence: Mapping[str, object] = field(default_factory=dict)
    source_ordinal: tuple[int, ...] = ()


@dataclass(frozen=True)
class BodyCandidateSequenceView:
    """Immutable L2 source ordering and ownership projection.

    The view contains only validated source identities and graph facts.  It
    deliberately carries no route, key, original text, or other row-level
    publication identity.
    """

    source_identities: tuple[BodyWindowIdentity, ...]
    edges: tuple[tuple[BodyWindowIdentity, tuple[BodyWindowIdentity, ...]], ...]
    source_ordinals: tuple[tuple[BodyWindowIdentity, tuple[int, ...]], ...]
    physical_identities: tuple[BodyWindowIdentity, ...]
    components: tuple[tuple[BodyWindowIdentity, ...], ...]


@dataclass(frozen=True)
class BodyCandidateGraph:
    records: tuple[BodyCandidateRecord, ...]
    summaries: Mapping[str, object]
    sequence_view: BodyCandidateSequenceView

    def to_report(self) -> dict[str, object]:
        rows = []
        records_by_identity = {
            item.candidate.identity: item
            for item in self.records
        }
        for identity in self.sequence_view.physical_identities:
            item = records_by_identity[identity]
            c = item.candidate
            rows.append({
                "identity": canonical_identity_record(c.identity),
                "source_kind": item.source_kind,
                "materialization": item.materialization,
                "legacy_identity": list(item.legacy_identity) if item.legacy_identity is not None else None,
                "owner": c.owner,
                "route": c.relative_path,
                "key": c.key,
                "original": c.original,
                "source_expression": c.source_expression,
                "source_fingerprint": c.source_fingerprint,
                "window_sha256": c.window_sha256,
                "source_tree_sha256": c.source_tree_sha256,
                "slot_pointers": [s.absolute_pointer for s in c.slots],
                "slots": [{"number": s.number, "token": s.token, "absolute_pointer": s.absolute_pointer, "behavior": s.behavior, "nullable": s.nullable, "source_expression": s.source_expression} for s in c.slots],
                "child_identities": [canonical_identity_record(x) for x in c.child_identities],
                "source_only": c.source_only_flags,
                "control_evidence": dict(item.control_evidence),
                "source_ordinal": list(item.source_ordinal),
            })
        return {"schema_version": 1, "summary": dict(self.summaries), "records": rows}


def _build_sequence_view(
    records: tuple[BodyCandidateRecord, ...],
    source_documents: Mapping[str, object] | None = None,
    translation_paths: Sequence[str] | None = None,
) -> BodyCandidateSequenceView:
    """Project validated graph records into one immutable source view."""

    by_identity = {record.candidate.identity: record for record in records}
    identities = tuple(
        record.candidate.identity for record in records
    )
    edges = {
        identity: tuple(by_identity[identity].candidate.child_identities)
        for identity in identities
    }
    ordinals = {
        identity: by_identity[identity].source_ordinal
        for identity in identities
    }
    # The semantic candidate graph does not include an opaque BB definition
    # as a slot child. Physical closure nevertheless follows its canonical
    # first render call, before the caller's next alternative subtree. Build
    # that presentation graph at L2, before its sequence becomes the frozen
    # proof consumed by the exporter and final writer. Keep ``edges`` below
    # unchanged: a presentation call is not semantic membership.
    physical_edges = edges
    if source_documents is not None:
        from .physical_identity_sequence import _source_presentation_members
        from packages.packager.story_routes import AUTHORITATIVE_TRANSLATION_PATHS, _body_review_route_for_candidate

        # Source namespaces select the existing review route split. In S1 a
        # stitch caller and BB definition are separate physical files; in S2
        # the combined route permits the canonical call edge. Never merge a
        # source-only component which the row binder cannot publish intact.
        routes = AUTHORITATIVE_TRANSLATION_PATHS if translation_paths is None else translation_paths
        projected_ids = {identity: (_body_review_route_for_candidate(by_identity[identity].candidate, routes)
                                   or by_identity[identity].candidate.relative_path,
                                   json.dumps(canonical_identity_record(identity), sort_keys=True), "")
                         for identity in identities}
        reverse_ids = {node: identity for identity, node in projected_ids.items()}
        physical_edges = {}
        for document_id in {identity.document_id for identity in identities}:
            scoped = tuple(identity for identity in identities if identity.document_id == document_id)
            projected = _source_presentation_members(
                {projected_ids[identity]: tuple(projected_ids[child] for child in edges[identity]) for identity in scoped},
                {projected_ids[identity]: identity.source_pointer for identity in scoped},
                {projected_ids[identity]: identity.window for identity in scoped},
                identities=tuple(projected_ids[identity] for identity in scoped),
                source_ordinals={projected_ids[identity]: ordinals[identity] for identity in scoped},
            )
            physical_edges.update((reverse_ids[parent], tuple(reverse_ids[child] for child in children))
                                  for parent, children in projected.items())
    components = project_physical_identity_components(identities, physical_edges, ordinals)
    physical = tuple(identity for component in components for identity in component)
    return BodyCandidateSequenceView(
        source_identities=identities,
        edges=tuple((identity, edges[identity]) for identity in identities),
        source_ordinals=tuple((identity, ordinals[identity]) for identity in identities),
        physical_identities=physical,
        components=components,
    )


def _numeric_pointer(pointer: str) -> tuple[object, ...]:
    # Include an explicit type marker so numeric and textual pointer tokens
    # remain totally ordered (e.g. ``/x/1`` vs ``/x/a``).  Only canonical
    # ASCII JSON-array indexes participate in numeric ordering; ``01`` and
    # Unicode digits are ordinary text tokens.
    return tuple(
        (0, int(part)) if _INDEX_TOKEN.fullmatch(part) else (1, part)
        for part in pointer.split("/")
    )


def _pointer_ancestor(ancestor: str, pointer: str) -> bool:
    """Return whether one canonical JSON pointer contains the other."""
    ancestor_tokens = _pointer_tokens(ancestor)
    pointer_tokens = _pointer_tokens(pointer)
    return pointer_tokens[:len(ancestor_tokens)] == ancestor_tokens


def _raw_identity(value: object) -> BodyWindowIdentity | None:
    """Best-effort identity extraction for candidates discarded at the seam."""
    raw = _get(value, "identity", None)
    source = raw if raw is not None else value
    document = _get(source, "document_id", _get(source, "document", None))
    pointer = _get(source, "source_pointer", _get(source, "pointer", None))
    window = _get(source, "window", None)
    execution = _get(source, "execution_path", "root")
    if not isinstance(document, str) or not isinstance(pointer, str):
        return None
    if not isinstance(window, (tuple, list)) or not isinstance(execution, str):
        return None
    try:
        return BodyWindowIdentity(document, pointer, tuple(window), execution)
    except (TypeError, ValueError):
        return None


def _is_control_candidate(candidate: object) -> bool:
    """Reject an explicitly classified control node, retaining review barriers.

    ``render-window-barrier`` is source-only review evidence and can contain
    useful opaque slots, so the filter deliberately checks explicit control
    categories/boundary kinds instead of treating every barrier as control.
    """
    category = str(_get(candidate, "category", "")).strip().lower()
    boundary = str(_get(candidate, "boundary_kind", "")).strip().lower()
    return (
        category in _CONTROL_CATEGORIES
        or category.startswith("control-")
        or category.endswith("-control")
        or boundary in {"control-node", "hard-control-node", "control-boundary"}
        or boundary.startswith("control-")
        or boundary.startswith("hard-control")
    )


def _is_mergeable_review_candidate(candidate: BodyTemplateCandidate) -> bool:
    return (
        candidate.boundary_kind in _REVIEW_BOUNDARY_KINDS
        or candidate.category in _REVIEW_CATEGORIES
    )


def _slot_signature(slot: BodySlot) -> tuple[object, ...]:
    return (
        slot.number,
        slot.token,
        slot.absolute_pointer,
        slot.behavior,
        slot.nullable,
        slot.source_expression,
    )


def _source_child_pointer(pointer: str, index: int) -> str:
    return f"{pointer}/{index}" if pointer else f"/{index}"


def _source_contains_dynamic(value: object) -> bool:
    if isinstance(value, list):
        return any(_source_contains_dynamic(item) for item in value)
    if isinstance(value, Mapping):
        if is_body_dynamic_leaf(value):
            return True
        return any(_source_contains_dynamic(item) for item in value.values())
    return False


def _source_nested_dynamic(value: object) -> bool:
    if not isinstance(value, Mapping) or not is_body_dynamic_leaf(value):
        return False
    return any(_source_contains_dynamic(item) for item in value.values())


def _source_requires_child_membership(
    candidate: BodyTemplateCandidate,
    source_documents: Mapping[str, object],
) -> bool:
    document = source_documents.get(candidate.identity.document_id)
    if document is None:
        return False
    try:
        source_value = resolve_pointer(document, candidate.identity.source_pointer)
    except Exception:
        return False
    if not isinstance(source_value, list):
        return False
    start, end = candidate.identity.window
    if start < 0 or end > len(source_value):
        return False
    return any(_source_nested_dynamic(value) for value in source_value[start:end])


def _branch_is_redundant_fixed_prefix(
    candidate: BodyTemplateCandidate,
    existing: Mapping[BodyWindowIdentity, BodyCandidateRecord],
    source_documents: Mapping[str, object],
) -> bool:
    """Filter a branch superset whose only extra prefix is fixed source text."""
    if candidate.boundary_kind != "branch-window":
        return False
    document = source_documents.get(candidate.identity.document_id)
    if document is None:
        return False
    try:
        source_value = resolve_pointer(document, candidate.identity.source_pointer)
    except Exception:
        return False
    if not isinstance(source_value, list):
        return False
    start, end = candidate.identity.window
    for record in existing.values():
        other = record.candidate
        if record.source_kind != "conditional":
            continue
        if other.identity.document_id != candidate.identity.document_id:
            continue
        if other.identity.source_pointer != candidate.identity.source_pointer:
            continue
        other_start, other_end = other.identity.window
        if not (start < other_start and other_end <= end):
            continue
        prefix = source_value[start:other_start]
        if prefix and all(isinstance(item, str) for item in prefix):
            return True
    return False


def _branch_is_redundant_overlap(
    candidate: BodyTemplateCandidate,
    existing: Mapping[BodyWindowIdentity, BodyCandidateRecord],
    source_documents: Mapping[str, object],
) -> bool:
    """Filter a branch window that only repeats a conditional subwindow.

    The two producers may choose different list boundaries around the same
    condition (for example a branch window may include the preceding
    ``<br><br>`` or stop before a trailing fixed sentence).  If every branch
    slot pointer is already an exact direct slot of a conditional candidate,
    the branch row adds no occurrence.  Keeping both rows would make the same
    leaf claim two unrelated roots and fail later in absolute slot ownership.
    """
    if candidate.boundary_kind != "branch-window":
        return False
    branch_slots = {slot.absolute_pointer for slot in candidate.slots}
    if not branch_slots:
        return False
    document = source_documents.get(candidate.identity.document_id)
    if document is None:
        return False
    try:
        source_value = resolve_pointer(document, candidate.identity.source_pointer)
    except Exception:
        return False
    if not isinstance(source_value, list):
        return False
    start, end = candidate.identity.window
    if start < 0 or end > len(source_value):
        return False
    branch_direct_dynamic = {
        _source_child_pointer(candidate.identity.source_pointer, index)
        for index in range(start, end)
        if is_body_dynamic_leaf(source_value[index])
    }
    for record in existing.values():
        if record.source_kind not in {"conditional", "building-block"}:
            continue
        other = record.candidate
        if other.identity.document_id != candidate.identity.document_id:
            continue
        if other.identity.source_pointer != candidate.identity.source_pointer:
            continue
        conditional_slots = {slot.absolute_pointer for slot in other.slots}
        branch_dynamic = {
            pointer
            for pointer in branch_direct_dynamic
            if any(_pointer_ancestor(pointer, slot_pointer) for slot_pointer in branch_slots)
        }
        if branch_dynamic and branch_dynamic.issubset(conditional_slots):
            return True
    return False


def _branch_is_redundant_projection(
    candidate: BodyTemplateCandidate,
    existing: Mapping[BodyWindowIdentity, BodyCandidateRecord],
) -> bool:
    """Filter a lossy branch view using canonical classifier projections.

    Conditional candidates are produced from the current source AST/SourceFacts
    and retain fixed text in their skeleton plus direct dynamic source pointers.
    A branch view with different text/slots is redundant when every nested
    witness is below those canonical pointers and every canonical pointer in
    the overlapping window is witnessed.  Extra direct list-item witnesses are
    fixed-source observations and never become slots in the graph.
    """
    if candidate.boundary_kind != "branch-window":
        return False
    base_tokens = _pointer_tokens(candidate.identity.source_pointer)
    branch_start, branch_end = candidate.identity.window
    for record in existing.values():
        if record.source_kind not in {"conditional", "building-block"}:
            continue
        canonical = record.candidate
        if canonical.identity.document_id != candidate.identity.document_id:
            continue
        if canonical.identity.source_pointer != candidate.identity.source_pointer:
            continue
        canonical_start, canonical_end = canonical.identity.window
        if branch_end <= canonical_start or canonical_end <= branch_start:
            continue
        if (
            candidate.original == canonical.original
            and candidate.source_expression == canonical.source_expression
            and tuple(map(_slot_signature, candidate.slots))
            == tuple(map(_slot_signature, canonical.slots))
        ):
            continue

        canonical_pointers = {
            slot.absolute_pointer
            for slot in canonical.slots
            if (
                len(_pointer_tokens(slot.absolute_pointer)) > len(base_tokens)
                and _INDEX_TOKEN.fullmatch(
                    _pointer_tokens(slot.absolute_pointer)[len(base_tokens)]
                )
                and branch_start
                <= int(_pointer_tokens(slot.absolute_pointer)[len(base_tokens)])
                < branch_end
            )
        }
        if not canonical_pointers:
            continue
        covered: set[str] = set()
        valid = True
        for slot in candidate.slots:
            matches = {
                pointer
                for pointer in canonical_pointers
                if _pointer_ancestor(pointer, slot.absolute_pointer)
            }
            if matches:
                covered.update(matches)
                continue
            suffix = _pointer_tokens(slot.absolute_pointer)[len(base_tokens):]
            if (
                len(suffix) != 1
                or not _INDEX_TOKEN.fullmatch(suffix[0])
                or not branch_start <= int(suffix[0]) < branch_end
            ):
                valid = False
                break
        if valid and covered == canonical_pointers:
            return True
    return False


def _source_fact_window_index(
    source_facts: object,
) -> dict[tuple[str, str, tuple[int, int]], tuple[tuple[BodyWindowIdentity, tuple[int, ...]], ...]]:
    """Index already-observed source windows without traversing source AST."""
    containers = (
        tuple(source_facts.values())
        if isinstance(source_facts, Mapping)
        else (source_facts,)
    )
    index: dict[
        tuple[str, str, tuple[int, int]],
        list[tuple[BodyWindowIdentity, tuple[int, ...]]],
    ] = {}
    for facts in containers:
        document_id = _get(facts, "document_id", None)
        windows = _items(facts, "windows")
        if not isinstance(document_id, str) or not document_id:
            raise ImportValidationError("source-facts windows are malformed")
        for source_window in windows:
            identity = _get(source_window, "identity", None)
            ordinal = _get(
                source_window,
                "source_ordinal",
                _get(source_window, "ordinal", None),
            )
            if (
                not isinstance(identity, BodyWindowIdentity)
                or identity.document_id != document_id
                or not isinstance(ordinal, tuple)
                or not all(type(item) is int and item >= 0 for item in ordinal)
            ):
                raise ImportValidationError("source-facts window identity is malformed")
            key = (
                identity.document_id,
                identity.source_pointer,
                identity.window,
            )
            entry = (identity, ordinal)
            existing = index.setdefault(key, [])
            for previous_identity, previous_ordinal in existing:
                if previous_identity == identity:
                    if previous_ordinal != ordinal:
                        raise ImportValidationError(
                            "source-facts window ordinal conflict: "
                            f"{canonical_identity_record(identity)}"
                        )
                    break
            else:
                existing.append(entry)
    return {key: tuple(entries) for key, entries in index.items()}


def _project_candidate_to_source_fact(
    candidate: BodyTemplateCandidate,
    source_windows: Mapping[
        tuple[str, str, tuple[int, int]],
        tuple[tuple[BodyWindowIdentity, tuple[int, ...]], ...],
    ],
    *,
    allow_path_projection: bool,
) -> BodyTemplateCandidate:
    """Bind a raw candidate to one exact SourceFacts window identity."""
    candidate_identity = candidate.identity
    key = (
        candidate_identity.document_id,
        candidate_identity.source_pointer,
        candidate_identity.window,
    )
    matches = source_windows.get(key, ())
    exact = [entry for entry in matches if entry[0] == candidate_identity]
    if exact:
        canonical, ordinal = exact[0]
    elif allow_path_projection and len(matches) == 1:
        canonical, ordinal = matches[0]
    else:
        record = canonical_identity_record(candidate_identity)
        available = [canonical_identity_record(identity) for identity, _ in matches]
        raise ImportValidationError(
            "source-facts identity mismatch: "
            f"document_id={record['document_id']} "
            f"source_pointer={record['source_pointer']} "
            f"window={record['window']} "
            f"execution_path={record['execution_path']}; "
            f"available={available!r}"
        )
    return replace(candidate, identity=canonical, source_ordinal=ordinal)


def _align_branch_execution_identity(
    candidate: BodyTemplateCandidate,
    existing: Mapping[BodyWindowIdentity, BodyCandidateRecord],
) -> BodyTemplateCandidate:
    """Attach a path-less branch observation to one proven execution path.

    ``BranchWindowIdentity`` has no execution path, so the adapter initially
    materializes it as ``root``.  A source pointer can itself be nested under a
    condition (for example ``.../content/0/then``); in that case the existing
    conditional candidate is the only proof of the path.  Prefer an exact
    root match, and otherwise require exactly one same-window path.  Multiple
    possible paths are ambiguous and must remain fail-closed.
    """
    if candidate.boundary_kind != "branch-window":
        return candidate
    matches = [
        identity
        for identity in existing
        if identity.document_id == candidate.identity.document_id
        and identity.source_pointer == candidate.identity.source_pointer
        and identity.window == candidate.identity.window
    ]
    exact = [identity for identity in matches if identity.execution_path == candidate.identity.execution_path]
    if exact:
        return candidate
    if len(matches) == 1:
        return replace(candidate, identity=matches[0])
    if matches:
        raise ValueError(
            "branch execution identity is ambiguous: "
            f"{canonical_identity_record(candidate.identity)}"
        )
    return candidate


def _source_visible_expression(value: object) -> str:
    """Render the source shape without selecting an executable branch."""
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        return "".join(_source_visible_expression(item) for item in value)
    if not isinstance(value, Mapping) or not is_body_dynamic_leaf(value):
        raise ValueError("source AST contains an unsupported node")
    keys = set(value)
    if keys.issubset({"condition", "then", "otherwise"}):
        return (
            "{"
            + _source_visible_expression(value["then"])
            + "|"
            + _source_visible_expression(value.get("otherwise", ""))
            + "}"
        )
    if keys.issubset({"buildingBlock", "params"}):
        return "{BuildingBlock:" + str(value["buildingBlock"]) + "}"
    dynamic = next(iter(value))
    inside = "|".join(_source_visible_expression(item) for item in value[dynamic])
    return ("[" if dynamic == "tag" else "{") + inside + ("]" if dynamic == "tag" else "}")


def _token_name(token: str) -> str:
    match = re.fullmatch(r"⟦([^⟧:]+):[0-9]+⟧", token)
    return match.group(1) if match else "BodySlot"


def _canonicalize_candidate(
    candidate: BodyTemplateCandidate,
    source_documents: Mapping[str, object],
) -> BodyTemplateCandidate:
    """Reproject a producer view onto direct dynamic source nodes.

    The branch producer is a flattened observation and may turn a fixed
    sibling into a pseudo-leaf.  The joined source list is the only authority
    for the template skeleton; this function retains only witnesses for direct
    dynamic nodes and copies all ordinary strings into ``original``.
    """
    document = source_documents.get(candidate.identity.document_id)
    if document is None:
        raise ValueError(f"source document is missing: {candidate.identity.document_id}")
    try:
        source_value = resolve_pointer(document, candidate.identity.source_pointer)
    except Exception as exc:
        raise ValueError(
            "candidate source pointer is missing: "
            f"{candidate.identity.document_id}{candidate.identity.source_pointer}"
        ) from exc
    if not isinstance(source_value, list):
        raise ValueError("candidate source pointer does not address a list")
    start, end = candidate.identity.window
    if start < 0 or end > len(source_value):
        raise ValueError("candidate source window is stale")
    source_window = source_value[start:end]
    if candidate.source_fingerprint != canonical_structure_fingerprint(source_window):
        raise ValueError("candidate source fingerprint does not match source AST")
    if candidate.window_sha256 != _canon(source_window):
        raise ValueError("candidate window proof does not match source AST")
    dynamic_indexes = body_dynamic_leaf_indices(source_window)
    if not dynamic_indexes:
        raise ValueError("candidate source window has no dynamic node")
    base_tokens = _pointer_tokens(candidate.identity.source_pointer)
    direct_pointers = {
        _source_child_pointer(candidate.identity.source_pointer, start + index): index
        for index in dynamic_indexes
    }
    witnesses: dict[str, list[BodySlot]] = {pointer: [] for pointer in direct_pointers}
    for slot in candidate.slots:
        suffix = _pointer_tokens(slot.absolute_pointer)[len(base_tokens):]
        if not suffix or not _INDEX_TOKEN.fullmatch(suffix[0]):
            raise ValueError(f"branch slot is outside source window: {slot.absolute_pointer}")
        absolute_index = int(suffix[0])
        if not start <= absolute_index < end:
            raise ValueError(f"branch slot is outside source window: {slot.absolute_pointer}")
        direct_pointer = _source_child_pointer(candidate.identity.source_pointer, absolute_index)
        if direct_pointer in direct_pointers:
            if not _pointer_ancestor(direct_pointer, slot.absolute_pointer):
                raise ValueError(f"branch slot has invalid dynamic ancestry: {slot.absolute_pointer}")
            witnesses[direct_pointer].append(slot)
        elif len(suffix) == 1 and isinstance(source_value[absolute_index], str):
            # Fixed text is evidence only; it cannot become a published leaf.
            continue
        else:
            raise ValueError(f"branch slot is not source-backed: {slot.absolute_pointer}")
    missing = [pointer for pointer, slots in witnesses.items() if not slots]
    if missing:
        raise ValueError(f"branch membership proof missing: {missing[0]}")
    canonical_slots: list[BodySlot] = []
    token_names: set[str] = set()
    token_by_pointer: dict[str, str] = {}
    for number, (pointer, index) in enumerate(direct_pointers.items(), 1):
        source_node = source_window[index]
        representative = witnesses[pointer][0]
        name = _token_name(representative.token)
        if name in token_names:
            name = f"{name}{number}"
        token_names.add(name)
        token = f"⟦{name}:{number:02d}⟧"
        token_by_pointer[pointer] = token
        behavior = "condition" if isinstance(source_node, Mapping) and "condition" in source_node else representative.behavior
        canonical_slots.append(
            BodySlot(
                number,
                token,
                pointer,
                behavior,
                is_nullable_node(source_node),
                _source_visible_expression(source_node),
            )
        )
    original_parts: list[str] = []
    for index, value in enumerate(source_window, start):
        pointer = _source_child_pointer(candidate.identity.source_pointer, index)
        if pointer in token_by_pointer:
            original_parts.append(token_by_pointer[pointer])
        elif isinstance(value, str):
            original_parts.append(value)
        else:
            raise ValueError("source AST contains an unbound non-literal node")
    return replace(
        candidate,
        original="".join(original_parts),
        source_expression=_source_visible_expression(source_window),
        slots=tuple(canonical_slots),
    )


def _validate_flattened_branch_view(
    candidate: BodyTemplateCandidate,
    source_documents: Mapping[str, object],
) -> None:
    """Validate a branch producer's flattened evidence against source AST.

    Branch discovery is allowed to expose selected descendants and ordinary
    fixed siblings as pseudo-slots.  It is never allowed to define the merged
    template skeleton: the conditional producer remains canonical.  This
    check only proves that every branch slot belongs to either a direct source
    dynamic node or to a fixed string in the same window, and that every direct
    dynamic node has at least one branch witness.
    """
    document = source_documents.get(candidate.identity.document_id)
    if document is None:
        raise ValueError(f"source document is missing: {candidate.identity.document_id}")
    try:
        source_value = resolve_pointer(document, candidate.identity.source_pointer)
    except Exception as exc:
        raise ValueError(
            "candidate source pointer is missing: "
            f"{candidate.identity.document_id}{candidate.identity.source_pointer}"
        ) from exc
    if not isinstance(source_value, list):
        raise ValueError("candidate source pointer does not address a list")
    start, end = candidate.identity.window
    if start < 0 or end > len(source_value):
        raise ValueError("candidate source window is stale")
    source_window = source_value[start:end]
    if candidate.source_fingerprint != canonical_structure_fingerprint(source_window):
        raise ValueError("candidate source fingerprint does not match source AST")
    if candidate.window_sha256 != _canon(source_window):
        raise ValueError("candidate window proof does not match source AST")

    dynamic_indexes = body_dynamic_leaf_indices(source_window)
    if not dynamic_indexes:
        raise ValueError("candidate source window has no dynamic node")
    dynamic_pointers = {
        _source_child_pointer(candidate.identity.source_pointer, start + index): index
        for index in dynamic_indexes
    }
    covered: set[str] = set()
    prefix_tokens = _pointer_tokens(candidate.identity.source_pointer)
    for slot in candidate.slots:
        suffix = _pointer_tokens(slot.absolute_pointer)[len(prefix_tokens):]
        if not suffix or not _INDEX_TOKEN.fullmatch(suffix[0]):
            raise ValueError(f"branch slot is outside source window: {slot.absolute_pointer}")
        index = int(suffix[0])
        if not start <= index < end:
            raise ValueError(f"branch slot is outside source window: {slot.absolute_pointer}")
        direct_pointer = _source_child_pointer(candidate.identity.source_pointer, index)
        if direct_pointer in dynamic_pointers:
            if not _pointer_ancestor(direct_pointer, slot.absolute_pointer):
                raise ValueError(f"branch slot has invalid dynamic ancestry: {slot.absolute_pointer}")
            covered.add(direct_pointer)
        elif len(suffix) == 1 and isinstance(source_value[index], str):
            # Fixed ordinary source text is permitted as branch evidence, but
            # it is never copied into the canonical template slot list.
            continue
        else:
            raise ValueError(f"branch slot is not source-backed: {slot.absolute_pointer}")
    if covered != set(dynamic_pointers):
        missing = sorted(set(dynamic_pointers) - covered)
        raise ValueError(f"branch membership proof missing: {missing[0]}")


def _merge_review_candidates(
    left: BodyTemplateCandidate,
    right: BodyTemplateCandidate,
    *,
    source_documents: Mapping[str, object] | None = None,
) -> BodyTemplateCandidate:
    """Merge duplicate render/nested views by exact source identity.

    Boundary labels and translator keys are producer-specific metadata.  The
    source window, route, skeleton, fingerprints and slots are the proof that
    two views describe one occurrence; any disagreement there fails closed.
    Child identities are the ownership graph, not a text-deduplication hint.
    A generalized conditional view retains its independently proved children.
    """
    if left.identity != right.identity:
        raise ValueError("cannot merge candidates with different identities")
    branch_views = [
        candidate for candidate in (left, right)
        if candidate.boundary_kind == "branch-window"
    ]
    canonical = next(
        (candidate for candidate in (left, right) if candidate.boundary_kind != "branch-window"),
        left,
    )
    if not branch_views:
        # A generalized conditional view also carries nested-alternative
        # child identities.  Keep that more complete source proof when the
        # static classifier has found the same direct render-only window.
        canonical = next(
            (candidate for candidate in (left, right)
             if candidate.boundary_kind == "conditional-render-window"
             and candidate.category in _CONDITIONAL_REVIEW_CATEGORIES),
            canonical,
        )
    if source_documents is not None:
        for branch in branch_views:
            _validate_flattened_branch_view(branch, source_documents)
    immutable_fields = (
        "owner",
        "relative_path",
        "original",
        "source_expression",
        "source_fingerprint",
        "window_sha256",
        "source_tree_sha256",
    )
    for field_name in immutable_fields:
        if getattr(left, field_name) != getattr(right, field_name):
            raise ValueError(f"duplicate body candidate {field_name} conflict")
    if source_documents is None:
        if tuple(map(_slot_signature, left.slots)) != tuple(map(_slot_signature, right.slots)):
            raise ValueError("duplicate body candidate slot conflict")
    elif not branch_views and tuple(map(_slot_signature, left.slots)) != tuple(map(_slot_signature, right.slots)):
        raise ValueError("duplicate body candidate slot conflict")
    # Child ownership is part of the source proof.  A union here would turn two
    # different ancestry graphs into one candidate and could make a slot appear
    # to belong to a route that neither classifier proved on its own.
    if source_documents is None and left.child_identities != right.child_identities:
        raise ValueError("duplicate body candidate child identity conflict")
    # The key/boundary/category are classifier metadata and may legitimately
    # differ between two views of the same source window.  Preserve the first
    # view's source payload after the exact proof above.
    return canonical


def _can_merge_duplicate(existing: BodyCandidateRecord, kind: str, candidate: BodyTemplateCandidate) -> bool:
    """Return whether two classifier views may share one graph record."""
    source_kinds = frozenset((existing.source_kind, kind))
    if source_kinds == frozenset(("static", "conditional")):
        conditional = existing.candidate if existing.source_kind == "conditional" else candidate
        return (
            conditional.boundary_kind == "conditional-render-window"
            and conditional.category in _CONDITIONAL_REVIEW_CATEGORIES
        )
    if source_kinds == frozenset(("building-block",)):
        return _is_mergeable_review_candidate(existing.candidate) and _is_mergeable_review_candidate(candidate)
    # Generalized conditional windows can reify a source list already exposed
    # by a BB render/nested-review adapter.  The classifier label is not an
    # occurrence discriminator; the merge still proves every immutable source
    # field, slot signature and execution identity rather than dropping gates.
    if source_kinds == frozenset(("building-block", "conditional")):
        nested = existing.candidate if existing.source_kind == "building-block" else candidate
        conditional = existing.candidate if existing.source_kind == "conditional" else candidate
        return (
            conditional.boundary_kind == "conditional-render-window"
            and (
                (
                    _is_mergeable_review_candidate(nested)
                    and conditional.category in _CONDITIONAL_REVIEW_CATEGORIES
                )
                or (
                    nested.boundary_kind == "nested-render-window"
                    and nested.category == "nested-review"
                    and conditional.category in {
                        "source-only-draft:condition-literals",
                        "needs-probe:condition+render",
                        "needs-probe:descendant-render-alternative",
                    }
                )
            )
        )
    # The branch classifier reifies the same source window that the conditional
    # classifier may discover.  All source identity and ancestry checks remain
    # in ``_merge_review_candidates``.
    return source_kinds == frozenset(("branch", "conditional"))


def _candidate_owns_child(parent: BodyCandidateRecord, child: BodyCandidateRecord) -> bool:
    """Return whether a parent slot names the child occurrence by pointer."""
    if parent.candidate.identity.document_id != child.candidate.identity.document_id:
        return False
    parent_pointer = parent.candidate.identity.source_pointer
    child_pointer = child.candidate.identity.source_pointer
    for slot in parent.candidate.slots:
        slot_pointer = slot.absolute_pointer
        if (
            _pointer_ancestor(parent_pointer, slot_pointer)
            and (
                _pointer_ancestor(slot_pointer, child_pointer)
                or _pointer_ancestor(child_pointer, slot_pointer)
            )
        ):
            return True
    return False


def _implicit_parent(parent: BodyCandidateRecord, child: BodyCandidateRecord) -> bool:
    """Prove one direct conditional edge from source metadata only.

    A child branch is direct when its pointer descends through one indexed item
    in the parent's source window, its execution path adds exactly one branch
    label, and the parent owns either that condition node or a descendant leaf
    under the branch pointer.  This intentionally excludes fuzzy prefix matches
    and candidates from unrelated source kinds/documents.
    """
    if parent.source_kind not in {"branch", "conditional"} or child.source_kind != "conditional":
        return False
    parent_identity = parent.candidate.identity
    child_identity = child.candidate.identity
    if parent_identity.document_id != child_identity.document_id:
        return False
    parent_tokens = _pointer_tokens(parent_identity.source_pointer)
    child_tokens = _pointer_tokens(child_identity.source_pointer)
    if len(child_tokens) <= len(parent_tokens) or child_tokens[:len(parent_tokens)] != parent_tokens:
        return False
    suffix = child_tokens[len(parent_tokens):]
    if not suffix or not _INDEX_TOKEN.fullmatch(suffix[0]):
        return False
    index = int(suffix[0])
    start, end = parent_identity.window
    if not start <= index < end:
        return False
    parent_path = parent_identity.execution_path
    child_path = child_identity.execution_path
    if not child_path.startswith(parent_path + "/"):
        return False
    path_suffix = child_path[len(parent_path) + 1:].split("/")
    if len(path_suffix) != 1 or path_suffix[0] not in {"then", "otherwise"}:
        return False
    # The branch token in the source pointer must agree with the execution
    # path label.  Otherwise an otherwise branch could be incorrectly
    # attached to a then execution route (or vice versa).
    if len(suffix) != 2 or path_suffix[0] != suffix[1]:
        return False
    branch_pointer = parent_identity.source_pointer + "/" + suffix[0]
    child_pointer = child_identity.source_pointer
    # The parent must expose source evidence for this exact condition/branch;
    # identity and token/key metadata are never consulted for inference.
    for slot in parent.candidate.slots:
        slot_pointer = slot.absolute_pointer
        if slot_pointer == branch_pointer or slot_pointer == child_pointer or slot_pointer.startswith(child_pointer + "/"):
            return True
    return False


def _join_source_review_lexical_children(
    records: Mapping[BodyWindowIdentity, BodyCandidateRecord],
    children: dict[BodyWindowIdentity, set[BodyWindowIdentity]],
    documents: Mapping[str, object] | None,
) -> tuple[Mapping[str, object], ...]:
    """Close cross-discovery source edges before projecting L2 components.

    BB discovery can own a cycle slot while conditional discovery alone owns
    one of its alternatives. Their exact selected source lists must join here,
    not as a row-order repair after the closed physical sequence is published.
    Callee definitions, params, guards and same-list views are not lexical
    selected children. Existing explicit shared-leaf ownership stays intact.
    """
    if documents is None:
        return ()
    from .static_body_coverage import _execution_path

    proved = {}
    for identity, record in records.items():
        candidate = record.candidate
        if record.source_kind == "branch" or candidate.source_guards:
            continue
        try:
            document = documents[identity.document_id]
            source = resolve_pointer(document, identity.source_pointer)
            start, end = identity.window
            if (not isinstance(source, list) or not 0 <= start < end <= len(source)
                    or identity.execution_path != _execution_path(document, identity.source_pointer)
                    or candidate.window_sha256 != _canon(source[start:end])
                    or candidate.source_fingerprint != canonical_structure_fingerprint(source[start:end])):
                continue
        except (KeyError, ValueError, TypeError, IndexError, ImportValidationError):
            continue
        proved[identity] = source

    slot_owners = {}
    for identity, source in proved.items():
        parent_tokens = _pointer_tokens(identity.source_pointer)
        for slot in records[identity].candidate.slots:
            tokens = _pointer_tokens(slot.absolute_pointer)
            if (len(tokens) != len(parent_tokens) + 1 or tokens[:-1] != parent_tokens
                    or not _INDEX_TOKEN.fullmatch(tokens[-1])):
                continue
            index = int(tokens[-1])
            if (identity.window[0] <= index < identity.window[1]
                    and is_body_dynamic_leaf(source[index])):
                slot_owners.setdefault((identity.document_id, tokens), []).append(identity)

    def selected_list(value, suffix):
        selected = False
        pending_render = False
        for token in suffix:
            if isinstance(value, Mapping):
                keys = set(value)
                condition = (keys.issubset({"condition", "then", "otherwise"})
                             and "condition" in keys and "then" in keys
                             and token in {"then", "otherwise"})
                render = len(keys) == 1 and token in {"cycle", "sequence", "random", "tag"} and token in keys
                if not (condition or render) or token not in value:
                    return False
                selected = selected or condition
                pending_render = render
                value = value[token]
            elif isinstance(value, list) and _INDEX_TOKEN.fullmatch(token):
                index = int(token)
                if index >= len(value):
                    return False
                if pending_render:
                    selected = True
                    pending_render = False
                value = value[index]
            else:
                return False
        return selected and not pending_render and isinstance(value, list)

    incoming = {identity: set() for identity in records}
    for parent, child_ids in children.items():
        for child in child_ids:
            incoming[child].add(parent)
    joins = []
    for child in proved:
        # Multi-owner leaves are explicit source aliases, not an opportunity
        # to choose a different owner or remove one of their existing edges.
        if len(incoming[child]) > 1:
            continue
        child_tokens = _pointer_tokens(child.source_pointer)
        possible = {}
        for depth in range(1, len(child_tokens)):
            slot_tokens = child_tokens[:depth]
            for parent in slot_owners.get((child.document_id, slot_tokens), ()):
                if parent.source_pointer == child.source_pointer:
                    continue
                if records[parent].candidate.relative_path != records[child].candidate.relative_path:
                    continue
                value = proved[parent][int(slot_tokens[-1])]
                if selected_list(value, child_tokens[depth:]):
                    possible[parent] = canonical_pointer(slot_tokens)
        if not possible:
            continue
        nearest_depth = max(len(_pointer_tokens(parent.source_pointer)) for parent in possible)
        nearest = [parent for parent in possible if len(_pointer_tokens(parent.source_pointer)) == nearest_depth]
        if len(nearest) != 1:
            raise ImportValidationError("ambiguous nearest source review lexical owner: "
                                        + str(canonical_identity_record(child)))
        parent = nearest[0]
        if child in children[parent]:
            continue
        children[parent].add(child)
        incoming[child].add(parent)
        joins.append({"proof": "current-ast-selected-lexical-source-child",
            "parent": canonical_identity_record(parent), "child": canonical_identity_record(child),
            "slot_source_pointer": possible[parent], "runtime_publication_claim": False})
    return tuple(joins)


def _absorb_same_list_review_fragments(
    records: list[BodyCandidateRecord], documents: Mapping[str, object] | None,
) -> tuple[list[BodyCandidateRecord], dict[BodyWindowIdentity, BodyWindowIdentity]]:
    """Quotient exact fragment views into one source-proved execution window.

    This is not a capture-child edge: the fragment's fixed prefix/suffix would
    be rendered twice if it replaced a single dynamic slot. Preserve each
    source obligation and its token remap as explicit parent evidence, while
    the exporter independently archives/migrates its historical row payload.
    Shifted overlaps, branches, stale skeletons and ambiguous containers still
    fail the ordinary ownership gate.
    """
    if documents is None:
        return records, {}

    def projection(candidate: BodyTemplateCandidate):
        try:
            document = documents[candidate.identity.document_id]
            source = resolve_pointer(document, candidate.identity.source_pointer)
            from .static_body_coverage import _execution_path
            if candidate.identity.execution_path != _execution_path(document, candidate.identity.source_pointer):
                return None
        except (KeyError, ValueError, TypeError, IndexError):
            return None
        start, end = candidate.identity.window
        if not isinstance(source, list) or not 0 <= start < end <= len(source):
            return None
        fragment = source[start:end]
        if candidate.window_sha256 != _canon(fragment) or candidate.source_fingerprint != canonical_structure_fingerprint(fragment):
            return None
        from .source_review_control import classify_source_review_control
        blocks = document.get("buildingBlocks", {}) if isinstance(document, Mapping) else {}
        # Editorial candidates have already passed exact window/SHA/exec
        # fences above. Opt in only their nonguard review projection; this
        # does not alter strict/native runtime classifiers or slot identity.
        native_review = not candidate.source_guards and candidate.source_only is True and (
            candidate.category in _CONDITIONAL_REVIEW_CATEGORIES
            or (candidate.boundary_kind in _REVIEW_BOUNDARY_KINDS and candidate.category in _REVIEW_CATEGORIES)
        )
        transparent = set()
        for index in range(start, end):
            value = source[index]
            if isinstance(value, Mapping) and any(key in value for key in ("doFuncs", "condition", "action")):
                proof = classify_source_review_control(value, blocks,
                    source_pointer=f"{candidate.identity.source_pointer}/{index}")
                if proof["transparent"]:
                    transparent.add(index)
        from .body_source_guards import _source_review_effect_slot_proof
        effects = {}
        for slot in candidate.slots:
            if not slot.behavior.startswith("buildingBlock-body-effect: "):
                continue
            if not native_review:
                return None
            proof = _source_review_effect_slot_proof(
                document, slot.absolute_pointer, frame_pointer=candidate.identity.source_pointer,
                frame_window=candidate.identity.window, source_expression=slot.source_expression,
            )
            if proof is None:
                return None
            effects[proof["wrapper_pointer"]] = slot.absolute_pointer
            for index in range(start, end):
                if f"{candidate.identity.source_pointer}/{index}" in proof["silent_statement_pointers"]:
                    transparent.add(index)
        expected = [effects.get(f"{candidate.identity.source_pointer}/{index}",
                                f"{candidate.identity.source_pointer}/{index}")
                    for index in range(start, end) if not isinstance(source[index], str) and index not in transparent]
        if [slot.absolute_pointer for slot in candidate.slots] != expected:
            return None
        by_pointer = {slot.absolute_pointer: slot for slot in candidate.slots}
        skeleton = "".join(value if isinstance(value, str) else "" if index in transparent
                           else by_pointer[effects.get(f"{candidate.identity.source_pointer}/{index}",
                                                       f"{candidate.identity.source_pointer}/{index}")].token
                           for index, value in enumerate(fragment, start))
        return (source, by_pointer, transparent) if skeleton == candidate.original else None

    proved = {record.candidate.identity: projection(record.candidate) for record in records}
    aliases = {}
    containers = {}
    buckets = {}
    for record in records:
        value = record.candidate
        bucket = (value.identity.document_id, value.identity.source_pointer, value.identity.execution_path,
                  value.relative_path, value.source_tree_sha256)
        buckets.setdefault(bucket, []).append(record)
    for fragment in records:
        old = fragment.candidate
        old_proof = proved[old.identity]
        if old_proof is None or fragment.source_kind == "branch":
            continue
        possibilities = []
        bucket = (old.identity.document_id, old.identity.source_pointer, old.identity.execution_path,
                  old.relative_path, old.source_tree_sha256)
        for parent in buckets[bucket]:
            current = parent.candidate
            if (current.identity == old.identity or proved[current.identity] is None
                    or current.identity.document_id != old.identity.document_id
                    or current.identity.source_pointer != old.identity.source_pointer
                    or current.identity.execution_path != old.identity.execution_path
                    or current.relative_path != old.relative_path
                    or current.source_tree_sha256 != old.source_tree_sha256
                    or not (current.identity.window[0] <= old.identity.window[0]
                            < old.identity.window[1] <= current.identity.window[1])):
                continue
            source, parent_slots, transparent = proved[current.identity]
            contains_bb = (any(isinstance(source[index], Mapping) and "buildingBlock" in source[index]
                               for index in range(*current.identity.window))
                           or any(slot.behavior.startswith("buildingBlock-body-effect: ")
                                  for slot in parent_slots.values()))
            # Generic source-review windows may cross a freshly re-proved
            # zero-visible/no-exit direct control without a visible BB call.
            # Unknown effects never enter ``transparent``; runtime admission
            # remains unchanged, and all containment/slot/AST fences above hold.
            contains_review_control = parent.source_kind in {"conditional", "building-block"} and bool(transparent)
            if not contains_bb and not contains_review_control:
                continue
            native_effect_frame = any(slot.behavior.startswith("buildingBlock-body-effect: ")
                                      for slot in parent_slots.values())

            def same_current_slot(pointer: str, before: BodySlot, after: BodySlot) -> bool:
                if _slot_signature(before)[3:] == _slot_signature(after)[3:]:
                    return True
                # A legacy opaque display omits arguments; it is not an
                # invocation identity. Only this freshly proved complete
                # native frame may bind that display back to the original
                # direct statement at the exact shared occurrence pointer.
                if not native_effect_frame:
                    return False
                try:
                    node = resolve_pointer(documents[current.identity.document_id], pointer)
                    if (not isinstance(node, Mapping) or not set(node) <= {"buildingBlock", "params"}
                            or not isinstance(node.get("buildingBlock"), str)):
                        return False
                    behavior = "buildingBlock: " + node["buildingBlock"]
                    opaque = "{BuildingBlock:" + node["buildingBlock"] + "}"
                    if (before.behavior != behavior or after.behavior != behavior
                            or before.nullable != after.nullable):
                        return False
                    canonical = lambda value: json.dumps(value, ensure_ascii=False, sort_keys=True,
                        separators=(",", ":"), allow_nan=False)
                    return all(slot.source_expression == opaque
                               or canonical(json.loads(slot.source_expression)) == canonical(node)
                               for slot in (before, after))
                except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
                    return False

            if not all(pointer in parent_slots and same_current_slot(pointer, slot, parent_slots[pointer])
                       for pointer, slot in old_proof[1].items()):
                continue
            possibilities.append(parent)
        maximal = [parent for parent in possibilities if not any(
            other.candidate.identity.window != parent.candidate.identity.window
            and other.candidate.identity.window[0] <= parent.candidate.identity.window[0]
            and parent.candidate.identity.window[1] <= other.candidate.identity.window[1]
            for other in possibilities)]
        if len(maximal) == 1:
            target = maximal[0].candidate.identity
            aliases[old.identity] = target
            containers.setdefault(target, []).append(fragment)
    retained = []
    for parent in records:
        identity = parent.candidate.identity
        if identity in aliases:
            continue
        absorbed = containers.get(identity, ())
        evidence = dict(parent.control_evidence)
        children = set(parent.candidate.child_identities)
        proofs = []
        parent_slots = proved[identity][1] if absorbed else {}
        for fragment in absorbed:
            old = fragment.candidate
            children.update(old.child_identities)
            proofs.append({
                "proof": "current-ast-exact-containing-source-review-window",
                "source_identity": canonical_identity_record(old.identity),
                "target_identity": canonical_identity_record(identity),
                "source_original": old.original, "source_kind": fragment.source_kind,
                "source_fingerprint": old.source_fingerprint, "window_sha256": old.window_sha256,
                "token_map_by_ast_pointer": [{"source_pointer": slot.absolute_pointer, "before": slot.token,
                                               "after": parent_slots[slot.absolute_pointer].token} for slot in old.slots],
                "runtime_publication_claim": False,
            })
        if proofs:
            evidence["source_window_absorptions"] = proofs
        # An ancestor's existing edge names the canonical containing view,
        # never an alias that no longer has a distinct capture evaluation.
        children = {aliases.get(child, child) for child in children} - {identity}
        retained.append(replace(parent, candidate=replace(parent.candidate, child_identities=tuple(sorted(
            children, key=lambda child: (child.document_id, child.source_pointer, child.window, child.execution_path)))),
            control_evidence=evidence))
    return retained, aliases


def build_body_candidate_graph(
    static_discovery: object,
    conditional_coverage: object,
    building_block_coverage: object,
    branch_discovery: object,
    *,
    source_tree_sha256: str,
    source_documents: Mapping[str, object] | None = None,
    translation_paths: Sequence[str] | None = None,
    source_facts: object | None = None,
    excluded_identities: frozenset[BodyWindowIdentity] = frozenset(),
) -> BodyCandidateGraph:
    if not isinstance(source_tree_sha256, str) or not _HEX64.fullmatch(source_tree_sha256):
        raise ValueError("source_tree_sha256 must be a SHA-256 digest")
    sources = (("static", static_discovery, ("candidates",)), ("conditional", conditional_coverage, ("candidates",)), ("building-block", building_block_coverage, ("definition_templates", "opaque_definition_templates", "nested_review_templates", "candidates")), ("branch", branch_discovery, ("candidates", "candidate_rows")))
    records: list[BodyCandidateRecord] = []
    seen: dict[BodyWindowIdentity, BodyCandidateRecord] = {}
    record_index: dict[BodyWindowIdentity, int] = {}
    filtered_identities: set[BodyWindowIdentity] = set()
    source_fact_windows = (
        _source_fact_window_index(source_facts)
        if source_facts is not None
        else None
    )
    # Keep every candidate that claims a slot pointer until child edges are
    # indexed below.  A parent window and its explicitly named child may share
    # a leaf slot (the child is a reified view of the parent's nested branch),
    # while unrelated candidates must fail closed.
    slot_owners: dict[tuple[str, str], list[BodyWindowIdentity]] = {}
    counts: dict[str, int] = {kind: 0 for kind in _KINDS}
    branch_inventory = len(_items(branch_discovery, "inventory_only"))
    for kind, discovery, names in sources:
        raw_items = _items(discovery, *names)
        if kind == "conditional":
            classifications = _items(conditional_coverage, "classifications")
            classifications_by_identity: dict[BodyWindowIdentity, object] | None = {}
            for classification in classifications:
                classification_identity = _get(classification, "identity")
                # Custom equality/hash contracts must retain the old ordered
                # comparison path instead of being silently discarded.
                if type(classification_identity) is not BodyWindowIdentity:
                    classifications_by_identity = None
                    break
                classifications_by_identity.setdefault(classification_identity, classification)
        if kind == "building-block":
            # ``_items`` is intentionally first-field-wins for the ordinary
            # classifiers, but BB coverage exposes pure and explicit opaque
            # definitions as two independent source-only streams.
            raw_items = (
                _items(discovery, "definition_templates")
                + _items(discovery, "opaque_definition_templates")
                + _items(discovery, "nested_review_templates")
                + _items(discovery, "render_window_templates")
            )
        for raw in raw_items:
            legacy = None
            evidence: Mapping[str, object] = {}
            if kind == "branch" and not isinstance(raw, BodyTemplateCandidate):
                candidate, legacy, evidence = _branch_to_common(raw, source_tree_sha256)
            elif isinstance(raw, BodyTemplateCandidate):
                candidate = raw
            else:
                identity = _raw_identity(raw)
                if identity is not None and identity not in seen:
                    filtered_identities.add(identity)
                continue
            if candidate.identity in excluded_identities:
                filtered_identities.add(candidate.identity)
                continue
            if source_fact_windows is not None:
                candidate = _project_candidate_to_source_fact(
                    candidate,
                    source_fact_windows,
                    allow_path_projection=(kind == "branch"),
                )
            if source_documents is not None and kind == "branch":
                candidate = _align_branch_execution_identity(candidate, seen)
            identity_validation = validate_body_candidate(candidate)
            if not identity_validation.ok:
                codes = ",".join(conflict.code for conflict in identity_validation.conflicts)
                raise ValueError(f"candidate identity conflict: {codes or 'invalid'}")
            # The candidate model enforces these invariants for normal
            # producers.  Keep the graph boundary defensive for serialized or
            # test doubles so a no-slot/control record cannot become a root.
            if not _get(candidate, "slots", ()) or _is_control_candidate(candidate):
                if candidate.identity not in seen:
                    filtered_identities.add(candidate.identity)
                continue
            if candidate.source_tree_sha256 != source_tree_sha256:
                raise ValueError("source tree digest drift")
            from .body_source_guards import validate_body_source_guards
            validate_body_source_guards(candidate, source_documents)
            if (
                source_documents is None
                and kind == "branch"
                and _branch_is_redundant_projection(candidate, seen)
            ):
                filtered_identities.add(candidate.identity)
                continue
            if source_documents is not None and kind == "branch":
                if _branch_is_redundant_fixed_prefix(candidate, seen, source_documents):
                    filtered_identities.add(candidate.identity)
                    continue
                if _branch_is_redundant_overlap(candidate, seen, source_documents):
                    filtered_identities.add(candidate.identity)
                    continue
                # A branch view which flattened a nested subtree without
                # carrying its child proof cannot become a root.  Keep the
                # source occurrence available to the conditional/nested
                # producer, while treating this lossy branch view as filtered
                # evidence instead of manufacturing direct leaves.
                if _source_requires_child_membership(candidate, source_documents) and not candidate.child_identities:
                    filtered_identities.add(candidate.identity)
                    continue
                try:
                    candidate = _canonicalize_candidate(candidate, source_documents)
                except ValueError as exc:
                    # A branch row with no direct dynamic node, a control
                    # barrier, or an unknown mapping is not a template root.
                    # Keep its identity in the filtered set and let a more
                    # authoritative producer (if any) supply the root.
                    if (
                        "no dynamic node" in str(exc)
                        or "unsupported node" in str(exc)
                        or "unbound non-literal" in str(exc)
                        or "membership proof missing" in str(exc)
                    ):
                        filtered_identities.add(candidate.identity)
                        continue
                    raise
            existing = seen.get(candidate.identity)
            if existing is not None:
                if _can_merge_duplicate(existing, kind, candidate):
                    merged = _merge_review_candidates(
                        existing.candidate,
                        candidate,
                        source_documents=source_documents,
                    )
                    # Branch rows carry the exact window/legacy proof consumed
                    # by the registry bridge.  If branch is the second view,
                    # promote the merged record's classifier attribution and
                    # retain its evidence; the occurrence remains one row.
                    if (
                        kind == "branch" and existing.source_kind == "conditional"
                    ) or (
                        kind == "conditional" and existing.source_kind == "static"
                    ):
                        merged_record = replace(
                            existing,
                            candidate=merged,
                            source_kind=kind,
                            legacy_identity=legacy or existing.legacy_identity,
                            control_evidence=evidence or existing.control_evidence,
                        )
                    else:
                        merged_record = replace(existing, candidate=merged)
                    seen[candidate.identity] = merged_record
                    records[record_index[candidate.identity]] = merged_record
                    continue
                raise ValueError(f"duplicate body candidate identity: {canonical_identity_record(candidate.identity)}")
            filtered_identities.discard(candidate.identity)
            for slot in candidate.slots:
                slot_owners.setdefault((candidate.identity.document_id, slot.absolute_pointer), []).append(candidate.identity)
            if kind == "conditional":
                if classifications_by_identity is not None:
                    classification = classifications_by_identity.get(candidate.identity)
                    evidence = _get(classification, "control_evidence", {}) or {}
                else:
                    for classification in classifications:
                        if _get(classification, "identity") == candidate.identity:
                            evidence = _get(classification, "control_evidence", {}) or {}
                            break
            if source_fact_windows is not None:
                source_ordinal = candidate.source_ordinal
            elif source_documents is not None:
                document = source_documents.get(candidate.identity.document_id)
                if document is None:
                    raise ValueError(f"source document is missing: {candidate.identity.document_id}")
                source_ordinal = source_window_ordinal(document, candidate.identity.source_pointer, candidate.identity.window)
                candidate = replace(candidate, source_ordinal=source_ordinal)
            else:
                source_ordinal = candidate.source_ordinal
            seen[candidate.identity] = BodyCandidateRecord(candidate, kind, "source-only", legacy, evidence, source_ordinal)
            record_index[candidate.identity] = len(records)
            records.append(seen[candidate.identity])
            counts[kind] += 1
    records, source_window_aliases = _absorb_same_list_review_fragments(records, source_documents)
    slot_owners = {}
    counts = dict.fromkeys(_KINDS, 0)
    for record in records:
        counts[record.source_kind] += 1
        for slot in record.candidate.slots:
            slot_owners.setdefault((record.candidate.identity.document_id, slot.absolute_pointer), []).append(record.candidate.identity)
    by_identity = {r.candidate.identity: r for r in records}
    filtered_children = {
        child
        for record in records
        for child in record.candidate.child_identities
        if child in filtered_identities
    }
    children = {
        r.candidate.identity: {
            child for child in r.candidate.child_identities
            if child not in filtered_identities
        }
        for r in records
    }
    for identity, child_ids in children.items():
        for child in child_ids:
            if child not in by_identity:
                raise ImportValidationError("candidate child identity is missing")
            parent = by_identity[identity]
            child_record = by_identity[child]
            if parent.candidate.identity.document_id != child_record.candidate.identity.document_id:
                raise ImportValidationError("candidate child identity document mismatch")
            if parent.candidate.relative_path != child_record.candidate.relative_path:
                raise ImportValidationError("candidate child identity route mismatch")
            if not _candidate_owns_child(parent, child_record):
                raise ImportValidationError("candidate child identity does not match source ancestry")

    source_lexical_joins = _join_source_review_lexical_children(
        by_identity, children, source_documents,
    )
    for proof in source_lexical_joins:
        parent = _raw_identity(proof["parent"])
        if parent not in by_identity:
            raise ImportValidationError("source review lexical proof parent is missing")
        evidence = dict(by_identity[parent].control_evidence)
        evidence["source_lexical_joins"] = (*evidence.get("source_lexical_joins", ()), proof)
        by_identity[parent] = replace(by_identity[parent], control_evidence=evidence)

    # A nested-layout adapter can expose all owned descendants on a parent,
    # while the generalized window adapter also materializes the intervening
    # parent.  Those are two views of one explicit source chain, not a second
    # owner for the grandchild.  Reduce only a redundant edge already proved
    # through another explicit, strictly nested child path.  Independent
    # owners, equal-pointer windows and inferred/fuzzy ancestry stay untouched
    # and still reach the multiple-parent checks below.
    explicit_children = {identity: frozenset(ids) for identity, ids in children.items()}
    for parent_identity, child_ids in children.items():
        parent_pointer = parent_identity.source_pointer
        for child_identity in tuple(child_ids):
            pending = [
                middle for middle in explicit_children[parent_identity]
                if middle != child_identity
                and parent_pointer != middle.source_pointer
                and _pointer_ancestor(parent_pointer, middle.source_pointer)
                and middle.source_pointer != child_identity.source_pointer
                and _pointer_ancestor(middle.source_pointer, child_identity.source_pointer)
            ]
            visited: set[BodyWindowIdentity] = set()
            while pending:
                middle = pending.pop()
                if middle in visited:
                    continue
                visited.add(middle)
                if child_identity in explicit_children[middle]:
                    child_ids.remove(child_identity)
                    break
                pending.extend(
                    descendant for descendant in explicit_children[middle]
                    if middle.source_pointer != descendant.source_pointer
                    and _pointer_ancestor(middle.source_pointer, descendant.source_pointer)
                    and descendant.source_pointer != child_identity.source_pointer
                    and _pointer_ancestor(descendant.source_pointer, child_identity.source_pointer)
                )

    # Validate explicit ownership first, then merge uniquely provable
    # cross-source edges with explicit edges.  Multiple distinct parents fail
    # closed except for a slot-proven shared leaf with explicit owner edges.
    incoming: dict[BodyWindowIdentity, list[BodyWindowIdentity]] = {identity: [] for identity in by_identity}
    for parent_identity, child_ids in children.items():
        for child_identity in child_ids:
            incoming[child_identity].append(parent_identity)
    # A shared leaf is the one intentional multi-owner shape.  The edge must
    # be explicit on every owner, the leaf must have no children of its own,
    # and every owner must prove the edge through an exact slot pointer.
    shared_leaves: set[BodyWindowIdentity] = set()
    for child_identity, parents in incoming.items():
        if len(parents) <= 1:
            continue
        child_record = by_identity[child_identity]
        explicit = all(child_identity in children[parent] for parent in parents)
        shared = (
            explicit
            and not children[child_identity]
            and all(_candidate_owns_child(by_identity[parent], child_record) for parent in parents)
        )
        if not shared:
            raise ValueError(
                "candidate has multiple parent edges: "
                f"{canonical_identity_record(child_identity)}"
            )
        shared_leaves.add(child_identity)
    def source_key(value: BodyWindowIdentity) -> tuple[object, ...]:
        ordinal = by_identity[value].source_ordinal
        return (0, ordinal) if ordinal else (1, _numeric_pointer(value.source_pointer))

    ordered_identities = tuple(sorted(by_identity, key=lambda value: (
        value.document_id, source_key(value), value.window,
        value.execution_path, by_identity[value].source_kind,
    )))
    # An implicit edge can only connect a conditional child whose source
    # pointer is exactly ``parent_pointer/<index>/{then,otherwise}`` to the
    # candidate at ``parent_pointer``.  Index parent candidates by their
    # document and decoded pointer tokens so each child probes the one exact
    # ancestor bucket.  Bucket values retain ordered_identities order, which
    # keeps ambiguous-parent diagnostics and the selected parent stable.
    implicit_parent_index: dict[tuple[str, tuple[str, ...]], list[BodyWindowIdentity]] = {}
    for parent_identity in ordered_identities:
        parent_record = by_identity[parent_identity]
        if parent_record.source_kind not in {"branch", "conditional"}:
            continue
        key = (parent_identity.document_id, _pointer_tokens(parent_identity.source_pointer))
        implicit_parent_index.setdefault(key, []).append(parent_identity)
    for child_identity in ordered_identities:
        child_record = by_identity[child_identity]
        child_tokens = _pointer_tokens(child_identity.source_pointer)
        parent_bucket = (
            implicit_parent_index.get(
                (child_identity.document_id, child_tokens[:-2]),
                (),
            )
            if child_record.source_kind == "conditional" and len(child_tokens) >= 2
            else ()
        )
        candidates = [
            parent_identity
            for parent_identity in parent_bucket
            if parent_identity != child_identity
            and _implicit_parent(by_identity[parent_identity], child_record)
        ]
        explicit_parents = set(incoming[child_identity])
        all_parents = explicit_parents | set(candidates)
        if len(all_parents) > 1:
            # Multiple inferred parents are ambiguous even when the source
            # pointers happen to share a prefix.  A shared leaf is accepted
            # only when every owner edge was already explicit above.
            if not (child_identity in shared_leaves and not candidates):
                raise ValueError(
                    "candidate has multiple parent edges: "
                    f"{canonical_identity_record(child_identity)}"
                )
        if candidates:
            parent_identity = candidates[0]
            if parent_identity in explicit_parents:
                continue
            children[parent_identity].add(child_identity)
            incoming[child_identity].append(parent_identity)

    def _is_descendant(ancestor: BodyWindowIdentity, descendant: BodyWindowIdentity) -> bool:
        """Return whether an explicit child edge path links two candidates."""
        pending = list(children.get(ancestor, ()))
        visited: set[BodyWindowIdentity] = set()
        while pending:
            current = pending.pop()
            if current in visited:
                continue
            if current == descendant:
                return True
            visited.add(current)
            pending.extend(children.get(current, ()))
        return False

    ownership_conflicts: list[Mapping[str, object]] = []
    for (document_id, pointer), owners in slot_owners.items():
        if len(owners) < 2:
            continue
        for pos, left in enumerate(owners):
            for right in owners[pos + 1 :]:
                shared_edge = any(
                    leaf in shared_leaves
                    for leaf in set(children.get(left, ())) & set(children.get(right, ()))
                )
                if (
                    not _is_descendant(left, right)
                    and not _is_descendant(right, left)
                    and not shared_edge
                ):
                    ownership_conflicts.append({
                        "kind": "absolute-slot-ownership", "document_id": document_id, "source_pointer": pointer,
                        "left": canonical_identity_record(left), "right": canonical_identity_record(right),
                        "left_slot_signature": next(_slot_signature(slot) for slot in by_identity[left].candidate.slots if slot.absolute_pointer == pointer),
                        "right_slot_signature": next(_slot_signature(slot) for slot in by_identity[right].candidate.slots if slot.absolute_pointer == pointer),
                        "message": "absolute slot ownership conflict: "
                        f"{document_id}:{pointer} ({canonical_identity_record(left)} vs {canonical_identity_record(right)})",
                    })
    # Overlapping windows on the same source list are ambiguous unless the
    # parent explicitly names the child in its frozen child_identities field.
    identities = list(by_identity)
    window_buckets: dict[tuple[str, str], list[BodyWindowIdentity]] = {}
    window_positions: dict[BodyWindowIdentity, int] = {}
    for identity in identities:
        bucket = window_buckets.setdefault((identity.document_id, identity.source_pointer), [])
        window_positions[identity] = len(bucket)
        bucket.append(identity)
    # Preserve the original left/right diagnostic order, but unrelated source
    # occurrences cannot overlap and must not enter the pairwise gate.
    for left in identities:
        window_bucket = window_buckets[(left.document_id, left.source_pointer)]
        for right in window_bucket[window_positions[left] + 1 :]:
            if left.window[0] < right.window[1] and right.window[0] < left.window[1]:
                if right not in children[left] and left not in children[right]:
                    # Conditional discovery intentionally emits overlapping
                    # windows for independent nested source branches. Their
                    # direct slot identities and execution paths are checked
                    # separately; requiring a parent edge here would reject
                    # valid siblings such as buy_potion/intro.  Generic
                    # classifier windows retain the strict fail-closed gate.
                    if (
                        by_identity[left].source_kind == "conditional"
                        and by_identity[right].source_kind == "conditional"
                    ):
                        continue
                    # A branch audit can legitimately cover a larger or
                    # shifted source window than the conditional projection.
                    # These are separate source occurrences until exact slot
                    # ownership proves otherwise; do not invent a parent edge
                    # merely because their list ranges overlap.
                    overlap_kinds = {
                        by_identity[left].source_kind,
                        by_identity[right].source_kind,
                    }
                    if "branch" in overlap_kinds and overlap_kinds <= {
                        "branch", "conditional", "building-block"
                    }:
                        continue
                    ownership_conflicts.append({
                        "kind": "overlapping-body-window", "left": canonical_identity_record(left), "right": canonical_identity_record(right),
                        "left_source_kind": by_identity[left].source_kind, "right_source_kind": by_identity[right].source_kind,
                        "message": "overlapping body windows require explicit parent child_identities: "
                        f"{canonical_identity_record(left)} ({by_identity[left].source_kind}) vs "
                        f"{canonical_identity_record(right)} ({by_identity[right].source_kind})",
                    })

    if ownership_conflicts:
        raise BodyCandidateGraphConflict(tuple(ownership_conflicts))

    # A declared child that was filtered as control/no-slot evidence is not an
    # absent edge: silently dropping it would make the ownership graph appear
    # closed.  Run this closure check after the existing ownership diagnostics
    # so ambiguous slot conflicts retain their more specific error.
    # Source-backed joins may intentionally filter a lossy branch projection
    # while retaining the canonical same-file occurrence; those joins are
    # closed by the source-derived overlap/ownership checks above.  Without
    # source documents there is no such closure fact, so an explicit filtered
    # child must fail closed.
    if filtered_children and source_documents is None:
        raise ImportValidationError("candidate child identity was filtered")

    # Materialize the resolved edge set into fresh candidate values for
    # reporting and downstream consumers.  BodyTemplateCandidate is frozen,
    # so replacing the value preserves caller-owned inputs while exposing both
    # explicit and inferred child identities in deterministic order.
    def _identity_key(identity: BodyWindowIdentity) -> tuple[object, ...]:
        return (
            identity.document_id,
            source_key(identity),
            identity.window,
            identity.execution_path,
        )

    resolved_by_identity: dict[BodyWindowIdentity, BodyCandidateRecord] = {}
    for identity, record in by_identity.items():
        resolved_children = tuple(sorted(children.get(identity, ()), key=_identity_key))
        if resolved_children != record.candidate.child_identities:
            resolved_candidate = replace(record.candidate, child_identities=resolved_children)
            record = replace(record, candidate=resolved_candidate)
        resolved_by_identity[identity] = record
    by_identity = resolved_by_identity
    records = [by_identity[record.candidate.identity] for record in records]

    summaries: dict[str, object] = {
        "records": len(records),
        "source_window_absorptions": len(source_window_aliases),
        "source_lexical_joins": len(source_lexical_joins),
        **counts,
        "branch_inventory_only": branch_inventory,
        # This graph is authoritative for source-only candidates.  Keep all
        # publication/runtime counters explicit so strict report schemas do
        # not have to infer zero values from missing keys.
        "publication_rows": 0,
        "body_publication_rows": 0,
        "runtime_layouts": 0,
        "runtime_runnable": 0,
        "emitted": 0,
    }
    summaries["conditional_probes"] = len(_items(conditional_coverage, "probe_inventory"))
    summaries["conditional_barriers"] = len(_items(conditional_coverage, "barrier_inventory"))
    summaries["building_block_invocations"] = len(_items(building_block_coverage, "invocations"))
    summaries["building_block_occurrences"] = len(_items(building_block_coverage, "occurrences"))
    summaries["building_block_unique_occurrences"] = int(
        _get(
            building_block_coverage,
            "unique_occurrence_count",
            len({
                (_get(x, "document_id"), _get(x, "definition_pointer"), _get(x, "occurrence_pointer"), _get(x, "occurrence_kind"))
                for x in _items(building_block_coverage, "occurrences")
            }),
        )
    )
    # Preserve classifier-native counters as sidecar summary values when available.
    summaries["building_block_invocation_count"] = int(_get(building_block_coverage, "invocation_count", summaries["building_block_invocations"]))
    summaries["building_block_occurrence_count"] = int(_get(building_block_coverage, "occurrence_count", summaries["building_block_occurrences"]))
    summaries["building_block_unique_occurrence_count"] = int(_get(building_block_coverage, "unique_occurrence_count", summaries["building_block_unique_occurrences"]))
    summaries["building_block_evaluate_count"] = int(_get(building_block_coverage, "evaluate_count", 1))
    raw_classifications = _get(building_block_coverage, "classifications", {})
    summaries["building_block_classifications"] = dict(raw_classifications) if isinstance(raw_classifications, Mapping) else {}
    summaries["branch_safe"] = _get(branch_discovery, "source_safe_count", len(_items(branch_discovery, "candidates")))
    summaries["branch_barrier"] = _get(branch_discovery, "barrier_count", len(_items(_get(branch_discovery, "audit", {}), "barriers")))
    frozen_records = tuple(records)
    return BodyCandidateGraph(
        frozen_records,
        summaries,
        _build_sequence_view(frozen_records, source_documents, translation_paths),
    )


__all__ = (
    "BodyCandidateRecord",
    "BodyCandidateSequenceView",
    "BodyCandidateGraph",
    "build_body_candidate_graph",
)
