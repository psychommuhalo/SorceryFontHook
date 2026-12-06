"""Exhaustive, source-only coverage graph for body BuildingBlock nodes.

The graph deliberately separates unique definitions from invocation bindings and
dynamic occurrences.  No Ink expression is evaluated and no runtime layout is
produced; every direct body invocation remains probe-required.
"""
from __future__ import annotations

import json
import re
from collections import Counter
from copy import deepcopy
from dataclasses import dataclass, field, replace
from typing import Any, Mapping, Sequence

from packages.packager.ast_schema import (
    BARRIER_KEYS,
    PURE_EXPRESSION_FUNCS as _PURE_FUNCS,
    is_condition_node,
    is_nullable_node,
    is_read_only_expr,
    is_render_node as _render,
    pure_return_body as _pure_return_body,
    slot_token_name,
    slot_token_name as body_visible_slot_name,
)
from packages.packager.primitives import _canonical_sha256 as _sha, child_pointer as _child
from .body_boundary_templates import (
    BodySlot,
    BodyTemplateCandidate,
    BodyWindowIdentity,
    is_body_sentence_boundary,
)
from packages.packager.structured_templates import disambiguate_condition_token_names
from packages.packager.primitives import ImportValidationError, SourceDocumentDigestCache, _pointer_tokens, canonical_pointer as _pointer_for_tokens, resolve_pointer
from packages.packager.structured_templates import (
    _representative,
    canonical_structure_fingerprint,
    discover_templates,
)

_HARD = BARRIER_KEYS - {"get", "func"}


def _empty_params(value: object) -> bool:
    return value is None or value == {} or value == []


def _condition(value: object) -> bool:
    # A predicate is an expression object, never a bare list/scalar.  Keeping
    # this shape check at the boundary makes malformed conditions fail closed
    # in both safety analysis and candidate extraction.
    return is_condition_node(value) and isinstance(value["condition"], Mapping)




def _pure_return_definition(name: str, blocks: Mapping[str, object], visiting: set[str] | None = None) -> bool:
    return is_read_only_expr({"buildingBlock": name}, blocks, visiting, mode="definition")




@dataclass(frozen=True)
class BuildingBlockDefinitionNode:
    document_id: str
    target: str
    definition_pointer: str
    definition_content_sha256: str
    definition_structure_fingerprint: str
    safety: str
    reason_codes: tuple[str, ...] = ()
    dependency_targets: tuple[str, ...] = ()


@dataclass(frozen=True)
class BuildingBlockInvocationBinding:
    identity: BodyWindowIdentity
    target: str
    disposition: str
    source_safe: bool
    runtime_probe_required: bool
    target_digest: str
    params_digest: str
    invocation_digest: str
    closure: tuple[Mapping[str, object], ...] = ()
    record_mismatches: tuple[str, ...] = ()
    reported_closure: tuple[Mapping[str, object], ...] = ()


@dataclass(frozen=True)
class BuildingBlockOccurrenceBinding:
    document_id: str
    target: str
    definition_pointer: str
    occurrence_pointer: str
    occurrence_kind: str
    occurrence_path: str
    source_dynamic: bool = True
    invocation_identity: BodyWindowIdentity | None = None
    invocation_carrier: str = ""
    definition_node: BuildingBlockDefinitionNode | None = None


@dataclass(frozen=True)
class BuildingBlockBodyCoverage:
    definitions: tuple[BuildingBlockDefinitionNode, ...]
    invocations: tuple[BuildingBlockInvocationBinding, ...]
    occurrences: tuple[BuildingBlockOccurrenceBinding, ...]
    classifications: Mapping[str, int]
    definition_templates: tuple[BodyTemplateCandidate, ...] = ()
    source_tree_sha256: str = ""
    evaluate_count: int = 1
    classification_counts: Mapping[str, int] = field(default_factory=dict)
    # Explicit source-only opaque templates are kept separate from the legacy
    # pure-definition candidates.  This lets the candidate graph opt in to a
    # reviewed opaque BB without making ordinary source-safe counts lie.
    opaque_definition_templates: tuple[BodyTemplateCandidate, ...] = ()
    # Pure multi-render windows found below a branch/render alternative are a
    # separate review stream.  They are source-only drafts even when the
    # enclosing definition or stitch is otherwise runtime-safe.
    nested_review_templates: tuple[BodyTemplateCandidate, ...] = ()
    # Render windows emitted by the body inventory when a stitch contains one
    # or more opaque BuildingBlock invocations alongside visible text.  These
    # are review-only roots, distinct from definition templates: the source
    # pointer is the containing stitch window. Direct BB invocations remain
    # exact-pointer slots; nested calls have independent provenance inside
    # their captured dynamic slot, never extra parent slots. Keeping this stream
    # separate prevents it from entering the runtime-safe definition set.
    render_window_templates: tuple[BodyTemplateCandidate, ...] = ()
    # Exhaustive source-only accounting of definition render windows.  This
    # does not change invocation admission or the runtime layout contract.
    definition_window_audit: tuple[Mapping[str, object], ...] = ()
    # All source BB calls, including non-rendering predicate/parameter/effect
    # calls. Inventory invocation admission is intentionally a narrower set.
    source_invocation_audit: tuple[Mapping[str, object], ...] = ()

    @property
    def definition_count(self) -> int:
        return len(self.definitions)

    @property
    def invocation_count(self) -> int:
        return len(self.invocations)

    @property
    def occurrence_count(self) -> int:
        return len(self.occurrences)

    @property
    def unsafe_definition_count(self) -> int:
        return sum(item.safety != "source-safe" for item in self.definitions)

    @property
    def occurrence_counts(self) -> dict[str, int]:
        counts = Counter(item.occurrence_kind for item in self.occurrences)
        return {name: counts.get(name, 0) for name in ("condition", "cycle", "sequence")}

    @property
    def unique_occurrences(self) -> tuple[BuildingBlockOccurrenceBinding, ...]:
        seen: set[tuple[str, str, str, str]] = set()
        result: list[BuildingBlockOccurrenceBinding] = []
        for item in self.occurrences:
            key = (item.document_id, item.definition_pointer, item.occurrence_pointer, item.occurrence_kind)
            if key not in seen:
                seen.add(key); result.append(item)
        return tuple(result)

    @property
    def unique_occurrence_count(self) -> int:
        return len(self.unique_occurrences)

    @property
    def unique_occurrence_counts(self) -> dict[str, int]:
        counts = Counter(item.occurrence_kind for item in self.unique_occurrences)
        return {name: counts.get(name, 0) for name in ("condition", "cycle", "sequence")}

    @property
    def random_occurrence_count(self) -> int:
        return sum(item.occurrence_kind == "random" for item in self.occurrences)

    @property
    def occurrence_kind_counts(self) -> dict[str, int]:
        counts = Counter(item.occurrence_kind for item in self.occurrences)
        return {name: counts.get(name, 0) for name in ("condition", "cycle", "sequence", "random")}

    def to_dict(self) -> dict[str, object]:
        return {
            "schema": "sorcery-building-block-body-coverage/v1",
            "source_tree_sha256": self.source_tree_sha256,
            "evaluate_count": self.evaluate_count,
            "definition_window_audit": list(self.definition_window_audit),
            "source_invocation_audit": list(self.source_invocation_audit),
            "classification_counts": dict(self.classification_counts),
            "definitions": [item.__dict__ for item in self.definitions],
            "invocations": [
                {**{key: value for key, value in item.__dict__.items() if key != "identity"}, "identity": item.identity.canonical_record, "closure": list(item.closure)}
                for item in self.invocations
            ],
            "occurrences": [
                {**{key: value for key, value in item.__dict__.items() if key not in {"invocation_identity", "definition_node"}},
                 "invocation_identity": item.invocation_identity.canonical_record if item.invocation_identity else None,
                 "definition_node": item.definition_node.__dict__ if item.definition_node else None}
                for item in self.occurrences
            ],
            "unique_occurrence_counts": self.unique_occurrence_counts,
            "random_occurrence_count": self.random_occurrence_count,
            "occurrence_kind_counts": self.occurrence_kind_counts,
            "definition_templates": [
                {**{key: value for key, value in item.__dict__.items() if key not in {"identity", "slots", "child_identities"}}, "identity": item.identity.canonical_record,
                 "slots": [slot.__dict__ for slot in item.slots],
                 "child_identities": [identity.canonical_record for identity in item.child_identities],
                 "source_only_flags": item.source_only_flags}
                for item in self.definition_templates
            ],
            "opaque_definition_templates": [
                {**{key: value for key, value in item.__dict__.items() if key not in {"identity", "slots", "child_identities"}}, "identity": item.identity.canonical_record,
                 "slots": [slot.__dict__ for slot in item.slots],
                 "child_identities": [identity.canonical_record for identity in item.child_identities],
                 "source_only_flags": item.source_only_flags}
                for item in self.opaque_definition_templates
            ],
            "nested_review_templates": [
                {**{key: value for key, value in item.__dict__.items() if key not in {"identity", "slots", "child_identities"}}, "identity": item.identity.canonical_record,
                 "slots": [slot.__dict__ for slot in item.slots],
                 "child_identities": [identity.canonical_record for identity in item.child_identities],
                 "source_only_flags": item.source_only_flags}
                for item in self.nested_review_templates
            ],
            "render_window_templates": [
                {**{key: value for key, value in item.__dict__.items() if key not in {"identity", "slots", "child_identities"}}, "identity": item.identity.canonical_record,
                 "slots": [slot.__dict__ for slot in item.slots],
                 "child_identities": [identity.canonical_record for identity in item.child_identities],
                 "source_only_flags": item.source_only_flags}
                for item in self.render_window_templates
            ],
        }


def _definition_body(definition: object) -> object:
    if isinstance(definition, list) and len(definition) == 1 and isinstance(definition[0], Mapping) and set(definition[0]) == {"return"}:
        return definition[0]["return"]
    return definition


def _analyse_definition(name: str, blocks: Mapping[str, object], visiting: set[str], deps: set[str], reasons: set[str]) -> bool:
    if name in visiting:
        reasons.add("building-block-recursive")
        return False
    if name not in blocks:
        reasons.add("building-block-missing-or-unknown")
        return False
    visiting = visiting | {name}
    value = _definition_body(blocks[name])

    def visit(node: object, *, predicate_context: bool = False) -> bool:
        if isinstance(node, str) or node is None or isinstance(node, (int, float, bool)):
            return True
        if isinstance(node, list):
            return all(visit(item, predicate_context=predicate_context) for item in node)
        if not isinstance(node, Mapping):
            reasons.add("building-block-non-render-context"); return False
        if set(node) & _HARD:
            reasons.add("building-block-effect-or-expression"); return False
        if "buildingBlock" in node:
            target = node.get("buildingBlock")
            if not isinstance(target, str) or not set(node).issubset({"buildingBlock", "params"}):
                reasons.add("building-block-unknown-invocation"); return False
            deps.add(target)
            params = node.get("params", {})
            # Predicate argument bindings are read-only and may be non-empty;
            # regular render invocations with parameters remain barriers.
            predicate_call = predicate_context and _pure_return_definition(target, blocks)
            ok = _analyse_definition(target, blocks, visiting, deps, reasons)
            if not _empty_params(params) and not (predicate_call and isinstance(params, Mapping) and all(is_read_only_expr(arg, blocks, visiting, mode="body") for arg in params.values())):
                reasons.add("building-block-nonempty-params")
                ok = False
            return ok
        if _condition(node):
            if not is_read_only_expr(node["condition"], blocks, mode="body"):
                reasons.add("building-block-non-read-only-condition"); return False
            # Conditions are part of the closure: predicate dependencies are
            # otherwise easy to omit when only branch bodies are traversed.
            condition_ok = visit(node["condition"], predicate_context=True)
            ok = visit(node["then"], predicate_context=predicate_context) and condition_ok
            if "otherwise" in node: ok = visit(node["otherwise"], predicate_context=predicate_context) and ok
            reasons.add("building-block-runtime-condition")
            return ok
        dynamic = _render(node)
        if dynamic is not None:
            reasons.add("building-block-runtime-alternative")
            return all(visit(item, predicate_context=predicate_context) for item in node[dynamic])
        if "func" in node:
            if not (set(node).issubset({"func", "params"}) and isinstance(node.get("func"), str) and node["func"] in _PURE_FUNCS):
                reasons.add("building-block-unknown-definition"); return False
            params = node.get("params", [])
            return all(visit(item, predicate_context=True) for item in params.values()) if isinstance(params, Mapping) else all(visit(item, predicate_context=True) for item in params) if isinstance(params, list) else False
        if set(node) == {"get"}:
            return visit(node["get"], predicate_context=True)
        reasons.add("building-block-unknown-definition"); return False

    return visit(value)


def _occurrences(document_id: str, target: str, definition_pointer: str, value: object, out: list[BuildingBlockOccurrenceBinding], *, invocation: BodyWindowIdentity, definition_node: BuildingBlockDefinitionNode, path: str = "root", current_pointer: str | None = None) -> None:
    if current_pointer is None:
        current_pointer = definition_pointer
    if isinstance(value, list):
        for index, item in enumerate(value):
            _occurrences(document_id, target, definition_pointer, item, out, invocation=invocation, definition_node=definition_node, path=f"{path}/{index}", current_pointer=_child(current_pointer, index))
        return
    if not isinstance(value, Mapping):
        return
    if _condition(value):
        out.append(BuildingBlockOccurrenceBinding(document_id, target, definition_pointer, current_pointer, "condition", path, invocation_identity=invocation, invocation_carrier=target, definition_node=definition_node))
        _occurrences(document_id, target, definition_pointer, value["condition"], out, invocation=invocation, definition_node=definition_node, path=f"{path}/condition", current_pointer=_child(current_pointer, "condition"))
        _occurrences(document_id, target, definition_pointer, value["then"], out, invocation=invocation, definition_node=definition_node, path=f"{path}/then", current_pointer=_child(current_pointer, "then"))
        if "otherwise" in value: _occurrences(document_id, target, definition_pointer, value["otherwise"], out, invocation=invocation, definition_node=definition_node, path=f"{path}/otherwise", current_pointer=_child(current_pointer, "otherwise"))
    else:
        dynamic = _render(value)
        if dynamic is not None:
            if dynamic in {"cycle", "sequence", "random"}:
                out.append(BuildingBlockOccurrenceBinding(document_id, target, definition_pointer, current_pointer, dynamic, path, invocation_identity=invocation, invocation_carrier=target, definition_node=definition_node))
            for index, item in enumerate(value[dynamic]):
                _occurrences(document_id, target, definition_pointer, item, out, invocation=invocation, definition_node=definition_node, path=f"{path}/{dynamic}/{index}", current_pointer=_child(_child(current_pointer, dynamic), index))
        if "buildingBlock" in value:
            # Nested definitions are expanded from the invocation closure;
            # their argument payload is not a rendered occurrence.
            return
        # Predicate expressions can contain nested building blocks; traversing
        # every child keeps closure occurrence discovery faithful to source.
        for key, child in value.items():
            if key in {"condition", "then", "otherwise", dynamic}:
                continue
            if isinstance(child, (Mapping, list)):
                _occurrences(document_id, target, definition_pointer, child, out, invocation=invocation, definition_node=definition_node, path=f"{path}/{key}", current_pointer=_child(current_pointer, key))


def _body_representative(value: object) -> str:
    """Get a representative body phrase while preserving the shared naming rules.

    ``structured_templates._representative`` is authoritative for render AST
    nodes, but its condition predicate expects the older string predicate shape.
    Body conditions carry mapping predicates, so recurse through their selected
    branches and delegate all render leaves to the shared helper instead of
    maintaining a second render naming algorithm here.
    """
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        return "".join(_body_representative(item) for item in value)
    if isinstance(value, Mapping) and _condition(value):
        primary = _body_representative(value["then"])
        return primary or _body_representative(value.get("otherwise", ""))
    return _representative(value)


def _candidate(document_id: str, target: str, pointer: str, definition: object, source_tree_sha256: str) -> BodyTemplateCandidate | None:
    body = _definition_body(definition)
    if not isinstance(body, list) or not body:
        return None
    literal = any(isinstance(item, str) and item.strip() for item in body)
    def direct_dynamic(item: object) -> bool:
        return (
            _render(item) is not None
            or _condition(item)
            or (
                isinstance(item, Mapping)
                and set(item).issubset({"buildingBlock", "params"})
                and isinstance(item.get("buildingBlock"), str)
            )
        )

    direct = [item for item in body if direct_dynamic(item)]
    if not literal or not direct:
        return None
    slots: list[BodySlot] = []
    original_parts: list[str] = []
    expression_parts: list[str] = []
    body_pointer = pointer
    if isinstance(definition, list) and len(definition) == 1 and isinstance(definition[0], Mapping) and set(definition[0]) == {"return"}:
        body_pointer = _child(_child(pointer, 0), "return")
    for index, item in enumerate(body):
        if isinstance(item, str):
            original_parts.append(item)
            expression_parts.append(item)
            continue
        if not direct_dynamic(item):
            # A candidate can only be formed when every non-literal source item
            # has one authoritative direct slot.  Do not infer text for an
            # unmapped AST node.
            return None
        number = len(slots) + 1
        key = next(iter(item)) if isinstance(item, Mapping) else "dynamic"
        evidence = json.dumps(item, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
        nested_target = (
            item.get("buildingBlock")
            if isinstance(item, Mapping) and isinstance(item.get("buildingBlock"), str)
            else None
        )
        representative = nested_target or _body_representative(item)
        name = body_visible_slot_name(representative)
        token = f"⟦{name}:{number:02d}⟧"
        behavior = (
            f"buildingBlock: {nested_target}"
            if nested_target is not None
            else str(key)
        )
        slots.append(BodySlot(number, token, _child(body_pointer, index), behavior, False, evidence))
        original_parts.append(token)
        expression_parts.append(evidence)
    identity = BodyWindowIdentity(document_id, body_pointer, (0, len(body)), "root")
    expression = "".join(expression_parts)
    original = "".join(original_parts)
    return BodyTemplateCandidate(identity, "building-block-definition", "definition", document_id, f"Sorcery{document_id[-1]}/body.json", target, original, expression, canonical_structure_fingerprint(body), _sha(body), source_tree_sha256, tuple(slots))


def _opaque_definition_candidate(document_id: str, target: str, definition: object, source_tree_sha256: str) -> BodyTemplateCandidate | None:
    """Adapt the structured-template opaque API to the body candidate model.

    The body coverage analyser deliberately treats parameterized/effectful BBs
    as barriers.  A separately reviewed opaque invocation (currently the
    ``CapNth`` call in ``your_particular_picture``) can still expose the whole
    enclosing sentence for translation review.  The structured-template
    implementation owns token naming, fixed-text preservation and exact RFC6901
    binding; this adapter only carries its result into the body graph.
    """
    if not isinstance(definition, list) or not definition:
        return None
    invocation_pointer = None
    for index, item in enumerate(definition):
        if isinstance(item, Mapping) and item.get("buildingBlock") == "CapNth":
            invocation_pointer = _pointer_for_tokens(("buildingBlocks", target, str(index)))
            break
    if invocation_pointer is None:
        return None
    evidence = {
        "records": [{
            "boundary_kind": "render-window-barrier",
            "evidence_scope": "source-only",
            "runtime_probe_evidence_bound": False,
            "runtime_publication_claim": False,
            "publication": "review-only",
            "identity": {"building_blocks": [{"source_pointer": invocation_pointer, "target": "CapNth"}]},
        }]
    }
    document = {"buildingBlocks": {target: definition}}
    try:
        specs = discover_templates(
            f"Sorcery{document_id[-1]}/Sorcery{document_id[-1]}.csv.json",
            f"{document_id}-reference",
            document,
            opaque_building_block_evidence=evidence,
        )
    except (TypeError, ValueError):
        return None
    spec = next((item for item in specs if item.source_pointer == f"/buildingBlocks/{target}"), None)
    if spec is None:
        return None
    body = definition
    slots = tuple(
        BodySlot(slot.number, f"⟦{slot.name}:{slot.number:02d}⟧", slot.source_pointer, slot.behavior, slot.nullable, slot.source_expression)
        for slot in spec.slots
    )
    identity = BodyWindowIdentity(document_id, spec.source_pointer, (0, len(body)), "root")
    return BodyTemplateCandidate(
        identity,
        "building-block-definition",
        "definition",
        document_id,
        spec.relative_path,
        spec.key,
        spec.canonical_original,
        spec.full_source_sentence,
        canonical_structure_fingerprint(body),
        _sha(body),
        source_tree_sha256,
        slots,
    )


def _nested_review_candidate(
    document_id: str,
    spec: object,
    document: object,
    source_tree_sha256: str,
    child_identities: tuple[BodyWindowIdentity, ...] = (),
) -> BodyTemplateCandidate | None:
    """Adapt one exact structured-template pointer to the body graph.

    The structured discovery owns slot names and the fixed skeleton.  This
    adapter only re-resolves the pointer against the joined source and keeps
    the resulting body candidate permanently review-only; no AST is copied or
    evaluated a second time.
    """
    pointer = getattr(spec, "source_pointer", None)
    if not isinstance(pointer, str):
        return None
    try:
        source_window = resolve_pointer(document, pointer)
    except (TypeError, ValueError, KeyError, IndexError):
        return None
    if not isinstance(source_window, list) or not source_window:
        return None
    raw_slots = getattr(spec, "slots", ())
    slots = tuple(
        BodySlot(
            int(slot.number),
            f"⟦{slot.name}:{slot.number:02d}⟧",
            slot.source_pointer,
            slot.behavior,
            bool(slot.nullable),
            slot.source_expression or slot.representative,
        )
        for slot in raw_slots
    )
    if not slots:
        return None
    # A structured spec's local root is not an execution root when its exact
    # source list is under a condition/render alternative.  Reuse the existing
    # AST ancestry proof so this adapter and the conditional producer share one
    # occurrence identity; do not weaken the graph's absolute-slot gate.
    from .static_body_coverage import _execution_path

    execution_path = _execution_path(document, pointer)
    identity = BodyWindowIdentity(document_id, pointer, (0, len(source_window)), execution_path)
    return BodyTemplateCandidate(
        identity=identity,
        boundary_kind="nested-render-window",
        category="nested-review",
        owner=document_id,
        relative_path=str(getattr(spec, "relative_path", f"Sorcery{document_id[-1]}/body.json")),
        key=str(getattr(spec, "key", f"{document_id}.{pointer.strip('/').replace('/', '.') }.__nested_template__")),
        original=str(getattr(spec, "canonical_original", "")),
        source_expression=str(getattr(spec, "full_source_sentence", "")),
        source_fingerprint=canonical_structure_fingerprint(source_window),
        window_sha256=_sha(source_window),
        source_tree_sha256=source_tree_sha256,
        slots=slots,
        child_identities=child_identities,
    )


def _postpositive_building_block(node: object) -> tuple[str, str] | None:
    """Return the target and a stable display representative for one BB atom.

    Postpositive fragments are intentionally narrower than the general Ink
    renderer: a direct source list may contain literal strings, opaque
    BuildingBlock invocations, and read-only condition atoms.  The invocation
    itself is the exact dynamic atom; its parameter payload is never walked.
    """
    if not isinstance(node, Mapping) or "buildingBlock" not in node:
        return None
    if not set(node).issubset({"buildingBlock", "params"}):
        return None
    target = node.get("buildingBlock")
    if not isinstance(target, str) or not target:
        return None
    return target, target


def _postpositive_hidden_control(node: object) -> bool:
    """Recognize the one render-adjacent state operation we may skip.

    ``person`` sets the article mode before rendering branches such as
    ``the Chainmaker``.  The operation is an execution side effect, not text;
    exposing it as a leaf would let a translator move it (or accidentally
    translate it).  It is therefore accepted only in its exact, empty-argument
    form and omitted from the review skeleton.  This detector is source-only,
    so it never executes or relocates the operation.
    """
    if not isinstance(node, Mapping) or set(node) != {"doFuncs"}:
        return False
    calls = node.get("doFuncs")
    if not isinstance(calls, list) or len(calls) != 1:
        return False
    call = calls[0]
    if not isinstance(call, Mapping) or not set(call).issubset({"buildingBlock", "params"}):
        return False
    if call.get("buildingBlock") != "make_article_definite":
        return False
    return call.get("params", {}) == {}


def _postpositive_leading_control(node: object) -> bool:
    """Accept one render-adjacent parameter assignment as window prefix.

    This is intentionally structural: a single ``set`` whose value is a
    read-only ``get``.  Arbitrary effects, diverts, and unknown mappings remain
    barriers even when they happen to occur before visible branches.
    """
    calls: object
    if isinstance(node, Mapping) and set(node) == {"set"}:
        calls = [node]
    elif isinstance(node, Mapping) and set(node) == {"doFuncs"}:
        calls = node.get("doFuncs")
    else:
        return False
    if not isinstance(calls, list) or len(calls) != 1:
        return False
    call = calls[0]
    if not isinstance(call, Mapping) or set(call) != {"set"}:
        return False
    assignment = call.get("set")
    return (
        isinstance(assignment, list)
        and len(assignment) == 2
        and isinstance(assignment[0], str)
        and isinstance(assignment[1], Mapping)
        and set(assignment[1]) == {"get"}
        and isinstance(assignment[1]["get"], str)
    )


def _postpositive_render(node: object) -> str | None:
    """Return ``sequence``/``cycle`` only for literal-only alternatives.

    A render node is useful as a movable optional suffix only when every
    alternative is a pure text sequence.  In particular, no condition,
    BuildingBlock, tag, random choice, or effect can hide inside an
    alternative.  This keeps the slot bound to one exact render node and
    prevents a second evaluation or a final-string guess.
    """
    if not isinstance(node, Mapping) or len(node) != 1:
        return None
    kind = next(iter(node))
    if kind not in {"sequence", "cycle"} or not isinstance(node[kind], list) or not node[kind]:
        return None

    def pure_text(value: object) -> bool:
        if isinstance(value, str):
            return True
        return isinstance(value, list) and all(isinstance(item, str) for item in value)

    return kind if all(pure_text(item) for item in node[kind]) else None


def _postpositive_condition(node: object, blocks: Mapping[str, object]) -> bool:
    """Whether a condition atom has fully representable visible branches."""
    if not _condition(node):
        return False
    if not is_read_only_expr(node["condition"], blocks, mode="body"):
        return False
    if _postpositive_fragment_text(node["then"], blocks) is None:
        return False
    if "otherwise" in node and _postpositive_fragment_text(node["otherwise"], blocks) is None:
        return False
    return True


def _postpositive_condition_header(node: object, blocks: Mapping[str, object]) -> bool:
    """Recognize a readonly branch header for branch-local traversal.

    A containing condition may have an effectful or unknown sibling branch.
    That sibling blocks *its own* candidate, but must not hide a safe nested
    branch such as ``article + little girl + you met``.
    """
    return _condition(node) and is_read_only_expr(node["condition"], blocks, mode="body")


def _postpositive_fragment_text(value: object, blocks: Mapping[str, object]) -> str | None:
    """Render source evidence for a postpositive atom without evaluating it.

    ``None`` means that the fragment crosses a control/effect boundary.  An
    empty string is valid evidence and is deliberately kept distinct from an
    unsupported node so optional tails remain nullable.
    """
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        parts: list[str] = []
        for item in value:
            rendered = _postpositive_fragment_text(item, blocks)
            if rendered is None:
                return None
            parts.append(rendered)
        return "".join(parts)
    if _postpositive_hidden_control(value):
        return ""
    bb = _postpositive_building_block(value)
    if bb is not None:
        return "{BuildingBlock:" + bb[0] + "}"
    render = _postpositive_render(value)
    if render is not None:
        alternatives = value[render]
        return "{" + "|".join(_postpositive_fragment_text(item, blocks) or "∅" for item in alternatives) + "}"
    if _postpositive_condition_header(value, blocks):
        # Rendering validates the branches too. Calling _postpositive_condition
        # here rendered both branches before rendering them again, doubling
        # traversal at every nested condition.
        then = _postpositive_fragment_text(value["then"], blocks)
        if then is None:
            return None
        otherwise = _postpositive_fragment_text(value.get("otherwise", ""), blocks)
        if otherwise is None:
            return None
        return "{" + (then or "∅") + "|" + (otherwise or "∅") + "}"
    # Every other mapping, including render alternatives and all effectful or
    # unknown controls, is a hard boundary for this source-only detector.
    return None


def _postpositive_representative(node: object, blocks: Mapping[str, object]) -> str:
    if isinstance(node, str):
        return node
    if _postpositive_hidden_control(node):
        return ""
    bb = _postpositive_building_block(node)
    if bb is not None:
        return bb[1]
    render = _postpositive_render(node)
    if render is not None:
        return next(
            (
                text
                for item in node[render]
                for text in (_postpositive_fragment_text(item, blocks) or "",)
                if text
            ),
            "",
        )
    if _postpositive_condition(node, blocks):
        representative = _postpositive_representative(node["then"], blocks)
        return representative or _postpositive_representative(node.get("otherwise", ""), blocks)
    if isinstance(node, list):
        return "".join(_postpositive_representative(item, blocks) for item in node)
    return ""


def _postpositive_nullable(node: object, blocks: Mapping[str, object]) -> bool:
    return is_nullable_node(node, condition=lambda value: _postpositive_condition(value, blocks))


def _postpositive_candidate(
    document_id: str,
    target: str,
    pointer: str,
    fragment: object,
    blocks: Mapping[str, object],
    source_tree_sha256: str,
    *, source_document: Mapping[str, object] | None = None, document_digest_cache: SourceDocumentDigestCache | None = None,
) -> BodyTemplateCandidate | None:
    """Build one review-only skeleton for a branch fragment.

    The skeleton consists only of exact literal atoms and one token per direct
    dynamic atom.  This is deliberately source-only: no runtime layout or
    publication claim is attached to the candidate.
    """
    if not isinstance(fragment, list) or not fragment:
        return None
    definition_window = pointer == _child("/buildingBlocks", target)
    start = 0
    # Article setup belongs to execution, never to the movable prose window.
    # Branch fragments need the same boundary as top-level definitions.
    while start < len(fragment) and _postpositive_hidden_control(fragment[start]):
        start += 1
    if definition_window:
        # Sequential setup before a definition's output stays outside its
        # review window.  Never skip a divert/return, an unknown mapping, or
        # a control between rendered atoms to manufacture one sentence.
        while start < len(fragment):
            item = fragment[start]
            if (
                not isinstance(item, Mapping)
                or set(item) not in ({"doFuncs"}, {"set"})
                or not _postpositive_leading_control(item)
            ):
                break
            start += 1
    end = len(fragment)
    from .body_render_inventory import prove_source_review_window_continuity

    source_document = source_document if source_document is not None else {"buildingBlocks": blocks}
    proof = prove_source_review_window_continuity(
        source_document, pointer, (start, end), document_id=document_id,
        document_digest_cache=document_digest_cache,
    )
    if not proof["proved"]:
        return None
    fragment = fragment[start:end]
    if not fragment:
        return None
    source_expression = _postpositive_fragment_text(fragment, blocks)
    if source_expression is None:
        return None
    dynamic: list[tuple[int, object]] = []
    for index, item in enumerate(fragment):
        if _postpositive_hidden_control(item):
            return None
        if (
            _postpositive_building_block(item) is not None
            or _postpositive_condition(item, blocks)
            or _postpositive_render(item) is not None
        ):
            dynamic.append((index, item))
        elif not isinstance(item, str):
            return None
    has_literal = any(isinstance(item, str) and item.strip() for item in fragment)
    condition_parent = (
        definition_window
        and len(dynamic) >= 2
        and all(_postpositive_condition(item, blocks) for _, item in dynamic)
        and any(_postpositive_representative(item, blocks).strip() for _, item in dynamic)
    )
    if not dynamic or not (has_literal or condition_parent):
        return None

    slots: list[BodySlot] = []
    original_parts: list[str] = []
    for index, item in enumerate(fragment):
        if _postpositive_hidden_control(item):
            continue
        if isinstance(item, str):
            original_parts.append(item)
            continue
        if not (
            _postpositive_building_block(item) is not None
            or _postpositive_condition(item, blocks)
            or _postpositive_render(item) is not None
        ):
            return None
        number = len(slots) + 1
        representative = _postpositive_representative(item, blocks)
        bb = _postpositive_building_block(item)
        render = _postpositive_render(item)
        name = body_visible_slot_name(bb[1] if bb is not None else representative)
        if name == "Value" and bb is not None:
            name = body_visible_slot_name(bb[0])
        token = f"⟦{name}:{number:02d}⟧"
        if bb is not None:
            behavior = f"buildingBlock: {bb[0]}"
        elif render is not None:
            behavior = render
        else:
            behavior = f"condition: {item['condition']}"
        slot_expression = _postpositive_fragment_text(item, blocks)
        if slot_expression is None:
            return None
        slots.append(
            BodySlot(
                number,
                token,
                _child(pointer, start + index),
                behavior,
                _postpositive_nullable(item, blocks),
                slot_expression,
            )
        )
        original_parts.append(token)
    source_window = list(fragment)
    from .static_body_coverage import _execution_path

    execution_path = _execution_path({"buildingBlocks": blocks}, pointer)
    identity = BodyWindowIdentity(document_id, pointer, (start, end), execution_path)
    key_pointer = pointer.strip("/").replace("/", ".")
    key_window = f".{start}-{end}.root" if start else ""
    return BodyTemplateCandidate(
        identity=identity,
        boundary_kind="postpositive-render-window",
        category="postpositive-review",
        owner=document_id,
        relative_path=f"Sorcery{document_id[-1]}/body.json",
        key=f"{document_id}.{key_pointer}{key_window}.__postpositive_template__",
        original="".join(original_parts),
        source_expression=source_expression,
        source_fingerprint=canonical_structure_fingerprint(source_window),
        window_sha256=_sha(source_window),
        source_tree_sha256=source_tree_sha256,
        slots=tuple(slots),
    )


def _discover_postpositive_candidates(
    document_id: str,
    blocks: Mapping[str, object],
    source_tree_sha256: str,
) -> tuple[BodyTemplateCandidate, ...]:
    """Find exact BB branch fragments suitable for translator reordering.

    Traversal is branch-local.  A control/effect/unknown node stops only that
    path, while a sibling condition branch remains discoverable.  This lets
    ``person`` expose the useful ``article + little girl + you met`` fragment
    without flattening its surrounding stateful control flow.
    """
    found: list[BodyTemplateCandidate] = []
    source_document = {"buildingBlocks": blocks}
    document_digest_cache = SourceDocumentDigestCache()

    def walk(value: object, pointer: str) -> None:
        if isinstance(value, list):
            candidate = _postpositive_candidate(
                document_id, target, pointer, value, blocks, source_tree_sha256,
                source_document=source_document, document_digest_cache=document_digest_cache,
            )
            if candidate is not None:
                found.append(candidate)
            for index, item in enumerate(value):
                if _postpositive_condition_header(item, blocks):
                    walk(item["then"], _child(_child(pointer, index), "then"))
                    if "otherwise" in item:
                        walk(item["otherwise"], _child(_child(pointer, index), "otherwise"))
            return
        if _postpositive_condition_header(value, blocks):
            walk(value["then"], _child(pointer, "then"))
            if "otherwise" in value:
                walk(value["otherwise"], _child(pointer, "otherwise"))

    # Reify the definition's internal template tree from exact pointer
    # ancestry.  A postpositive root owns the condition node at each direct
    # slot; every branch template below that node is therefore a child of that
    # slot.  Do not use rendered text, key prefixes, or list position to infer
    # this relation.  The nearest candidate whose slot contains the child is
    # the only eligible parent; unresolved or multiply-proven relations stay
    # detached so callers fail closed.
    def attach_children(
        candidates: Sequence[BodyTemplateCandidate],
    ) -> tuple[BodyTemplateCandidate, ...]:
        def proper_ancestor(parent: str, child: str) -> bool:
            parent_tokens = _pointer_tokens(parent)
            child_tokens = _pointer_tokens(child)
            return (
                len(parent_tokens) < len(child_tokens)
                and child_tokens[: len(parent_tokens)] == parent_tokens
            )

        children_by_parent: dict[BodyWindowIdentity, list[BodyWindowIdentity]] = {
            candidate.identity: [] for candidate in candidates
        }
        for child in candidates:
            possible: list[BodyTemplateCandidate] = []
            for parent in candidates:
                if parent.identity == child.identity:
                    continue
                if parent.identity.document_id != child.identity.document_id:
                    continue
                if not proper_ancestor(
                    parent.identity.source_pointer,
                    child.identity.source_pointer,
                ):
                    continue
                if not any(
                    proper_ancestor(slot.absolute_pointer, child.identity.source_pointer)
                    or slot.absolute_pointer == child.identity.source_pointer
                    for slot in parent.slots
                ):
                    continue
                possible.append(parent)
            if not possible:
                continue
            deepest = max(
                len(_pointer_tokens(parent.identity.source_pointer))
                for parent in possible
            )
            nearest = [
                parent
                for parent in possible
                if len(_pointer_tokens(parent.identity.source_pointer)) == deepest
            ]
            if len(nearest) == 1:
                children_by_parent[nearest[0].identity].append(child.identity)

        return tuple(
            replace(
                candidate,
                child_identities=tuple(
                    sorted(
                        children_by_parent[candidate.identity],
                        key=lambda identity: (
                            _pointer_tokens(identity.source_pointer),
                            identity.window,
                            identity.execution_path,
                        ),
                    )
                ),
            )
            for candidate in candidates
        )

    for target in sorted(blocks):
        definition = blocks[target]
        # A return definition is an expression/control boundary, not a
        # rendered branch fragment.  Its BB calls remain predicate data.
        if _pure_return_body(definition) is not None:
            continue
        if isinstance(definition, list):
            walk(definition, _child("/buildingBlocks", target))
        elif _postpositive_condition(definition, blocks):
            walk(definition, _child("/buildingBlocks", target))
    return attach_children(tuple(found))


def _definition_review_expression(value: object) -> bool:
    """Recognize an expression AST without claiming it is runtime read-only."""
    if value is None or isinstance(value, (str, bool, int, float)):
        return True
    if isinstance(value, list):
        return all(_definition_review_expression(item) for item in value)
    if not isinstance(value, Mapping) or not value:
        return False
    if set(value) == {"get"}:
        return _definition_review_expression(value["get"])
    if (set(value).issubset({"func", "params"})
            and isinstance(value.get("func"), str) and value["func"]):
        params = value.get("params", [])
    elif _postpositive_building_block(value) is not None:
        params = value.get("params", {})
    else:
        return False
    if isinstance(params, Mapping):
        return all(_definition_review_expression(item) for item in params.values())
    return isinstance(params, list) and all(_definition_review_expression(item) for item in params)


def _definition_review_effect(value: object) -> bool:
    """Only known effect node shapes may be hidden inside a captured atom."""
    if not isinstance(value, Mapping):
        return False
    if set(value) == {"set"}:
        assignment = value["set"]
        return (isinstance(assignment, list) and len(assignment) == 2
                and isinstance(assignment[0], str)
                and _definition_review_expression(assignment[1]))
    if set(value) == {"doFuncs"}:
        calls = value["doFuncs"]
        return (isinstance(calls, list)
                and all(_definition_review_effect(item)
                        or (isinstance(item, Mapping) and _definition_review_expression(item))
                         for item in calls))
    if set(value) == {"action", "userInfo"}:
        # This source action is metadata-only. Unknown action names can divert
        # or expose UI, so remain hard boundaries rather than presumed effects.
        return value["action"] == "setTweet" and isinstance(value["userInfo"], Mapping)
    return False


def _definition_review_control(value: object) -> bool:
    """Recognize machine-only controls behind a captured dynamic source slot.

    This is not an execution-safety predicate.  A condition/selector still owns
    its entire original AST, including a branch-local exit or UI operation;
    translators only edit that slot's prose.  The direct caller scanner must
    continue to stop at these nodes.  Unknown/malformed mappings are not prose.
    """
    if not isinstance(value, Mapping):
        return False
    keys = set(value)
    if keys == {"divert"}:
        return isinstance(value["divert"], str) and bool(value["divert"])
    if keys == {"return"}:
        return _definition_review_expression(value["return"])
    label = "option" if "option" in keys else "debugOnlyOption"
    if (label in keys and "linkPath" in keys
            and keys.issubset({label, "linkPath", "condition"})):
        return (isinstance(value[label], str)
                and isinstance(value["linkPath"], str) and bool(value["linkPath"])
                and ("condition" not in value
                     or _definition_review_expression(value["condition"])))
    if keys == {"action", "userInfo"}:
        return value["action"] == "Map" and isinstance(value["userInfo"], Mapping)
    if keys == {"storyCustomContentClass", "dictionary"}:
        return (value["storyCustomContentClass"] == "IllustrationContent"
                and isinstance(value["dictionary"], Mapping)
                and isinstance(value["dictionary"].get("imageName"), str))
    return False


def _definition_review_terminal(value: object) -> bool:
    """A direct exit/menu ends a branch list, not its sibling branch."""
    return (isinstance(value, Mapping) and _definition_review_control(value)
            and bool(set(value) & {"divert", "return", "option", "debugOnlyOption", "action"}))


def _definition_review_text(value: object, blocks: Mapping[str, object], *, nested: bool = False) -> str | None:
    """Inspect visible source, never evaluate or expand an opaque BB call.

    A choice/condition is one captured atom in its parent's skeleton.  Effects
    inside that atom stay in its source AST and are not separate movable
    slots.  Direct effects/controls split a source window.  A known control
    behind a direct dynamic slot stays machine-only, while every alternative
    remains structurally separate.  No text may be joined past a direct exit
    inside an alternative; unknown/malformed controls fail closed.
    """
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        pieces: list[str] = []
        stopped = False
        for item in value:
            text = _definition_review_text(item, blocks, nested=nested)
            if text is None or (stopped and text):
                return None
            pieces.append(text)
            stopped = stopped or (nested and _definition_review_terminal(item))
        return "".join(pieces)
    if not isinstance(value, Mapping):
        return None
    bb = _postpositive_building_block(value)
    if bb is not None:
        params = value.get("params", {})
        if not isinstance(params, (Mapping, list)) and params is not None:
            return None
        return "{BuildingBlock:" + bb[0] + "}"
    if nested and _definition_review_effect(value):
        # This is review evidence only.  The containing dynamic AST node owns
        # the operation and is consumed once; no effect is copied to a slot.
        return ""
    if nested and _definition_review_control(value):
        return ""
    render = _render(value)
    if render is not None:
        alternatives = [_definition_review_text(item, blocks, nested=True) for item in value[render]]
        if not alternatives or any(item is None for item in alternatives):
            return None
        if not any(alternatives):
            return ""
        inside = "|".join(item or "∅" for item in alternatives)
        return "[" + inside + "]" if render == "tag" else "{" + inside + "}"
    if _condition(value):
        if not _definition_review_expression(value["condition"]):
            return None
        then = _definition_review_text(value["then"], blocks, nested=True)
        otherwise = _definition_review_text(value.get("otherwise", ""), blocks, nested=True)
        if then is None or otherwise is None:
            return None
        if not then and not otherwise:
            return ""
        return "{" + (then or "∅") + "|" + (otherwise or "∅") + "}"
    return None


def _definition_review_nullable(value: object) -> bool:
    """Source-output nullability, independent of runtime read-only admission."""
    return is_nullable_node(
        value, condition=_condition,
        silent=lambda node: _definition_review_effect(node) or _definition_review_control(node),
    )


def _definition_review_representative(value: object) -> str:
    """Name a source atom from one branch without erasing nested BB names."""
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        return "".join(_definition_review_representative(item) for item in value)
    bb = _postpositive_building_block(value)
    if bb is not None:
        return bb[0]
    render = _render(value)
    if render is not None:
        return next((text for item in value[render]
                     if (text := _definition_review_representative(item)).strip()), "")
    if _condition(value):
        return (_definition_review_representative(value["then"])
                or _definition_review_representative(value.get("otherwise", "")))
    return ""


def _definition_review_candidate(
    document_id: str, document: Mapping[str, object], pointer: str,
    source: list[object], start: int, end: int, blocks: Mapping[str, object],
    source_tree_sha256: str, document_digest_cache: SourceDocumentDigestCache | None = None,
) -> BodyTemplateCandidate | None:
    """Bind a source window only with a bounded, qualified continuity proof."""
    from .body_render_inventory import prove_source_review_window_continuity
    from .static_body_coverage import _execution_path
    from .source_review_control import project_source_review_window

    window = source[start:end]
    proof = prove_source_review_window_continuity(
        document, pointer, (start, end), document_id=document_id, document_digest_cache=document_digest_cache,
    )
    if not proof["proved"]:
        return None
    _, control_proofs = project_source_review_window(window, blocks, source_pointer=pointer, start=start)
    controls = {str(proof["source_pointer"]) for proof in control_proofs}
    conditions = [(index, item) for index, item in enumerate(window, start)
                  if _condition(item) and _child(pointer, index) not in controls]
    condition_names = dict(zip(
        (index for index, _ in conditions),
        disambiguate_condition_token_names(tuple(
            (_definition_review_text(item["then"], blocks, nested=True) or "",
             _definition_review_text(item.get("otherwise", ""), blocks, nested=True) or "")
            for _, item in conditions
        )),
    ))
    pieces: list[str] = []
    slots: list[BodySlot] = []
    for index, item in enumerate(window, start):
        if _child(pointer, index) in controls:
            continue
        if isinstance(item, str):
            pieces.append(item)
            continue
        expression = _definition_review_text(item, blocks)
        if expression is None:
            return None
        bb = _postpositive_building_block(item)
        render = _render(item)
        if bb is not None:
            name = slot_token_name(bb[0], style="building-block")
            behavior = f"buildingBlock: {bb[0]}"
        elif render is not None:
            name = body_visible_slot_name(_definition_review_representative(item))
            behavior = render
        elif _condition(item):
            name = condition_names[index]
            behavior = "condition"
        else:
            return None
        number = len(slots) + 1
        token = f"⟦{name}:{number:02d}⟧"
        slots.append(BodySlot(number, token, _child(pointer, index), behavior,
                              _definition_review_nullable(item), expression))
        pieces.append(token)
    # A lone dynamic wrapper has no complete sentence skeleton. Its branch
    # windows are discovered independently, so do not add a redundant token row.
    if not slots or (len(slots) == 1 and not any(
        isinstance(item, str) and item.strip() for item in window
    )):
        return None
    execution_path = _execution_path(document, pointer)
    identity = BodyWindowIdentity(document_id, pointer, (start, end), execution_path)
    path_key = pointer.strip("/").replace("/", ".")
    execution_key = execution_path.replace("/", "-")
    return BodyTemplateCandidate(
        identity=identity, boundary_kind="nested-render-window", category="nested-review",
        owner=document_id, relative_path=f"Sorcery{document_id[-1]}/body.json",
        key=f"{document_id}.{path_key}.{start}-{end}.{execution_key}.__body_template__",
        original="".join(pieces),
        source_expression="".join(_definition_review_text(item, blocks) or ""
                                  for index, item in enumerate(window, start)
                                  if _child(pointer, index) not in controls),
        source_fingerprint=canonical_structure_fingerprint(window), window_sha256=_sha(window),
        source_tree_sha256=source_tree_sha256, slots=tuple(slots),
    )


def _discover_definition_review_candidates(
    document_id: str, document: Mapping[str, object], blocks: Mapping[str, object],
    source_tree_sha256: str,
) -> tuple[tuple[BodyTemplateCandidate, ...], tuple[Mapping[str, object], ...]]:
    """Exhaust all definition and alternative lists, keeping controls local."""
    candidates: list[BodyTemplateCandidate] = []
    audit: list[Mapping[str, object]] = []
    document_digest_cache = SourceDocumentDigestCache()

    def walk(value: object, pointer: str) -> None:
        if isinstance(value, list):
            from .body_render_inventory import prove_source_review_window_continuity
            from .source_review_control import classify_source_review_control, project_source_review_window
            transparent = {index for index, item in enumerate(value)
                           if isinstance(item, Mapping) and classify_source_review_control(
                               item, blocks, source_pointer=_child(pointer, index))["transparent"]}
            start = 0
            ranges: list[tuple[int, int]] = []
            for index, item in enumerate(value):
                text = _definition_review_text(item, blocks)
                # An opaque atom's own last-slot proof does not establish
                # fallthrough to the next atom. Unknown effects fail closed;
                # a proved terminal can end its own independently bound run.
                atom_proof = prove_source_review_window_continuity(
                    document, pointer, (index, index + 1), document_id=document_id,
                    document_digest_cache=document_digest_cache,
                )
                terminal = not atom_proof["proved"] or atom_proof["continuation_kind"] == "proved-terminal"
                # Only a proved control *inside* visible source context can
                # bridge a definition review run. Keep leading/trailing state
                # setup as separate boundaries and never include a failed exit.
                following = index + 1
                while following in transparent:
                    following += 1
                if (not terminal and index in transparent and start < index and following < len(value)
                        and _definition_review_text(value[following], blocks)):
                    continue
                if terminal or text is None or (not isinstance(item, str) and not text):
                    end = (index + 1 if terminal and atom_proof["proved"]
                           and text is not None and bool(text) else index)
                    if start < end:
                        ranges.append((start, end))
                    start = index + 1
                    if end == start:
                        continue
                    audit.append({
                        "document_id": document_id, "source_pointer": pointer,
                        "window": [index, index + 1], "identity": None,
                        "disposition": "control-boundary" if terminal or isinstance(item, Mapping)
                        and bool(set(item) & _HARD) else "unsupported-render-atom",
                        "atom_pointer": _child(pointer, index),
                        "reason": "dynamic-branch-early-exit-or-unproved-continuation" if terminal
                        else "effect-only-dynamic-control" if text == "" and not isinstance(item, str)
                        else "direct-or-captured-control-boundary" if isinstance(item, Mapping)
                        else "unsupported-source-atom",
                        "source_sha256": _sha(item), "source_ast": item,
                        "source_review_continuity": atom_proof,
                    })
            if start < len(value):
                ranges.append((start, len(value)))
            for start, end in ranges:
                candidate = _definition_review_candidate(
                    document_id, document, pointer, value, start, end, blocks, source_tree_sha256, document_digest_cache,
                )
                if candidate is not None:
                    candidates.append(candidate)
                audit.append({
                    "document_id": document_id, "source_pointer": pointer,
                    "window": [start, end],
                    "disposition": "template-candidate" if candidate is not None else "literal-only",
                    "identity": candidate.identity.canonical_record if candidate is not None else None,
                    "coverage_kind": ("complete-parent-template" if candidate is not None
                                      else "pure-dynamic-no-complete-sentence" if any(
                                          not isinstance(item, str) for item in value[start:end]
                                      ) else "non-template-literal-window"),
                    "reason": "exact-source-window" if candidate is not None
                    else "no-fixed-skeleton-with-one-dynamic" if any(
                        not isinstance(item, str) for item in value[start:end]
                    ) else "no-dynamic-source-atom",
                    "source_sha256": _sha(value[start:end]),
                    "source_ast": value[start:end] if candidate is None else None,
                    "provenance": {"source_review_controls": project_source_review_window(
                        value[start:end], blocks, source_pointer=pointer, start=start)[1]},
                })
            for index, item in enumerate(value):
                walk(item, _child(pointer, index))
            return
        if not isinstance(value, Mapping) or _postpositive_building_block(value) is not None:
            return
        if _condition(value) and _definition_review_expression(value["condition"]):
            # A predicate's runtime safety does not hide source-local branch
            # prose; branches still have exact independent execution paths.
            walk(value["then"], _child(pointer, "then"))
            if "otherwise" in value:
                walk(value["otherwise"], _child(pointer, "otherwise"))
            return
        render = _render(value)
        if render is not None:
            for index, alternative in enumerate(value[render]):
                walk(alternative, _child(_child(pointer, render), index))
            return
        if set(value) == {"return"}:
            # The returned expression owns its own window.  Never combine it
            # with the output/effects before or after the return instruction.
            walk(value["return"], _child(pointer, "return"))

    for target in sorted(blocks):
        walk(blocks[target], _child("/buildingBlocks", target))
    return tuple(candidates), tuple(audit)


def _attach_definition_review_children(
    candidates: Sequence[BodyTemplateCandidate],
) -> tuple[BodyTemplateCandidate, ...]:
    """Attach exact nearest lexical children across definition/inline streams."""
    children = {candidate.identity: set(candidate.child_identities) for candidate in candidates}
    pointers = [_pointer_tokens(candidate.identity.source_pointer) for candidate in candidates]
    slot_owners: dict[tuple[str, tuple[str, ...]], list[int]] = {}
    for index, parent in enumerate(candidates):
        for slot in parent.slots:
            slot_path = _pointer_tokens(slot.absolute_pointer)
            if slot_path:
                slot_owners.setdefault((parent.identity.document_id, slot_path), []).append(index)
    for child_index, child in enumerate(candidates):
        pointer = pointers[child_index]
        if not pointer or pointer[0] not in {"buildingBlocks", "stitches"}:
            continue
        # Index exact decoded path prefixes, not display text or branch names.
        # A parent may own more than one matching slot but counts only once.
        parents = {index for depth in range(1, len(pointer) + 1)
                   for index in slot_owners.get((child.identity.document_id, pointer[:depth]), ())
                   if candidates[index].identity != child.identity}
        if parents:
            nearest_depth = max(len(pointers[index]) for index in parents)
            nearest = [candidates[index] for index in parents if len(pointers[index]) == nearest_depth]
            if len(nearest) == 1:
                children[nearest[0].identity].add(child.identity)
    return tuple(replace(candidate, child_identities=tuple(sorted(
        children[candidate.identity], key=lambda identity: identity.canonical_bytes,
    ))) for candidate in candidates)


def _source_invocation_audit(
    documents: Mapping[str, object], candidates: Sequence[BodyTemplateCandidate],
) -> tuple[Mapping[str, object], ...]:
    """Account for every BB AST occurrence without treating params as prose."""
    from .static_body_coverage import _execution_path

    result: list[Mapping[str, object]] = []
    slot_owners: dict[tuple[str, str], list[int]] = {}
    for index, candidate in enumerate(candidates):
        for slot in candidate.slots:
            slot_owners.setdefault((candidate.identity.document_id, slot.absolute_pointer), []).append(index)

    def walk(document_id: str, document: object, value: object, pointer: str,
             role: str = "visible-invocation") -> None:
        if isinstance(value, list):
            for index, item in enumerate(value):
                walk(document_id, document, item, _child(pointer, index), role)
            return
        if not isinstance(value, Mapping):
            return
        if "buildingBlock" in value:
            parts = pointer.split("/")
            owner_indexes = {index for depth in range(1, len(parts) + 1)
                             for index in slot_owners.get((document_id, "/".join(parts[:depth])), ())}
            # Keep the original candidate order and exact raw JSON-pointer
            # prefix matching; equal English/decoded aliases never own calls.
            owners = [candidates[index].identity.canonical_record for index in sorted(owner_indexes)]
            tokens = _pointer_tokens(pointer)
            local_source = resolve_pointer(document, _pointer_for_tokens(tokens[:-1])) if tokens else None
            pure_reference = isinstance(local_source, list) and len(local_source) == 1 and local_source[0] is value
            result.append({
                "document_id": document_id, "source_pointer": pointer,
                "execution_path": _execution_path(document, pointer),
                "target": value["buildingBlock"], "role": role,
                "source_sha256": _sha(value), "source_ast": value,
                "candidate_owners": owners,
                "disposition": ("non-render-expression-call" if role != "visible-invocation"
                                else "complete-parent-or-child-template" if owners
                                else "pure-dynamic-no-complete-sentence" if pure_reference
                                else "body-inventory-or-other-producer-coverage-required"),
            })
        for key, child in value.items():
            child_role = role
            if role == "visible-invocation" and key in {"condition", "params", "set", "doFuncs", "action", "userInfo", "option"}:
                child_role = "expression-or-control:" + str(key)
            walk(document_id, document, child, _child(pointer, key), child_role)

    for document_id, document in sorted(documents.items()):
        walk(document_id, document, document, "")
    return tuple(result)


def _render_window_identity(record: Mapping[str, object]) -> BodyWindowIdentity | None:
    """Read one inventory render-window identity without trusting display text."""
    raw = record.get("identity")
    source = raw if isinstance(raw, Mapping) else record
    try:
        document_id = source["document_id"]
        pointer = source["source_pointer"]
        window = source["window"]
        execution = source.get("execution_path", "root")
        if isinstance(window, list):
            window = tuple(window)
        return BodyWindowIdentity(document_id, pointer, window, execution)  # type: ignore[arg-type]
    except (KeyError, TypeError, ValueError):
        return None




def _project_effect_review_window(
    window: Sequence[object], blocks: Mapping[str, object], *, source_pointer: str,
    start: int, effect_frame: bool,
) -> tuple[list[object], list[dict[str, object]], dict[str, object] | None] | None:
    """Reuse native source-only frame proofs; never widen the default binder."""
    from .source_review_control import (
        project_source_review_window, _inspect_source_review_effect_capture,
        classify_source_review_effect_continuation,
    )
    projected, controls = project_source_review_window(
        window, blocks, source_pointer=source_pointer, start=start,
    )
    if not effect_frame:
        return projected, controls, None
    frame = _inspect_source_review_effect_capture(
        window, blocks, source_pointer=source_pointer, source_start=start,
    )
    if frame is None:
        return None
    by_index = {proof["source_index"]: proof for proof in controls}
    for index, value in enumerate(window, start):
        if index in by_index:
            continue
        proof = classify_source_review_effect_continuation(
            value, blocks, source_pointer=f"{source_pointer}/{index}",
        )
        if proof is not None:
            proof["source_index"] = index
            by_index[index] = proof
    controls = [by_index[index] for index in sorted(by_index)]
    return [value for index, value in enumerate(window, start) if index not in by_index], controls, frame


@dataclass(frozen=True)
class SourceReviewBodyTemplateCandidate(BodyTemplateCandidate):
    """Keep original statement/continuation evidence separate from runtime guards."""

    source_statement_effects: tuple[Mapping[str, object], ...] = ()
    source_frame: Mapping[str, object] = field(default_factory=dict)


def _fresh_source_review_record(
    record: Mapping[str, object], identity: BodyWindowIdentity,
    source: list[object], blocks: Mapping[str, object],
) -> tuple[Mapping[str, object], list[dict[str, object]]] | None:
    """Re-use L1's original-array scanner, including prior native dependencies."""
    from .body_render_inventory import _scan_execution

    source_records = _scan_execution(
        identity.document_id, source, identity.source_pointer, blocks, {}, {},
        execution_path=identity.execution_path, source_review_only=True,
    )
    matches = [fresh for fresh in source_records if _sha(fresh["identity"]) == _sha(record.get("identity"))]
    if len(matches) != 1:
        return None
    fresh = matches[0]
    for key in ("boundary_kind", "window", "execution_path", "source_expression",
                "provenance", "window_canonical_sha256", "window_structure_fingerprint"):
        if _sha(fresh.get(key)) != _sha(record.get(key)):
            return None
    return fresh, source_records


def _statement_frontier_candidate(
    record: Mapping[str, object], identity: BodyWindowIdentity, document: object, source: list[object],
    blocks: Mapping[str, object], source_tree_sha256: str,
) -> BodyTemplateCandidate | None:
    reproof = _fresh_source_review_record(record, identity, source, blocks)
    if reproof is None:
        return None
    fresh, source_records = reproof
    declarations = fresh["identity"].get("source_statement_effects", [])
    start, end = identity.window
    if not isinstance(declarations, list) or len(declarations) != 1 or end != start + 1:
        return None
    declaration = declarations[0]
    if (not isinstance(declaration, Mapping)
            or declaration.get("invocation_kind") != "doFuncs-statement-body-effect-frontier"):
        return None
    token = declaration["token"]
    statement = declaration["source_node"]
    expression = json.dumps(statement, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
    key_path = identity.source_pointer.strip("/").replace("/", ".") or "root"
    execution = identity.execution_path.replace("/", "-")
    return SourceReviewBodyTemplateCandidate(
        identity=identity, boundary_kind="building-block-render-window", category="render-window",
        owner=identity.document_id, relative_path=f"Sorcery{identity.document_id[-1]}/body.json",
        key=f"{identity.document_id}.{key_path}.{start}-{end}.{execution}.__body_template__",
        original=token, source_expression=token,
        source_fingerprint=canonical_structure_fingerprint(source[start:end]),
        window_sha256=_sha(source[start:end]), source_tree_sha256=source_tree_sha256,
        slots=(BodySlot(1, token, declaration["source_pointer"], declaration["invocation_kind"],
                        False, expression),),
        source_statement_effects=tuple(deepcopy(declarations)),
        source_frame={"source_owner": identity.document_id,
                      "source_document_fingerprint": _sha(document),
                      "source_caller_AST": deepcopy(source),
                      "source_window_AST": deepcopy(source[start:end]),
                      "identity": deepcopy(fresh["identity"]),
                      "provenance": deepcopy(fresh["provenance"]),
                      "continuation_records": deepcopy([item for item in source_records
                          if item.get("provenance", {}).get("source_review_continuation_guards")])},
    )


def _render_window_candidate(
    record: Mapping[str, object],
    joined_documents: Mapping[str, object],
    source_tree_sha256: str,
) -> BodyTemplateCandidate | None:
    """Materialize one opaque BB render-window as a complete review root.

    The inventory records exact direct invocation pointers in
    ``identity.building_blocks`` and nested proof in
    ``identity.nested_building_blocks``. This adapter re-resolves those
    pointers in the current joined AST, but only direct dynamic source nodes
    become numbered tokens. It never evaluates an invocation or definition and
    refuses a record whose pointer list does not exactly describe the source
    window, preventing a translated/final-string guess from creating a slot.
    """
    if record.get("boundary_kind") not in {
        "building-block-render-window", "render-window-barrier",
        "building-block-source-review-window",
    }:
        return None
    # Import lazily: conditional_body_coverage depends on the package-level
    # importer, which also reaches this module through body_render_inventory.
    # Keeping the shared visible-expression helper at the seam avoids a
    # package-initialization cycle while preserving its naming semantics.
    from .conditional_body_coverage import (
        _validate_execution_ancestors,
        _visible_expression,
    )
    identity = _render_window_identity(record)
    if identity is None or identity.document_id not in joined_documents:
        return None
    document = joined_documents[identity.document_id]
    blocks = document.get("buildingBlocks", {}) if isinstance(document, Mapping) else {}
    if not isinstance(blocks, Mapping):
        blocks = {}
    try:
        _validate_execution_ancestors(identity, document)
        # Review windows need an exact expression AST, not runtime read-only
        # admission. The ancestor still owns/evaluates its predicate once.
        ancestor = document
        for token in _pointer_tokens(identity.source_pointer):
            if isinstance(ancestor, Mapping) and "condition" in ancestor:
                if not _condition(ancestor) or not _definition_review_expression(ancestor["condition"]):
                    return None
            ancestor = ancestor[int(token)] if isinstance(ancestor, list) else ancestor[token]
        source = resolve_pointer(document, identity.source_pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return None
    if not isinstance(source, list) or identity.window[1] > len(source):
        return None
    identity_record = record.get("identity", {})
    provenance = record.get("provenance", {})
    if (isinstance(identity_record, Mapping) and identity_record.get("source_statement_effects")
            or isinstance(provenance, Mapping) and provenance.get("source_review_effect_frontiers")):
        # Native recursion/divert frontiers own one unchanged whole statement;
        # they are neither transparent controls nor continuous caller frames.
        return _statement_frontier_candidate(record, identity, document, source, blocks, source_tree_sha256)
    start, end = identity.window
    # Preserve trailing markup in older inventory windows as well. Internal
    # paragraph literals are fixed skeleton, never a rejection boundary.
    marker_end = end
    while marker_end < len(source) and is_body_sentence_boundary(source[marker_end]):
        marker_end += 1
    if marker_end == len(source):
        end = marker_end
    if end != identity.window[1]:
        identity = BodyWindowIdentity(
            identity.document_id,
            identity.source_pointer,
            (start, end),
            identity.execution_path,
        )
    window = source[start:end]
    # Only the separate source-review stream may bridge a proved direct state
    # node. Recompute its complete no-prose/closure proof against the original
    # source slice and require the producer's provenance to match exactly.
    provenance = record.get("provenance", {})
    reported_effects = provenance.get("source_review_render_effects", []) if isinstance(provenance, Mapping) else []
    source_review_stream = (record.get("boundary_kind") == "building-block-source-review-window"
                            or bool(reported_effects))
    projection = _project_effect_review_window(
        window, blocks, source_pointer=identity.source_pointer, start=start,
        effect_frame=bool(reported_effects),
    )
    if projection is None:
        return None
    _, fresh_controls, fresh_frame = projection
    reported_frame = provenance.get("source_review_effect_frame") if isinstance(provenance, Mapping) else None
    if reported_frame is not None and _sha(reported_frame) != _sha(fresh_frame):
        return None
    reported_controls = provenance.get("source_review_controls", []) if isinstance(provenance, Mapping) else []
    transparent_controls: set[str] = set()
    if source_review_stream:
        if not isinstance(reported_controls, list) or _sha(reported_controls) != _sha(fresh_controls):
            return None
        transparent_controls = {str(proof["source_pointer"]) for proof in fresh_controls}
    identity_record = record.get("identity")
    if not isinstance(identity_record, Mapping):
        identity_record = record
    raw_blocks = identity_record.get("building_blocks", [])
    raw_nested = identity_record.get("nested_building_blocks", [])
    if (
        not isinstance(raw_blocks, list)
        or not isinstance(raw_nested, list)
        or not (raw_blocks or raw_nested)
    ):
        return None
    declared_blocks: dict[str, str] = {}
    for item in raw_blocks:
        if not isinstance(item, Mapping):
            return None
        pointer = item.get("source_pointer")
        target = item.get("target")
        if not isinstance(pointer, str) or not isinstance(target, str) or pointer in declared_blocks:
            return None
        declared_blocks[pointer] = target

    # A statement's body emission stays bound to its real invocation; the
    # wrapper is only the source position at which that opaque slot renders.
    from .source_review_control import classify_source_review_render_effect
    if not isinstance(reported_effects, list):
        return None
    effect_slots: dict[str, Mapping[str, object]] = {}
    for proof in reported_effects:
        if not isinstance(proof, Mapping):
            return None
        wrapper = proof.get("source_pointer")
        index = proof.get("source_index")
        if (
            not isinstance(wrapper, str) or wrapper in effect_slots
            or type(index) is not int or not start <= index < end
            or wrapper != f"{identity.source_pointer}/{index}"
        ):
            return None
        fresh = classify_source_review_render_effect(source[index], blocks, source_pointer=wrapper)
        if fresh is None:
            return None
        fresh["source_index"] = index
        if _sha(fresh) != _sha(proof):
            return None
        invocation_pointer = fresh["invocation_pointer"]
        declaration = next((item for item in raw_blocks if item.get("source_pointer") == invocation_pointer), None)
        if (
            declaration is None
            or declaration.get("invocation_kind") != "doFuncs-body-effect"
            or declaration.get("wrapper_pointer") != wrapper
            or declaration.get("target") != fresh["invocation"]["buildingBlock"]
        ):
            return None
        effect_slots[wrapper] = fresh

    declared_nested: dict[str, Mapping[str, object]] = {}
    for item in raw_nested:
        if not isinstance(item, Mapping):
            return None
        pointer = item.get("source_pointer")
        target = item.get("target")
        if (
            not isinstance(pointer, str) or not isinstance(target, str)
            or pointer in declared_blocks or pointer in declared_nested
        ):
            return None
        try:
            invocation = resolve_pointer(document, pointer)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            return None
        if not (
            isinstance(invocation, Mapping)
            and set(invocation).issubset({"buildingBlock", "params"})
            and invocation.get("buildingBlock") == target
            and item.get("invocation_canonical_sha256") == _sha(invocation)
            and item.get("params_canonical_sha256") == _sha(invocation.get("params", {}))
        ):
            return None
        # This reproof is source inspection only; definitions stay opaque and
        # their effectful/missing/recursive disposition is never promoted.
        from .body_render_inventory import _block_closure
        closure = _block_closure(target, invocation.get("params", {}), blocks)[2]
        if item.get("closure_canonical_sha256") != _sha(closure):
            return None
        declared_nested[pointer] = item

    base = identity.source_pointer
    start = identity.window[0]
    seen: set[str] = set()
    seen_nested: set[str] = set()

    def is_bb(value: object) -> bool:
        return isinstance(value, Mapping) and set(value).issubset({"buildingBlock", "params"}) and isinstance(value.get("buildingBlock"), str)

    def dynamic_is_safe(value: object, pointer: str, index_offset: int = 0) -> bool:
        """Validate the complete captured subtree before making it one slot."""

        if isinstance(value, str):
            return True
        if is_bb(value):
            declaration = declared_nested.get(pointer)
            if declaration is None or declaration.get("target") != value.get("buildingBlock"):
                return False
            seen_nested.add(pointer)
            return True
        if isinstance(value, list):
            return all(
                dynamic_is_safe(item, _child(pointer, index + index_offset))
                for index, item in enumerate(value)
            )
        if not isinstance(value, Mapping):
            return False
        if _definition_review_effect(value) or _definition_review_control(value):
            return True
        if _condition(value):
            return (
                _definition_review_expression(value["condition"])
                and dynamic_is_safe(value.get("then", ""), _child(pointer, "then"))
                and dynamic_is_safe(value.get("otherwise", ""), _child(pointer, "otherwise"))
            )
        dynamic = _render(value)
        if dynamic is not None:
            return all(
                dynamic_is_safe(item, _child(_child(pointer, dynamic), index))
                for index, item in enumerate(value[dynamic])
            )
        return False

    # A complete review root must use one token for every direct dynamic AST
    # node in the window.  Earlier BB-window materialization tokenized only
    # BuildingBlock calls and rendered adjacent choices/conditions as raw
    # ``{...}`` text in the root original.  That made a syntactically dynamic
    # sentence look like a fixed root and separated its branch rows from the
    # template contract.  Bind all direct dynamics in source order while
    # leaving their nested structure in the slot expression.
    bindings: dict[str, tuple[int, str, str, bool, str, str | None]] = {}
    slot_pointers: dict[str, str] = {}
    direct_condition_offsets = [
        offset for offset, value in enumerate(window) if _condition(value)
        and _child(base, start + offset) not in transparent_controls
    ]
    condition_names = dict(zip(
        direct_condition_offsets,
        disambiguate_condition_token_names(tuple(
            (
                _visible_expression(window[offset].get("then", "")),
                _visible_expression(window[offset].get("otherwise", "")),
            )
            for offset in direct_condition_offsets
        )),
    ))
    for offset, value in enumerate(window):
        pointer = _child(base, start + offset)
        if pointer in transparent_controls:
            continue
        if isinstance(value, str):
            continue
        target: str | None = None
        behavior: str
        kind: str
        if pointer in effect_slots:
            effect = effect_slots[pointer]
            invocation = effect["invocation"]
            target = str(invocation["buildingBlock"])
            name = slot_token_name(target, style="building-block")
            behavior = f"buildingBlock-body-effect: {target}"
            nullable = False
            expression = json.dumps(invocation, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
            slot_pointers[pointer] = str(effect["invocation_pointer"])
        elif is_bb(value):
            target = str(value["buildingBlock"])
            if declared_blocks.get(pointer) != target:
                return None
            name = slot_token_name(target, style="building-block")
            behavior = f"buildingBlock: {target}"
            kind = "buildingBlock"
            nullable = False
            # Reuse definition-slot canonical AST evidence: a call's source
            # expression includes its exact target/params, never the enclosing
            # window's display-token ordinal. Original/token numbering stays
            # local to each parent while shared invocation proof stays stable.
            expression = json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
        elif _condition(value):
            if not dynamic_is_safe(value, pointer):
                return None
            name = condition_names[offset]
            behavior = "condition"
            kind = "condition"
            nullable = _definition_review_nullable(value)
            expression = ""
        elif _render(value) is not None:
            if not dynamic_is_safe(value, pointer):
                return None
            render_kind = _render(value)
            assert render_kind is not None
            name = body_visible_slot_name(_representative(value))
            behavior = render_kind
            kind = render_kind
            nullable = _definition_review_nullable(value)
            expression = ""
        else:
            return None
        number = len(bindings) + 1
        token = f"⟦{name}:{number:02d}⟧"
        bindings[pointer] = (number, token, behavior, nullable, expression, target)

    if set(declared_blocks) != {
        slot_pointers.get(pointer, pointer) for pointer, binding in bindings.items() if binding[5] is not None
    } or seen_nested != set(declared_nested):
        return None

    def render(value: object, pointer: str, index_offset: int = 0) -> str | None:
        if pointer in transparent_controls:
            return ""
        binding = bindings.get(pointer)
        if binding is not None:
            expected_kind = binding[2]
            target = binding[5]
            if target is not None and pointer in effect_slots:
                if _sha(value) != effect_slots[pointer]["source_sha256"]:
                    return None
            elif target is not None and (not is_bb(value) or value.get("buildingBlock") != target):
                return None
            if target is None and expected_kind == "condition" and not _condition(value):
                return None
            if target is None and expected_kind != "condition" and _render(value) != expected_kind:
                return None
            seen.add(pointer)
            return binding[1]
        if isinstance(value, str):
            return value
        if isinstance(value, list):
            pieces: list[str] = []
            for index, item in enumerate(value):
                rendered = render(item, _child(pointer, index + index_offset))
                if rendered is None:
                    return None
                pieces.append(rendered)
            return "".join(pieces)
        if not isinstance(value, Mapping):
            return None
        if _condition(value):
            if not _definition_review_expression(value["condition"]):
                return None
            then = render(value.get("then", ""), _child(pointer, "then"))
            otherwise = render(value.get("otherwise", ""), _child(pointer, "otherwise"))
            if then is None or otherwise is None:
                return None
            return "{" + then + "|" + otherwise + "}"
        dynamic = _render(value)
        if dynamic is not None:
            alternatives = value[dynamic]
            rendered_alternatives: list[str] = []
            for index, item in enumerate(alternatives):
                rendered = render(item, _child(_child(pointer, dynamic), index))
                if rendered is None:
                    return None
                rendered_alternatives.append(rendered or "∅")
            inside = "|".join(rendered_alternatives)
            return ("[" + inside + "]") if dynamic == "tag" else ("{" + inside + "}")
        return None

    def source_text(value: object, pointer: str, index_offset: int = 0) -> str:
        """Render readable source structure while keeping direct BBs opaque."""

        if pointer in transparent_controls:
            return ""
        binding = bindings.get(pointer)
        if binding is not None and binding[5] is not None:
            return binding[4]
        if is_bb(value):
            return "{BuildingBlock:" + str(value["buildingBlock"]) + "}"
        if isinstance(value, str):
            return value
        if isinstance(value, list):
            return "".join(
                source_text(item, _child(pointer, index + index_offset))
                for index, item in enumerate(value)
            )
        if not isinstance(value, Mapping):
            return ""
        if _condition(value):
            then = source_text(value.get("then", ""), _child(pointer, "then"))
            otherwise = source_text(value.get("otherwise", ""), _child(pointer, "otherwise"))
            return "{" + then + "|" + otherwise + "}"
        dynamic = _render(value)
        if dynamic is not None:
            rendered = "|".join(
                source_text(item, _child(_child(pointer, dynamic), index)) or "∅"
                for index, item in enumerate(value[dynamic])
            )
            return ("[" + rendered + "]") if dynamic == "tag" else ("{" + rendered + "}")
        return ""

    original = render(window, base, start)
    if original is None or not original or seen != set(bindings):
        return None
    source_expression = source_text(window, base, start)
    slots = tuple(
        BodySlot(
            number,
            token,
            slot_pointers.get(pointer, pointer),
            behavior,
            nullable,
            expression or source_text(resolve_pointer(document, pointer), pointer),
        )
        for pointer, (number, token, behavior, nullable, expression, _target) in sorted(
            bindings.items(), key=lambda item: item[1][0]
        )
    )
    key_path = identity.source_pointer.strip("/").replace("/", ".") or "root"
    execution = identity.execution_path.replace("/", "-")
    return BodyTemplateCandidate(
        identity=identity,
        boundary_kind="building-block-render-window",
        category="render-window",
        owner=identity.document_id,
        relative_path=f"Sorcery{identity.document_id[-1]}/body.json",
        key=f"{identity.document_id}.{key_path}.{identity.window[0]}-{identity.window[1]}.{execution}.__body_template__",
        original=original,
        source_expression=source_expression,
        source_fingerprint=canonical_structure_fingerprint(window),
        window_sha256=_sha(window),
        source_tree_sha256=source_tree_sha256,
        slots=slots,
    )


def _invocation_identity(document_id: str, pointer: str, execution_path: str) -> BodyWindowIdentity:
    """Represent an exact invocation pointer as its containing list window."""
    tokens = _pointer_tokens(pointer)
    if not tokens or not tokens[-1].isascii() or not tokens[-1].isdigit() or (tokens[-1] != "0" and tokens[-1].startswith("0")):
        raise ValueError("building-block invocation pointer must end in a canonical array index")
    index = int(tokens[-1])
    return BodyWindowIdentity(document_id, _pointer_for_tokens(tokens[:-1]), (index, index + 1), execution_path)


def build_building_block_body_coverage(
    body_records: list[Mapping[str, object]],
    joined_documents: Mapping[str, object],
    source_tree_sha256: str,
    template_specs: Mapping[str, Sequence[object]] | None = None,
    *, source_review_records: Sequence[Mapping[str, object]] | None = None,
) -> BuildingBlockBodyCoverage:
    """Build a deterministic three-layer graph from an inventory snapshot."""
    if isinstance(body_records, Mapping):
        body_records = body_records.get("records", [])
    if not isinstance(body_records, list) or not isinstance(joined_documents, Mapping) or not isinstance(source_tree_sha256, str):
        raise TypeError("body_records, joined_documents and source_tree_sha256 are required")
    if len(source_tree_sha256) != 64 or any(ch not in "0123456789abcdef" for ch in source_tree_sha256):
        raise ValueError("source_tree_sha256 must be a lowercase SHA-256 digest")
    definitions: dict[tuple[str, str], BuildingBlockDefinitionNode] = {}
    templates: list[BodyTemplateCandidate] = []
    opaque_templates: list[BodyTemplateCandidate] = []
    nested_templates: list[BodyTemplateCandidate] = []
    render_window_templates: list[BodyTemplateCandidate] = []
    definition_window_audit: list[Mapping[str, object]] = []
    # BB render-window records, including runtime barriers whose invocations
    # remain opaque, are source-boundary evidence, not definition templates.
    # Materialize them from the current joined
    # document once so the graph can expose a complete review root without
    # promoting any runtime/probe disposition.
    for record in body_records:
        if not isinstance(record, Mapping):
            continue
        candidate = _render_window_candidate(record, joined_documents, source_tree_sha256)
        if candidate is not None:
            render_window_templates.append(candidate)
    for document_id in sorted(joined_documents):
        document = joined_documents[document_id]
        # Runtime SourceFacts can split a parameterized/effectful BB into a
        # standalone barrier. The separate review scanner retains its exact
        # surrounding source window without adding any runtime admission or
        # invocation records. It also visits branch/alternative lists under
        # their own execution identities; never join them by rendered text.
        if isinstance(document, Mapping) and isinstance(document.get("stitches"), Mapping):
            from .body_render_inventory import build_building_block_source_review_records
            document_reviews = (build_building_block_source_review_records(document_id, document)
                if source_review_records is None else
                (record for record in source_review_records if record.get("document_id") == document_id))
            for record in document_reviews:
                candidate = _render_window_candidate(record, joined_documents, source_tree_sha256)
                if candidate is not None:
                    render_window_templates.append(candidate)
        blocks = document.get("buildingBlocks", {}) if isinstance(document, Mapping) else {}
        if not isinstance(blocks, Mapping): blocks = {}
        for target in sorted(blocks):
            definition = blocks[target]
            deps: set[str] = set(); reasons: set[str] = set()
            safe = _analyse_definition(target, blocks, set(), deps, reasons)
            pointer = _child("/buildingBlocks", target)
            definitions[(document_id, target)] = BuildingBlockDefinitionNode(document_id, target, pointer, _sha(definition), canonical_structure_fingerprint(definition), "source-safe" if safe else "permanent-barrier", tuple(sorted(reasons)), tuple(sorted(deps)))
            candidate = _candidate(document_id, target, pointer, definition, source_tree_sha256)
            if candidate is not None and safe:
                templates.append(candidate)
            # Keep the reviewed opaque path independent from pure-definition
            # safety.  It is intentionally narrow and source-only.
            opaque_candidate = _opaque_definition_candidate(document_id, target, definition, source_tree_sha256)
            if opaque_candidate is not None:
                opaque_templates.append(opaque_candidate)
        # The ordinary route deliberately stops at a non-pure wrapper.  Keep
        # the nested audit route independent so it can expose exact pure
        # multi-render windows in body stitches and BB definitions without
        # changing the runtime-safe definition set.
        nested_specs = (
            discover_templates(
                f"Sorcery{document_id[-1]}/body.json",
                document_id,
                document,
                nested_review_only=True,
            )
            if template_specs is None or document_id not in template_specs
            else tuple(template_specs[document_id])
        )
        # Adapt all specs as one batch so TemplateSpec layout links can be
        # resolved to the exact BodyWindowIdentity objects emitted below.
        # Resolving each spec independently loses nested descendants because
        # BodyTemplateCandidate intentionally stores identities, not layout
        # ids.  Keep both directions (child_layout_ids and parent_layout_id)
        # as evidence, then deduplicate and order by source pointer.
        adapted: list[tuple[object, BodyTemplateCandidate]] = []
        for spec in nested_specs:
            candidate = _nested_review_candidate(
                document_id, spec, document, source_tree_sha256
            )
            if candidate is not None:
                adapted.append((spec, candidate))
        by_layout: dict[str, BodyWindowIdentity] = {
            str(layout_id): candidate.identity
            for spec, candidate in adapted
            if isinstance((layout_id := getattr(spec, "layout_id", None)), str)
            and layout_id
        }
        children_by_parent: dict[BodyWindowIdentity, set[BodyWindowIdentity]] = {
            candidate.identity: set() for _, candidate in adapted
        }
        for spec, candidate in adapted:
            raw_child_layouts = getattr(spec, "child_layout_ids", ())
            if isinstance(raw_child_layouts, Sequence) and not isinstance(
                raw_child_layouts, (str, bytes, bytearray)
            ):
                for layout_id in raw_child_layouts:
                    child_identity = by_layout.get(layout_id) if isinstance(layout_id, str) else None
                    if child_identity is not None and child_identity != candidate.identity:
                        children_by_parent[candidate.identity].add(child_identity)
            parent_layout_id = getattr(spec, "parent_layout_id", None)
            if isinstance(parent_layout_id, str):
                parent_identity = by_layout.get(parent_layout_id)
                if parent_identity is not None and parent_identity != candidate.identity:
                    children_by_parent[parent_identity].add(candidate.identity)
        for spec, candidate in adapted:
            child_identities = tuple(
                sorted(
                    children_by_parent[candidate.identity],
                    key=lambda identity: (
                        _pointer_tokens(identity.source_pointer),
                        identity.window,
                        identity.execution_path,
                    ),
                )
            )
            nested_templates.append(
                replace(candidate, child_identities=child_identities)
            )
        # Postpositive definitions are a separate source-only view: the
        # containing BB may be stateful, but a branch fragment whose direct
        # atoms are literals, BB invocations, and read-only conditions still
        # gives translators an exact, reorderable skeleton.
        existing_template_identities = {
            item.identity
            for item in (*templates, *opaque_templates, *nested_templates)
        }
        nested_templates.extend(
            item
            for item in _discover_postpositive_candidates(
                document_id, blocks, source_tree_sha256
            )
            if item.identity not in existing_template_identities
            and not any(existing.identity == item.identity for existing in nested_templates)
        )
        # Runtime-safe admission and source-only translator coverage are
        # orthogonal.  Parameterized/effectful definitions still own complete
        # prose windows; stop at direct controls, not at the BB safety label.
        review_candidates, review_audit = _discover_definition_review_candidates(
            document_id, document, blocks, source_tree_sha256,
        )
        definition_window_audit.extend(review_audit)
        known = {item.identity for item in (*templates, *opaque_templates, *nested_templates)}
        for item in review_candidates:
            if item.identity not in known:
                nested_templates.append(item)
                known.add(item.identity)
    # Old inventory and the source-review scanner can prove the same exact
    # window. Keep one occurrence, preserve older template keys/token payloads,
    # and require the current source fingerprint to agree before discarding a
    # repeated proof. No text-based or branch-alias deduplication is used.
    known_candidates = {item.identity: item for item in (*templates, *opaque_templates, *nested_templates)}
    unique_render_windows: dict[BodyWindowIdentity, BodyTemplateCandidate] = {}
    for item in render_window_templates:
        existing = known_candidates.get(item.identity) or unique_render_windows.get(item.identity)
        if existing is not None:
            if (existing.window_sha256, existing.source_fingerprint) != (item.window_sha256, item.source_fingerprint):
                raise ValueError("BB review identity has conflicting source-window proof")
            continue
        unique_render_windows[item.identity] = item
    render_window_templates = list(unique_render_windows.values())
    # Reconcile the complete lexical tree after every review stream is known.
    # A pre-existing child keeps its key/token payload, while each new parent
    # references that exact branch/alternative occurrence identity.
    linked = {item.identity: item for item in _attach_definition_review_children(
        (*templates, *opaque_templates, *nested_templates, *render_window_templates),
    )}
    templates = [linked[item.identity] for item in templates]
    opaque_templates = [linked[item.identity] for item in opaque_templates]
    nested_templates = [linked[item.identity] for item in nested_templates]
    render_window_templates = [linked[item.identity] for item in render_window_templates]
    invocations: list[BuildingBlockInvocationBinding] = []
    invocation_identities: set[bytes] = set()
    invocation_pointers: set[tuple[str, str, str]] = set()
    occurrences: list[BuildingBlockOccurrenceBinding] = []
    classifications = Counter()
    # Inventory emits one exact invocation record for a standalone BB and a
    # merged render-window record for surrounding literals/AST.  Expand each
    # merged identity entry into the same exact invocation unit before
    # classification.  The pointer, rather than a rendered token, is the
    # occurrence identity and therefore prevents double counting.
    invocation_records: list[Mapping[str, object]] = []
    for record in body_records:
        if not isinstance(record, Mapping):
            raise ValueError("body record must be a mapping")
        if record.get("boundary_kind") == "building-block-source-review-window":
            # Fail closed even if a caller accidentally supplies the separate
            # review stream as body_records. Source review cannot admit calls.
            continue
        identity_record = record.get("identity")
        if not isinstance(identity_record, Mapping):
            identity_record = record
        if record.get("boundary_kind") == "building-block-invocation":
            invocation_records.append(record)
            continue
        entries = identity_record.get("building_blocks")
        if not isinstance(entries, list):
            continue
        provenance = record.get("provenance")
        provenance_entries = provenance.get("building_blocks", ()) if isinstance(provenance, Mapping) else ()
        by_pointer = {
            item.get("source_pointer"): item
            for item in provenance_entries
            if isinstance(item, Mapping) and isinstance(item.get("source_pointer"), str)
        }
        for entry in entries:
            if not isinstance(entry, Mapping):
                raise ValueError("merged building-block identity entry is invalid")
            pointer = entry.get("source_pointer")
            target = entry.get("target")
            if not isinstance(pointer, str) or not isinstance(target, str):
                raise ValueError("merged building-block identity pointer/target is invalid")
            identity = _invocation_identity(str(identity_record.get("document_id", record.get("document_id", ""))), pointer, str(identity_record.get("execution_path", record.get("execution_path", "root"))))
            summary = by_pointer.get(pointer, {})
            synthetic = dict(record)
            synthetic.update({
                "identity": identity.canonical_record,
                "document_id": identity.document_id,
                "source_pointer": identity.source_pointer,
                "window": list(identity.window),
                "execution_path": identity.execution_path,
                "target": target,
                "building_block_pointer": pointer,
                "boundary_kind": "building-block-invocation",
                "provenance": (
                    {
                        "building_blocks": [summary],
                        **({key: summary[key] for key in ("invocation_canonical_sha256", "params_canonical_sha256", "closure") if key in summary}),
                    }
                    if summary else {}
                ),
                "_merged_expanded": True,
            })
            if isinstance(summary, Mapping):
                for key in ("invocation_canonical_sha256", "params_canonical_sha256"):
                    if key in summary:
                        synthetic[key] = summary[key]
            # Merged-window disposition describes the whole run.  Preserve the
            # exact per-invocation status from provenance where available.
            if isinstance(summary, Mapping) and summary.get("status") in {"runtime-probe-required", "permanent-barrier", "no-template-needed"}:
                synthetic["disposition"] = summary["status"]
                synthetic["reason_codes"] = summary.get("reason_codes", ())
                if summary.get("status") == "permanent-barrier":
                    # The merged parent can be a barrier because another
                    # sibling has an unsafe closure.  Keep a source-safe,
                    # empty-parameter invocation probeable on its own.
                    synthetic["_merged_reclassify_safe"] = True
            invocation_records.append(synthetic)

    for record in invocation_records:
        identity_record = record.get("identity")
        if not isinstance(identity_record, Mapping):
            identity_record = record
        try:
            identity = BodyWindowIdentity(str(identity_record["document_id"]), str(identity_record["source_pointer"]), tuple(identity_record["window"]), str(identity_record.get("execution_path", "root")))
        except (KeyError, TypeError, ValueError) as exc:
            raise ValueError("building-block invocation identity is invalid") from exc
        raw_pointer = record.get("building_block_pointer", identity_record.get("building_block_pointer"))
        raw_target = record.get("target", identity_record.get("target"))
        if raw_pointer is None:
            raw_pointer = _pointer_for_tokens((*_pointer_tokens(identity.source_pointer), str(identity.window[0])))
        pointer_key = (identity.document_id, str(raw_target), str(raw_pointer))
        if pointer_key in invocation_pointers:
            continue
        invocation_pointers.add(pointer_key)
        if identity.canonical_bytes in invocation_identities:
            raise ValueError(f"duplicate BuildingBlock invocation identity: {identity.canonical_record}")
        invocation_identities.add(identity.canonical_bytes)
        document = joined_documents.get(identity.document_id)
        if not isinstance(document, Mapping):
            raise ValueError(f"unknown authoritative document: {identity.document_id}")
        try:
            content = resolve_pointer(document, identity.source_pointer)
        except Exception as exc:
            raise ValueError(f"stale building-block source pointer: {identity.source_pointer}") from exc
        if not isinstance(content, list) or identity.window[1] > len(content):
            raise ValueError("building-block source window must resolve to a list")
        start, end = identity.window
        item = content[start]
        if end != start + 1 or not isinstance(item, Mapping) or set(item) not in ({"buildingBlock"}, {"buildingBlock", "params"}):
            raise ValueError("building-block source window is not an exact invocation")
        target = item.get("buildingBlock")
        params = item.get("params", {})
        if not isinstance(target, str) or not isinstance(params, Mapping):
            raise ValueError("building-block invocation target/params are malformed")
        if record.get("target") is not None and record.get("target") != target:
            raise ValueError("building-block invocation target drift")
        blocks = document.get("buildingBlocks", {})
        if not isinstance(blocks, Mapping):
            blocks = {}
        deps: set[str] = set(); reasons: set[str] = set()
        safe = target in blocks and _analyse_definition(target, blocks, set(), deps, reasons)
        closure: list[dict[str, object]] = []
        for dep in sorted({target, *deps}):
            if dep in blocks:
                value = blocks[dep]
                closure.append({"target": dep, "definition_pointer": _child("/buildingBlocks", dep), "definition_content_sha256": _sha(value), "definition_structure_fingerprint": canonical_structure_fingerprint(value)})
            else:
                reasons.add("building-block-missing-or-unknown")
                safe = False
        # Inventory dispositions are authoritative only for source-safe
        # definitions.  Unsafe definitions (effects, unknown nodes, recursion,
        # etc.) always remain permanent barriers even if an older inventory
        # incorrectly marked the invocation probe-required.
        if target not in blocks:
            authoritative_disposition = "permanent-barrier"
        elif not _empty_params(params):
            reasons.add("building-block-nonempty-params")
            authoritative_disposition = "permanent-barrier"
        elif not safe:
            authoritative_disposition = "permanent-barrier"
        elif record.get("disposition") in {"runtime-probe-required", "permanent-barrier", "no-template-needed"}:
            authoritative_disposition = str(record["disposition"])
        else:
            authoritative_disposition = "permanent-barrier" if not safe else "no-template-needed"
        if (
            record.get("_merged_reclassify_safe")
            and authoritative_disposition == "permanent-barrier"
            and safe
            and _empty_params(params)
            and any(reason in {"building-block-runtime-alternative", "building-block-runtime-condition"} for reason in reasons)
        ):
            authoritative_disposition = "runtime-probe-required"
        runtime = authoritative_disposition == "runtime-probe-required"
        classifications[authoritative_disposition] += 1
        invocation_digest = _sha(item)
        params_digest = _sha(params)
        mismatches: list[str] = []
        for key, actual in (("invocation_canonical_sha256", invocation_digest), ("params_canonical_sha256", params_digest)):
            reported = record.get(key, identity_record.get(key))
            if reported is not None and reported != actual:
                mismatches.append(key)
        reported_disp = record.get("disposition")
        if reported_disp is not None and reported_disp != authoritative_disposition:
            mismatches.append("disposition")
            # Keep fail-closed reasons visible when inventory disposition is
            # overridden, without polluting matching source-safe bindings.
            mismatches.extend(reason for reason in sorted(reasons) if reason not in mismatches)
        provenance = record.get("provenance")
        reported_closure = (
            tuple(provenance.get("closure", ()))
            if isinstance(provenance, Mapping)
            and isinstance(provenance.get("closure"), list)
            else ()
        )
        binding = BuildingBlockInvocationBinding(identity, target, authoritative_disposition, safe, runtime, _sha(target), params_digest, invocation_digest, tuple(closure), tuple(sorted(set(mismatches))), reported_closure)
        invocations.append(binding)
        if authoritative_disposition == "runtime-probe-required":
            for dep in sorted({target, *deps}):
                node = definitions.get((identity.document_id, dep))
                if node is None:
                    continue
                definition = blocks[dep]
                pointer = node.definition_pointer
                occurrence_pointer = pointer
                if isinstance(definition, list) and len(definition) == 1 and isinstance(definition[0], Mapping) and set(definition[0]) == {"return"}:
                    occurrence_pointer = _child(_child(pointer, 0), "return")
                _occurrences(identity.document_id, dep, pointer, _definition_body(definition), occurrences, invocation=identity, definition_node=node, current_pointer=occurrence_pointer)
    invocations.sort(key=lambda item: item.identity.canonical_bytes)
    occurrences.sort(key=lambda item: (item.document_id, item.invocation_identity.canonical_bytes if item.invocation_identity else b"", item.definition_pointer, item.occurrence_path, item.occurrence_kind))
    templates.sort(key=lambda item: item.identity.canonical_bytes)
    nested_templates.sort(key=lambda item: item.identity.canonical_bytes)
    render_window_templates.sort(key=lambda item: item.identity.canonical_bytes)
    return BuildingBlockBodyCoverage(
        tuple(definitions.values()),
        tuple(invocations),
        tuple(occurrences),
        dict(sorted(classifications.items())),
        tuple(templates),
        source_tree_sha256,
        1,
        dict(sorted(classifications.items())),
        tuple(opaque_templates),
        tuple(nested_templates),
        tuple(render_window_templates),
        tuple(definition_window_audit),
        _source_invocation_audit(joined_documents, (
            *templates, *opaque_templates, *nested_templates, *render_window_templates,
        )),
    )


# Concise compatibility aliases used by callers and reports.
build_building_block_coverage = build_building_block_body_coverage
build_body_building_block_coverage = build_building_block_body_coverage
analyze_building_block_body = build_building_block_body_coverage
BuildingBlockBodyCoverageReport = BuildingBlockBodyCoverage
DefinitionNode = BuildingBlockDefinitionNode
InvocationBinding = BuildingBlockInvocationBinding
OccurrenceBinding = BuildingBlockOccurrenceBinding
