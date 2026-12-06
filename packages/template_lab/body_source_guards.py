from __future__ import annotations

import json
from dataclasses import replace
from typing import Mapping, Sequence

from .body_boundary_templates import BodyWindowIdentity, canonical_identity_record
from packages.packager.primitives import ImportValidationError, _pointer_tokens, canonical_pointer, resolve_pointer


def _value(obj: object, name: str, default: object = None) -> object:
    if isinstance(obj, Mapping):
        return obj.get(name, default)
    return getattr(obj, name, default)


def reprove_guarded_body_window(
    identity: BodyWindowIdentity,
    guards: Sequence[Mapping[str, object]],
    source_documents: Mapping[str, object],
    source_tree_sha256: str,
    *,
    window_sha256: str | None = None,
    source_fingerprint: str | None = None,
) -> object:
    """Reuse the producer's strict whole-AST guard reproof, never an alias.

    A qualified otherwise/index path is not an ordinary source-list execution
    path. Reconstruct its original source-review record and let the existing
    conditional producer validate the empty false arm, excluded single exit,
    read-only predicate, original window and base execution ancestors together.
    """
    from .conditional_body_coverage import discover_conditional_body_coverage
    from .source_review_control import project_source_review_window

    if not isinstance(guards, (tuple, list)) or len(guards) != 1 or not isinstance(guards[0], Mapping):
        raise ImportValidationError("body source guard requires one exact proof")
    document = source_documents.get(identity.document_id)
    source = resolve_pointer(document, identity.source_pointer)
    start, end = identity.window
    if not isinstance(source, list) or not 0 <= start < end <= len(source):
        raise ImportValidationError("body source guard window is stale")
    blocks = document.get("buildingBlocks", {}) if isinstance(document, Mapping) else {}
    _, controls = project_source_review_window(source[start:end], blocks,
        source_pointer=identity.source_pointer, start=start)
    record = {"identity": canonical_identity_record(identity),
              "boundary_kind": "building-block-source-review-window",
              "provenance": {"source_review_guards": list(guards), "source_review_controls": controls}}
    if window_sha256 is not None:
        record["window_canonical_sha256"] = window_sha256
    if source_fingerprint is not None:
        record["window_structure_fingerprint"] = source_fingerprint
    discovery = discover_conditional_body_coverage([], source_documents, source_tree_sha256,
                                                   source_review_records=[record])
    if len(discovery.candidates) != 1 or discovery.candidates[0].identity != identity:
        raise ImportValidationError("body source guard has no unique fresh complete parent")
    return discovery.candidates[0]


def validate_body_source_guards(candidate: object, source_documents: Mapping[str, object] | None) -> None:
    guards = tuple(_value(candidate, "source_guards", ()))
    guarded_slots = any(_value(slot, "behavior", "").startswith("source-guard:")
                        for slot in _value(candidate, "slots", ()))
    guard_marker = "⟦SourceGuard:" in _value(candidate, "original", "")
    if not guards and not guarded_slots and not guard_marker:
        return
    if not source_documents or not guards or not guarded_slots:
        raise ImportValidationError("body source guard has no authoritative proof/source")
    fresh = reprove_guarded_body_window(candidate.identity, guards, source_documents,
        candidate.source_tree_sha256, window_sha256=candidate.window_sha256,
        source_fingerprint=candidate.source_fingerprint)
    # Route and source order are independently assigned by the graph/bridge.
    # Every semantic source field, including nullable/behavior/source expression
    # and the complete original skeleton, must remain the producer's exact one.
    if replace(candidate, relative_path=fresh.relative_path, source_ordinal=fresh.source_ordinal) != fresh:
        raise ImportValidationError("body source guard candidate differs from fresh source contract")


def _source_review_effect_slot_proof(
    document: Mapping[str, object], invocation_pointer: str, *,
    frame_pointer: str, frame_window: tuple[int, int], source_expression: str | None = None,
) -> dict[str, object] | None:
    """Bind one opaque emission to its original statement and complete native frame."""
    from .source_review_control import (
        classify_source_review_render_effect, _inspect_source_review_effect_capture,
    )
    try:
        tokens = _pointer_tokens(invocation_pointer)
        base = _pointer_tokens(frame_pointer)
        if (len(tokens) != len(base) + 3 or tokens[:len(base)] != base
                or tokens[-2:] != ("doFuncs", "0")
                or not tokens[-3].isascii() or not tokens[-3].isdigit()
                or tokens[-3] != str(int(tokens[-3]))):
            return None
        start, end = frame_window
        if type(start) is not int or type(end) is not int:
            return None
        index = int(tokens[-3])
        source = resolve_pointer(document, frame_pointer)
        if not isinstance(source, list) or not 0 <= start <= index < end <= len(source):
            return None
        wrapper_pointer = canonical_pointer(tokens[:-2])
        wrapper = resolve_pointer(document, wrapper_pointer)
        invocation = resolve_pointer(document, invocation_pointer)
        canonical = lambda value: json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False)
        if (not isinstance(invocation, Mapping) or not isinstance(invocation.get("buildingBlock"), str)
                or not set(invocation) <= {"buildingBlock", "params"}
                or canonical(wrapper) != canonical({"doFuncs": [invocation]})
                or source_expression is not None and canonical(json.loads(source_expression)) != canonical(invocation)):
            return None
        blocks = document.get("buildingBlocks", {})
        if not isinstance(blocks, Mapping):
            return None
        proof = classify_source_review_render_effect(wrapper, blocks, source_pointer=wrapper_pointer)
        frame = _inspect_source_review_effect_capture(
            source[start:end], blocks, source_pointer=frame_pointer, source_start=start,
        )
        if proof is None or frame is None or proof["invocation_pointer"] != invocation_pointer:
            return None
        controls = []
        for position in range(start, end):
            value = source[position]
            if (not isinstance(value, Mapping) or set(value) != {"doFuncs"}
                    or not isinstance(value["doFuncs"], list) or len(value["doFuncs"]) != 1
                    or not isinstance(value["doFuncs"][0], Mapping)
                    or set(value["doFuncs"][0]) != {"set"}):
                continue
            # Some original assignments have a native BB-valued argument,
            # outside the shared pure whitelist. Inspect the unchanged whole
            # statement, not an extracted/re-evaluated argument. A captured
            # assignment with any body append or control exit is NOT silent.
            control = _inspect_source_review_effect_capture(
                [value], blocks, source_pointer=frame_pointer, source_start=position,
            )
            if control is not None and not control["body_occurrences"]:
                controls.append(canonical_pointer(base + (str(position),)))
        return {"wrapper_pointer": wrapper_pointer, "invocation_pointer": invocation_pointer,
                "invocation": proof, "frame": frame, "silent_statement_pointers": tuple(controls)}
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return None
