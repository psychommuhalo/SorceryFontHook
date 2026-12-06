"""Fail-closed, source-only body-render boundary inventory."""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import uuid
from collections import Counter
from copy import deepcopy
from dataclasses import dataclass
from pathlib import Path
import re
from typing import Mapping, Sequence

from packages.packager.ast_schema import (
    BARRIER_KEYS as _HARD,
    PURE_EXPRESSION_FUNCS as _PURE_FUNCS,
    RENDER_KEYS as _RENDER,
    is_condition_node as _condition_node,
    is_read_only_condition,
    is_read_only_expr,
    is_render_node as _render_node,
    pure_return_body as _pure_return_body,
    slot_token_name,
)
from packages.packager.primitives import child_pointer as _child
from packages.packager.story_io import join_story
from packages.packager.branch_flush import BranchFlushAudit, _record as _parse_branch_record, audit_branch_flush
from .body_boundary_templates import has_body_visible_output, is_body_sentence_boundary
from packages.packager.core import ImportValidationError, resolve_pointer
from packages.packager.structured_templates import canonical_structure_fingerprint, discover_templates
from packages.packager.source_order import source_pointer_ordinal


_DISPOSITIONS = ("templateable", "runtime-probe-required", "permanent-barrier", "no-template-needed")
_OPAQUE_BUILDING_BLOCK_TOKEN = re.compile(r"⟦BuildingBlock:\d{2}⟧")


def _semantic_building_block_expression(
    values: Sequence[object], blocks: Mapping[str, object]
) -> str:
    """Render a BB window while naming direct slots by their target."""

    expression = _visible_expression(values)
    targets: list[object] = []

    def collect(value: object) -> None:
        if _building_block_item(value):
            targets.append(value.get("buildingBlock"))
            return
        if isinstance(value, list):
            for child in value:
                collect(child)
        elif isinstance(value, Mapping):
            # Match _opaque_expression's visible walk exactly. Predicates,
            # parameters and controls can contain BB evaluation calls but do
            # not own a token in this rendered slot vector.
            if _condition_node(value):
                collect(value.get("then", ""))
                collect(value.get("otherwise", ""))
            elif (dynamic := _render_node(value)) is not None:
                collect(value[dynamic])

    collect(list(values))
    cursor = 0

    def replace(_match: re.Match[str]) -> str:
        nonlocal cursor
        if cursor >= len(targets):
            return _match.group(0)
        target = targets[cursor]
        cursor += 1
        # Keep unknown/missing targets opaque; the closure classifier remains
        # authoritative for whether the window is usable.
        if not isinstance(target, str) or target not in blocks:
            return _match.group(0)
        return f"⟦{slot_token_name(target, style='building-block')}:{cursor:02d}⟧"

    return _OPAQUE_BUILDING_BLOCK_TOKEN.sub(replace, expression)


def _sha(value: object) -> str:
    # Hash the canonical JSON incrementally.  Authoritative source inventories
    # can contain tens of thousands of records; materializing a second full
    # byte string for every report digest needlessly exhausts memory.
    encoder = json.JSONEncoder(
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        allow_nan=False,
    )
    digest = hashlib.sha256()
    for chunk in encoder.iterencode(value):
        digest.update(chunk.encode("utf-8"))
    return digest.hexdigest()


def _literal(value: object) -> bool:
    return (
        isinstance(value, str)
        and not is_body_sentence_boundary(value)
        and bool(value.strip())
    )


def _empty_params(value: object) -> bool:
    return value is None or value == {} or value == []


def _visible_expression(value: object) -> str:
    """Translator-facing visible text only; executable controls stay in evidence.

    BuildingBlock calls are represented by an opaque, numbered slot.  The
    number is only a render-window-local display label; exact source identity
    lives beside the expression in ``building_blocks`` provenance.
    """
    return _opaque_expression(value, [1])


def body_window_may_exit(
    value: object, blocks: Mapping[str, object] | None = None,
    visiting: frozenset[str] = frozenset(),
) -> bool:
    """Inspect body arms/BB closures; unknown or recursive BBs fail closed.

    This is a continuation boundary, not runtime admission. Predicates and
    invocation params are not walked as body output or evaluated.
    """
    if isinstance(value, list):
        return any(body_window_may_exit(item, blocks, visiting) for item in value)
    if not isinstance(value, Mapping):
        return False
    if set(value) & {"divert", "return"}:
        return True
    if "buildingBlock" in value:
        target = value["buildingBlock"]
        if (not isinstance(target, str) or blocks is None or target not in blocks
                or target in visiting or not isinstance(blocks[target], list)):
            return True
        return body_window_may_exit(blocks[target], blocks, visiting | {target})
    if _condition_node(value):
        return any(body_window_may_exit(value.get(label), blocks, visiting)
                   for label in ("then", "otherwise"))
    # Unsupported selector kinds still must not hide a terminal descendant
    # behind an enclosing condition or a supported selector's opaque slot.
    dynamic = next((key for key in (*_RENDER, "shuffle", "once")
                    if key in value and isinstance(value[key], list)), None)
    if dynamic is not None:
        return body_window_may_exit(value[dynamic], blocks, visiting)
    if set(value) & {"doFuncs", "func", "action", "control", "set", "option", "debugOnlyOption", "linkPath"}:
        from .source_review_control import classify_source_review_control
        return not classify_source_review_control(value, blocks or {})["transparent"]
    return False


@dataclass(frozen=True)
class SourceBodyEffect:
    """SOURCE effects are distinct from purity and actual runtime continuity."""

    may_divert: bool = False
    may_return: bool = False
    visible: bool = False
    stateful: bool = False
    failures: tuple[dict[str, object], ...] = ()
    certificates: tuple[dict[str, object], ...] = ()
    definition_closure: tuple[dict[str, object], ...] = ()
    exits: tuple[dict[str, object], ...] = ()

    @property
    def may_exit(self) -> bool:
        return self.may_divert or self.may_return

    @property
    def unknown(self) -> bool:
        return any(item["reason"] not in {
            "source-exit-before-included-suffix", "predicate-body-output-unrepresented",
        } for item in self.failures)


def _join_source_body_effects(effects: Sequence[SourceBodyEffect]) -> SourceBodyEffect:
    return SourceBodyEffect(
        may_divert=any(effect.may_divert for effect in effects),
        may_return=any(effect.may_return for effect in effects),
        visible=any(effect.visible for effect in effects),
        stateful=any(effect.stateful for effect in effects),
        failures=tuple(item for effect in effects for item in effect.failures),
        certificates=tuple(item for effect in effects for item in effect.certificates),
        definition_closure=tuple({(item["document_id"], item["definition_pointer"]): item
                                  for effect in effects for item in effect.definition_closure}.values()),
        exits=tuple({(item["source_pointer"], item["kind"], item["scope"]): item
                     for effect in effects for item in effect.exits}.values()),
    )


class _SourceReviewContinuity:
    def __init__(self, blocks: Mapping[str, object], document_id: str):
        self.blocks = blocks
        self.document_id = document_id
        self.definition_effects: dict[str, SourceBodyEffect] = {}
        self.window_effects: dict[tuple[str, int, int], tuple[SourceBodyEffect, tuple[SourceBodyEffect, ...]]] = {}

    @staticmethod
    def failure(pointer: str, reason: str) -> SourceBodyEffect:
        return SourceBodyEffect(failures=({"source_pointer": pointer, "reason": reason},))

    def control_effect(self, control: Mapping[str, object]) -> SourceBodyEffect:
        stateful = bool(control["evidence"])
        return SourceBodyEffect(stateful=stateful, certificates=(control,), definition_closure=tuple(
            {**entry, "document_id": self.document_id} for entry in control["definition_closure"]))

    def sequence(self, values: Sequence[object], pointer: str, stack: tuple[str, ...] = (),
                 *, start: int = 0) -> SourceBodyEffect:
        effects = [self.node(value, _child(pointer, start + offset), stack)
                   for offset, value in enumerate(values)]
        return self.sequence_effects(effects, pointer, start=start)

    def sequence_effects(self, effects: Sequence[SourceBodyEffect], pointer: str,
                         *, start: int = 0) -> SourceBodyEffect:
        failures = []
        suffix_visible = False
        for offset in range(len(effects) - 1, -1, -1):
            effect = effects[offset]
            if effect.may_exit and suffix_visible:
                failures.append(SourceBodyEffect(failures=({
                    "source_pointer": _child(pointer, start + offset),
                    "reason": "source-exit-before-included-suffix",
                    "may_divert": effect.may_divert, "may_return": effect.may_return,
                },)))
            suffix_visible |= effect.visible
        return _join_source_body_effects([*effects, *reversed(failures)])

    def expression(self, value: object, pointer: str, stack: tuple[str, ...]) -> SourceBodyEffect:
        if value is None or isinstance(value, (str, int, float, bool)):
            return SourceBodyEffect()
        if isinstance(value, list):
            return _join_source_body_effects([self.expression(item, _child(pointer, index), stack)
                                             for index, item in enumerate(value)])
        if not isinstance(value, Mapping):
            return self.failure(pointer, "unknown-source-expression")
        keys = set(value)
        if keys == {"get"}:
            return self.expression(value["get"], _child(pointer, "get"), stack)
        if "buildingBlock" in keys and keys.issubset({"buildingBlock", "params"}):
            return self.call(value, pointer, stack, as_expression=True)
        if ("func" in keys and keys.issubset({"func", "params"})
                and value["func"] in _PURE_FUNCS):
            params = value.get("params", [])
            if isinstance(params, (list, Mapping)):
                items = enumerate(params) if isinstance(params, list) else params.items()
                return _join_source_body_effects([
                    self.expression(item, _child(_child(pointer, "params"), key), stack)
                    for key, item in items
                ])
        dynamic = _render_node(value)
        if dynamic is not None:
            return self.expression(value[dynamic], _child(pointer, dynamic), stack)
        return self.failure(pointer, "unknown-source-expression")

    def call(self, value: Mapping[str, object], pointer: str, stack: tuple[str, ...],
             *, as_expression: bool = False) -> SourceBodyEffect:
        target, params = value["buildingBlock"], value.get("params", {})
        if not isinstance(target, str) or target not in self.blocks:
            return self.failure(pointer, "building-block-missing-or-unknown")
        if target in stack:
            return self.failure(pointer, "building-block-recursive")
        if not isinstance(params, Mapping):
            return self.failure(_child(pointer, "params"), "unknown-building-block-arguments")
        argument_effect = _join_source_body_effects([
            self.expression(item, _child(_child(pointer, "params"), name), stack)
            for name, item in params.items()
        ])
        definition = self.blocks[target]
        if not isinstance(definition, list):
            return self.failure(pointer, "building-block-definition-not-array")
        definition_pointer = _child("/buildingBlocks", target)
        declaration = {
            "document_id": self.document_id, "target": target,
            "definition_pointer": definition_pointer,
            "definition_content_sha256": _sha(definition),
            "definition_structure_fingerprint": canonical_structure_fingerprint(definition),
        }
        if target not in self.definition_effects:
            self.definition_effects[target] = self.sequence(definition, definition_pointer, (*stack, target))
        effect = _join_source_body_effects([argument_effect, self.definition_effects[target]])
        certificates = effect.certificates
        if as_expression and not is_read_only_expr(value, self.blocks, mode="probe") and not effect.unknown:
            from .source_review_control import _inspect_source_review_effect_capture
            native = _inspect_source_review_effect_capture(
                value, self.blocks, source_pointer=pointer,
                capture_control_frontier=True,
            )
            if native is None:
                effect = _join_source_body_effects([effect, self.failure(
                    pointer, "unproved-source-expression")])
            else:
                certificates = (*certificates, native)
        # A callee return resumes its caller; a divert is not a local return.
        # The opaque call retains its whole definition AST; it does not expose
        # a callee-only return frontier as unconditional caller fixed text.
        failures = tuple(item for item in effect.failures if not (
            item["reason"] == "source-exit-before-included-suffix"
            and item.get("may_return") and not item.get("may_divert")))
        return SourceBodyEffect(may_divert=effect.may_divert, visible=effect.visible if as_expression else True,
                                stateful=effect.stateful, failures=failures,
                                certificates=certificates,
                                definition_closure=_join_source_body_effects([
                                    effect, SourceBodyEffect(definition_closure=(declaration,)),
                                ]).definition_closure, exits=effect.exits)

    def node(self, value: object, pointer: str, stack: tuple[str, ...]) -> SourceBodyEffect:
        if isinstance(value, str):
            return SourceBodyEffect(visible=bool(value))
        if isinstance(value, list):
            return self.sequence(value, pointer, stack)
        if not isinstance(value, Mapping) or not value:
            return self.failure(pointer, "unknown-source-body-scalar")
        keys = set(value)
        if keys == {"divert"}:
            if isinstance(value["divert"], str) and value["divert"]:
                return SourceBodyEffect(may_divert=True, exits=({
                    "source_pointer": pointer, "source_sha256": _sha(value),
                    "kind": "divert", "target": value["divert"],
                    "scope": "callee" if stack else "window",
                },))
            return self.failure(pointer, "malformed-source-divert")
        if keys == {"return"}:
            effect = self.expression(value["return"], _child(pointer, "return"), stack)
            return _join_source_body_effects([SourceBodyEffect(may_return=True, exits=({
                "source_pointer": pointer, "source_sha256": _sha(value),
                "kind": "return", "scope": "callee" if stack else "window",
            },)), effect])
        if _condition_node(value):
            predicate_pointer = _child(pointer, "condition")
            predicate = (self.expression(value["condition"], predicate_pointer, stack)
                         if isinstance(value["condition"], Mapping) and value["condition"]
                         else self.failure(predicate_pointer, "unknown-source-predicate-effect"))
            effects = [predicate]
            if predicate.visible:
                # The condition slot contains its arms, not text emitted while
                # evaluating its predicate. A known body effect is not unknown.
                effects.append(self.failure(predicate_pointer, "predicate-body-output-unrepresented"))
            for branch in ("then", "otherwise"):
                arm = value.get(branch, [])
                effects.append(self.sequence(arm, _child(pointer, branch), stack)
                               if isinstance(arm, list) else self.failure(pointer, "condition-branches-not-arrays"))
            if predicate.may_exit and any(effect.visible for effect in effects[1:]):
                # The predicate executes before either arm, even when this
                # condition is the last top-level atom. A nonlocal exit cannot
                # certify the branch text as a terminal-last projection.
                effects.append(SourceBodyEffect(failures=({
                    "source_pointer": predicate_pointer,
                    "reason": "source-exit-before-included-suffix",
                    "may_divert": predicate.may_divert, "may_return": predicate.may_return,
                },)))
            return _join_source_body_effects(effects)
        dynamic = _render_node(value)
        if dynamic is not None:
            return _join_source_body_effects([
                self.node(arm, _child(_child(pointer, dynamic), index), stack)
                for index, arm in enumerate(value[dynamic])
            ])
        if "buildingBlock" in keys and keys.issubset({"buildingBlock", "params"}):
            return self.call(value, pointer, stack)
        from .source_review_control import classify_source_review_control
        control = classify_source_review_control(
            value, self.blocks, source_pointer=pointer,
        )
        if control["transparent"]:
            return self.control_effect(control)
        if keys == {"doFuncs"} and isinstance(value["doFuncs"], list):
            effects = []
            for index, statement in enumerate(value["doFuncs"]):
                statement_pointer = _child(_child(pointer, "doFuncs"), index)
                if (isinstance(statement, Mapping) and "buildingBlock" in statement
                        and set(statement).issubset({"buildingBlock", "params"})):
                    effects.append(self.call(statement, statement_pointer, stack, as_expression=True))
                else:
                    proved = classify_source_review_control(
                        statement, self.blocks, source_pointer=statement_pointer, statement=True,
                    )
                    effects.append(self.control_effect(proved)
                                   if proved["transparent"] else self.failure(statement_pointer,
                                   "unknown-source-control"))
            return _join_source_body_effects(effects)
        return self.failure(pointer, "unknown-source-control")


def prove_source_review_window_continuity(
    document: object, pointer: str, window: Sequence[int], *,
    document_id: str = "", source_sha256: str | None = None,
    document_digest_cache: object = None,
) -> dict[str, object]:
    """Prove continuity of a bounded source review window."""
    proof: dict[str, object] = {
        "proved": False, "bounded_continuity_proved": False,
        "proof_kind": "bounded-current-source-review-continuity-v1",
        "source_pointer": pointer,
        "source_window": list(window) if isinstance(window, (list, tuple)) else None,
        "document_id": document_id, "source_only": True,
        "runtime_continuity_proved": False, "runtime_flush_proved": False,
        "runtime_admission": False, "definition_closure": [],
        "continuation_kind": "unknown-continuation", "reason_codes": [], "failures": [],
    }
    try:
        if (not isinstance(document, Mapping) or not isinstance(window, (list, tuple))
                or len(window) != 2):
            raise ValueError("missing-current-source-window")
        if not isinstance(pointer, str) or not isinstance(document_id, str):
            raise ValueError("invalid-current-source-qualification")
        from packages.packager.primitives import SourceDocumentDigestCache
        if document_digest_cache is not None and type(document_digest_cache) is not SourceDocumentDigestCache:
            raise ValueError("invalid-current-source-document-digest-cache")
        array = resolve_pointer(document, pointer)
        start, end = window
        if (not isinstance(array, list) or type(start) is not int or type(end) is not int
                or not 0 <= start < end <= len(array)):
            raise ValueError("invalid-current-source-window")
        values = array[start:end]
        proof.update({"source_sha256": _sha(values), "document_sha256": (
            _sha(document) if document_digest_cache is None else document_digest_cache.digest(document))})
        if source_sha256 is not None and source_sha256 != proof["source_sha256"]:
            raise ValueError("current-source-window-sha256-mismatch")
        blocks = document.get("buildingBlocks", {})
        inspector = _SourceReviewContinuity(blocks if isinstance(blocks, Mapping) else {}, document_id)
        identity = (pointer, start, end)
        if identity not in inspector.window_effects:
            effects = []
            for index, value in enumerate(values, start):
                atom_pointer = _child(pointer, index)
                effects.append(inspector.node(value, atom_pointer, ()))
            inspector.window_effects[identity] = (inspector.sequence_effects(effects, pointer, start=start), tuple(effects))
        effect, atoms = inspector.window_effects[identity]
        proof.update({"definition_closure": deepcopy(list(effect.definition_closure)),
                      "source_body_effect": {"visible": effect.visible, "stateful": effect.stateful,
                                             "may_divert": effect.may_divert, "may_return": effect.may_return,
                                             "unknown": effect.unknown},
                      "source_effect_certificates": deepcopy(list(effect.certificates))})
        proof["source_exits"] = deepcopy(list(effect.exits))
        proof["atom_effects"] = [{
            "source_index": start + offset, "source_pointer": _child(pointer, start + offset),
            "source_sha256": _sha(values[offset]), "visible": atom.visible,
            "stateful": atom.stateful, "may_divert": atom.may_divert, "may_return": atom.may_return,
            "unknown": atom.unknown, "certified_terminal": atom.may_exit and not atom.failures,
        } for offset, atom in enumerate(atoms)]
        proof["terminal_source_indices"] = [item["source_index"] for item in proof["atom_effects"]
                                            if item["certified_terminal"]]
        if effect.failures:
            proof.update({"reason_codes": sorted({str(item["reason"]) for item in effect.failures}),
                          "failures": deepcopy(list(effect.failures)),
                          "continuation_kind": "unknown-continuation" if effect.unknown else
                          "unrepresented-body-effect" if any(item["reason"] == "predicate-body-output-unrepresented"
                                                              for item in effect.failures) else
                          "may-exit-with-suffix"})
            return proof
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError, RecursionError) as error:
        reason = "source-effect-graph-depth-unproved" if isinstance(error, RecursionError) else str(error)
        proof.update({"reason_codes": [reason],
                      "failures": [{"source_pointer": pointer, "reason": reason}]})
        return proof
    proof.update({"proved": True, "bounded_continuity_proved": True,
                  "continuation_kind": "proved-terminal" if effect.may_exit else "proved-fallthrough"})
    return proof


def _opaque_expression(value: object, counter: list[int]) -> str:
    """Render visible source while replacing every BuildingBlock with a slot.

    This walks the source AST once and never evaluates a definition.  Keeping
    the counter outside the recursion gives stable ``⟦BuildingBlock:NN⟧``
    labels for nested render fragments without guessing from final strings.
    """
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        return "".join(_opaque_expression(item, counter) for item in value)
    if not isinstance(value, Mapping):
        return ""
    if _condition_node(value):
        return "{" + _opaque_expression(value.get("then", ""), counter) + "|" + _opaque_expression(value.get("otherwise", ""), counter) + "}"
    dynamic = _render_node(value)
    if dynamic is not None:
        values = value[dynamic]
        assert isinstance(values, list)
        inside = "|".join(_opaque_expression(item, counter) or "∅" for item in values)
        return f"[{inside}]" if dynamic == "tag" else f"{{{inside}}}"
    if set(value).issubset({"buildingBlock", "params"}) and isinstance(value.get("buildingBlock"), str):
        number = counter[0]
        counter[0] += 1
        return f"⟦BuildingBlock:{number:02d}⟧"
    if set(value) == {"option"} and isinstance(value["option"], str):
        return value["option"]
    return ""


def _control_evidence(value: object, kind: str, reason: str) -> dict[str, object]:
    return {
        "kind": kind,
        "reason": reason,
        "canonical_content_sha256": _sha(value),
        "structure_fingerprint": canonical_structure_fingerprint(value),
    }


def _unsafe_dynamic(value: object, blocks: Mapping[str, object] | None = None) -> bool:
    blocks = {} if blocks is None else blocks
    if isinstance(value, (str, int, float, bool)) or value is None:
        return False
    if isinstance(value, list):
        return any(_unsafe_dynamic(item, blocks) for item in value)
    if not isinstance(value, Mapping):
        return True
    if set(value) & _HARD:
        return True
    if _condition_node(value):
        # A condition is only probeable when its predicate is known
        # read-only.  Unknown calls and effectful expressions are permanent
        # barriers; probing them could mutate state or evaluate a different
        # branch than the source render did.
        return (
            not is_read_only_condition(value.get("condition"), blocks, mode="probe")
            or _unsafe_dynamic(value.get("then"), blocks)
            or _unsafe_dynamic(value.get("otherwise", ""), blocks)
        )
    key = _render_node(value)
    if key is not None:
        return _unsafe_dynamic(value[key], blocks)
    return True


def _has_non_read_only_condition(value: object, blocks: Mapping[str, object]) -> bool:
    """Find a predicate that cannot be proven read-only without evaluating it."""

    if isinstance(value, list):
        return any(_has_non_read_only_condition(item, blocks) for item in value)
    if not isinstance(value, Mapping):
        return False
    if _condition_node(value):
        return (
            not is_read_only_condition(value.get("condition"), blocks, mode="probe")
            or _has_non_read_only_condition(value.get("then"), blocks)
            or _has_non_read_only_condition(value.get("otherwise", ""), blocks)
        )
    dynamic = _render_node(value)
    return dynamic is not None and _has_non_read_only_condition(value[dynamic], blocks)


def _make_record(document_id: str, pointer: str, window: list[int], kind: str, disposition: str, *, execution_path: str = "root", reason: str | None = None, reason_codes: list[str] | None = None, provenance: Mapping[str, object] | None = None, evidence: Mapping[str, object] | None = None, control_evidence: Mapping[str, object] | None = None, identity_extra: Mapping[str, object] | None = None, source_expression: str = "", sort_path: tuple[int, ...] = ()) -> dict[str, object]:
    identity = {"document_id": document_id, "source_pointer": pointer, "boundary_kind": kind, "window": window, "execution_path": execution_path}
    if identity_extra:
        identity.update(identity_extra)
    record: dict[str, object] = {"identity": identity, **identity, "disposition": disposition, "source_expression": source_expression, "source_ordinal": [*sort_path, window[0]], "_sort_path": sort_path}
    if reason is not None:
        record["reason"] = reason
    if reason_codes:
        record["reason_codes"] = sorted(set(reason_codes))
    if provenance:
        record["provenance"] = dict(provenance)
    if evidence:
        record["evidence"] = dict(evidence)
    if control_evidence:
        record["control_evidence"] = dict(control_evidence)
    return record


def _block_closure(target: object, params: object, blocks: Mapping[str, object]) -> tuple[str, list[str], list[dict[str, object]]]:
    """Inspect every reachable definition; a dynamic node never short-circuits closure."""
    severity = {"no-template-needed": 0, "runtime-probe-required": 1, "permanent-barrier": 2}
    status = "no-template-needed"
    codes: set[str] = set()
    closure: dict[str, dict[str, object]] = {}
    visiting: set[str] = set()

    def mark(kind: str, code: str) -> None:
        nonlocal status
        if severity[kind] > severity[status]:
            status = kind
        codes.add(code)

    def visit_target(name: object, call_params: object) -> None:
        if not isinstance(name, str) or name not in blocks:
            mark("permanent-barrier", "building-block-missing-or-unknown")
            return
        definition = blocks[name]
        if name not in closure:
            closure[name] = {"target": name, "definition_pointer": _child("/buildingBlocks", name), "definition_content_sha256": _sha(definition), "definition_structure_fingerprint": canonical_structure_fingerprint(definition)}
        if not _empty_params(call_params):
            mark("permanent-barrier", "building-block-nonempty-params")
        if name in visiting:
            mark("permanent-barrier", "building-block-recursive")
            return
        visiting.add(name)
        visit(definition)
        visiting.remove(name)

    def visit_predicate(value: object, predicate_visiting: set[str] | None = None) -> None:
        """Collect pure predicate BB dependencies without rendering them."""

        predicate_visiting = set() if predicate_visiting is None else set(predicate_visiting)
        if value is None or isinstance(value, (str, int, float, bool)):
            return
        if isinstance(value, list):
            for child in value:
                visit_predicate(child, predicate_visiting)
            return
        if not isinstance(value, Mapping):
            mark("permanent-barrier", "building-block-non-read-only-condition")
            return
        if not value:
            return
        keys = set(value)
        if keys == {"get"}:
            visit_predicate(value["get"], predicate_visiting)
            return
        if "func" in value:
            if (
                not keys.issubset({"func", "params"})
                or not isinstance(value.get("func"), str)
                or value["func"] not in _PURE_FUNCS
            ):
                mark("permanent-barrier", "building-block-non-read-only-condition")
                return
            params = value.get("params", [])
            if isinstance(params, Mapping):
                for argument in params.values():
                    visit_predicate(argument, predicate_visiting)
            else:
                visit_predicate(params, predicate_visiting)
            return
        if "buildingBlock" in value:
            name = value.get("buildingBlock")
            call_params = value.get("params", {})
            if (
                not keys.issubset({"buildingBlock", "params"})
                or not isinstance(name, str)
                or name not in blocks
                or not isinstance(call_params, Mapping)
            ):
                mark("permanent-barrier", "building-block-non-read-only-condition")
                return
            next_visiting = predicate_visiting | {name}
            if not all(is_read_only_expr(arg, blocks, next_visiting, mode="probe") for arg in call_params.values()):
                mark("permanent-barrier", "building-block-non-read-only-condition")
                return
            definition = blocks[name]
            body = _pure_return_body(definition)
            if name not in closure:
                closure[name] = {"target": name, "definition_pointer": _child("/buildingBlocks", name), "definition_content_sha256": _sha(definition), "definition_structure_fingerprint": canonical_structure_fingerprint(definition)}
            if name in predicate_visiting:
                mark("permanent-barrier", "building-block-recursive")
                return
            for argument in call_params.values():
                visit_predicate(argument, next_visiting)
            if body is None:
                mark("permanent-barrier", "building-block-effect-or-expression")
                return
            visit_predicate(body, next_visiting)
            return
        mark("permanent-barrier", "building-block-non-read-only-condition")

    def visit(value: object) -> None:
        if isinstance(value, str):
            return
        if isinstance(value, list):
            for child in value:
                visit(child)
            return
        if not isinstance(value, Mapping):
            mark("permanent-barrier", "building-block-non-render-context")
            return
        if set(value) & _HARD:
            mark("permanent-barrier", "building-block-effect-or-expression")
            return
        if "buildingBlock" in value:
            if not set(value).issubset({"buildingBlock", "params"}):
                mark("permanent-barrier", "building-block-unknown-invocation")
            visit_target(value.get("buildingBlock"), value.get("params", {}))
            return
        if _condition_node(value):
            predicate = value.get("condition")
            if not is_read_only_condition(predicate, blocks, mode="probe"):
                mark("permanent-barrier", "building-block-non-read-only-condition")
            # Walk the predicate in both cases.  An unsafe predicate must not
            # become probeable, but any direct pure/impure BB references still
            # belong to the closure provenance and need their own barrier
            # reason rather than silently disappearing from it.
            visit_predicate(predicate)
            mark("runtime-probe-required", "building-block-runtime-condition")
            visit(value.get("then"))
            if "otherwise" in value:
                visit(value["otherwise"])
            return
        dynamic = _render_node(value)
        if dynamic is not None:
            mark("runtime-probe-required", "building-block-runtime-alternative")
            visit(value[dynamic])
            return
        mark("permanent-barrier", "building-block-unknown-definition")

    visit_target(target, params)
    return status, sorted(codes), [closure[name] for name in sorted(closure)]


def _build_block_record(document_id: str, pointer: str, index: int, item: Mapping[str, object], blocks: Mapping[str, object], *, execution_path: str, sort_path: tuple[int, ...]) -> dict[str, object]:
    target, params = item.get("buildingBlock"), item.get("params", {})
    status, codes, closure = _block_closure(target, params, blocks)
    reason = codes[0] if codes else "building-block-static-inline"
    invocation_sha = _sha(item)
    params_sha = _sha(params)
    closure_sha = _sha(closure)
    token = f"⟦{slot_token_name(target, style='building-block')}:01⟧"
    return _make_record(document_id, pointer, [index, index + 1], "building-block-invocation", status, execution_path=execution_path, reason=reason, reason_codes=codes, source_expression=token, sort_path=sort_path, identity_extra={"target": target, "building_block_token": token, "building_block_pointer": _child(pointer, index), "invocation_canonical_sha256": invocation_sha, "params_canonical_sha256": params_sha, "closure_canonical_sha256": closure_sha}, provenance={"building_blocks": [{"slot": 1, "token": token, "target": target, "source_pointer": _child(pointer, index), "status": status, "reason_codes": codes, "closure": closure}], "invocation_canonical_sha256": invocation_sha, "params_canonical_sha256": params_sha, "closure_canonical_sha256": closure_sha, "closure": closure})


def _building_block_item(value: object) -> bool:
    """Whether *value* is an invocation that can be rendered as an opaque token."""

    return isinstance(value, Mapping) and set(value).issubset({"buildingBlock", "params"}) and "buildingBlock" in value



def _building_block_has_context(array: Sequence[object], index: int) -> bool:
    """Find adjacent render context through whitespace, never through AST nodes."""

    for step in (-1, 1):
        neighbour = index + step
        while 0 <= neighbour < len(array):
            value = array[neighbour]
            if isinstance(value, str) and not value.strip():
                neighbour += step
                continue
            if _literal(value) or _render_node(value) is not None or _condition_node(value):
                return True
            break
    return False


def _nested_building_block_items(
    value: object, pointer: str
) -> list[tuple[str, Mapping[str, object]]]:
    """Capture exact render invocations without entering predicates or params.

    Callers start below each direct window atom.  An invocation is one opaque
    leaf even when its parameter object contains render-looking arrays.
    """

    if _building_block_item(value):
        assert isinstance(value, Mapping)
        return [(pointer, value)]
    if isinstance(value, list):
        return [
            pair
            for index, child in enumerate(value)
            for pair in _nested_building_block_items(child, _child(pointer, index))
        ]
    if isinstance(value, Mapping):
        dynamic = _render_node(value)
        if dynamic is not None:
            return _nested_building_block_items(value[dynamic], _child(pointer, dynamic))
        if _condition_node(value):
            return [
                pair
                for label in ("then", "otherwise")
                if label in value
                for pair in _nested_building_block_items(value[label], _child(pointer, label))
            ]
    return []


def _building_block_summary(item: Mapping[str, object], blocks: Mapping[str, object]) -> dict[str, object]:
    target, params = item.get("buildingBlock"), item.get("params", {})
    status, codes, closure = _block_closure(target, params, blocks)
    return {
        "target": target,
        "status": status,
        "reason_codes": codes,
        "closure": closure,
        "invocation_canonical_sha256": _sha(item),
        "params_canonical_sha256": _sha(params),
        "closure_canonical_sha256": _sha(closure),
    }


def _template_evidence(
    document_id: str,
    document: Mapping[str, object],
    template_specs: Sequence[object] | None = None,
) -> tuple[dict[str, dict[str, object]], int]:
    """Build boundary evidence, reusing discovery supplied by the caller.

    ``discover_templates`` is relatively expensive on the joined story.  The
    review pipeline already has the authoritative specs in hand, so accepting
    them here avoids discovering the same document a second time.  ``None``
    retains the historical standalone behavior; an explicitly supplied empty
    sequence is therefore a valid way to say that this document has no specs.
    """
    specs = (
        discover_templates(
            f"Sorcery{document_id[-1]}/body.json",
            document_id,
            {"stitches": document["stitches"]},
        )
        if template_specs is None
        else tuple(template_specs)
    )
    evidence: dict[str, dict[str, object]] = {}
    for spec in specs:
        if spec.source_pointer in evidence:
            raise ImportValidationError(f"duplicate template spec pointer: {document_id}{spec.source_pointer}")
        evidence[spec.source_pointer] = {"layout_id": spec.layout_id, "pointer": spec.source_pointer, "source_fingerprint": spec.source_fingerprint, "full_source_sentence": spec.full_source_sentence}
    return evidence, len(specs)


def _scan_execution(document_id: str, array: list[object], pointer: str, blocks: Mapping[str, object], templates: Mapping[str, Mapping[str, object]], source_barriers: Mapping[str, object], *, execution_path: str = "root", forced_probe: bool = False, forced_barrier: bool = False, project_source_barriers: bool = False, source_review_only: bool = False, sort_path: tuple[int, ...] = ()) -> list[dict[str, object]]:
    records: list[dict[str, object]] = []
    run_start: int | None = None
    run_values: list[object] = []
    run_guards: list[dict[str, object]] = []
    run_effects: list[dict[str, object]] = []
    source_controls: dict[int, dict[str, object]] = {}
    source_effects: dict[int, dict[str, object]] = {}
    source_frontiers: dict[int, dict[str, object]] = {}
    effect_members: set[int] = set()
    effect_starts: dict[int, int] = {}
    effect_continuations: dict[int, dict[str, object]] = {}
    if source_review_only:
        from .source_review_control import (
            _inspect_source_review_effect_capture, classify_source_review_control,
            classify_source_review_effect_continuation, classify_source_review_render_effect,
        )
        for index, item in enumerate(array):
            if not (isinstance(item, Mapping) and set(item) == {"doFuncs"}
                    and isinstance(item["doFuncs"], list) and len(item["doFuncs"]) == 1):
                continue
            item_pointer = _child(pointer, index)
            control = classify_source_review_control(
                item, blocks, source_pointer=item_pointer,
            )
            source_controls[index] = control
            if not control["transparent"]:
                effect = classify_source_review_render_effect(item, blocks, source_pointer=item_pointer)
                if effect is not None:
                    source_effects[index] = effect
                else:
                    frontier = classify_source_review_render_effect(
                        item, blocks, source_pointer=item_pointer, frontier=True,
                    )
                    if frontier is not None:
                        source_frontiers[index] = frontier

        def effect_member(index: int) -> bool:
            item = array[index]
            if isinstance(item, str) or index in source_effects:
                return True
            if not isinstance(item, Mapping) or "action" in item:
                return False
            item_pointer = _child(pointer, index)
            continuation = classify_source_review_effect_continuation(
                item, blocks, source_pointer=item_pointer,
            )
            if continuation is not None:
                effect_continuations[index] = continuation
                return True
            if _building_block_item(item) or _render_node(item) is not None or _condition_node(item):
                return _inspect_source_review_effect_capture(item, blocks, source_pointer=item_pointer) is not None
            return False

        for index in source_effects:
            lo, hi = index, index + 1
            while lo and effect_member(lo - 1):
                lo -= 1
            while hi < len(array) and effect_member(hi):
                hi += 1
            effect_members.update(range(lo, hi))
            effect_starts[index] = lo

    def append_source_barrier(source_fact: object, value: object) -> None:
        reason = source_fact.barrier_reason
        fact_window = source_fact.identity.window
        record = _make_record(document_id, source_fact.source_pointer, [fact_window[0], fact_window[1]], "alternative-barrier", "permanent-barrier", execution_path=source_fact.execution_path, reason=reason, source_expression=source_fact.source_expression, control_evidence=_control_evidence(value, "alternative-barrier", reason), sort_path=source_fact.source_ordinal)
        record["source_ordinal"] = list(source_fact.source_ordinal)
        records.append(record)

    def flush(end: int) -> None:
        nonlocal run_start, run_values, run_guards, run_effects
        if run_start is None:
            return
        render_values = run_values
        effect_by_index = {effect["source_index"]: effect for effect in run_effects}
        # Display a proven statement's body effect as an opaque BB slot. The
        # original doFuncs wrapper remains the source window/hash authority;
        # its discarded return value is not a second render invocation.
        if run_effects:
            render_values = [
                effect_by_index[run_start + offset]["invocation"]
                if run_start + offset in effect_by_index else value
                for offset, value in enumerate(run_values)
            ]
        control_proofs: list[dict[str, object]] = []
        if source_review_only:
            from .source_review_control import project_source_review_window
            render_values, control_proofs = project_source_review_window(
                render_values, blocks, source_pointer=pointer, start=run_start,
                allow_effect_continuations=bool(run_effects),
            )
        guard_indices = {guard["source_index"] for guard in run_guards}
        if run_guards:
            render_values = [
                {"condition": value["condition"], "then": [], "otherwise": []}
                if run_start + offset in guard_indices else value
                for offset, value in enumerate(run_values)
            ]
            omitted_controls = {proof["source_index"] for proof in control_proofs}
            render_values = [value for offset, value in enumerate(render_values)
                             if run_start + offset not in omitted_controls]
        omitted_indices = {proof["source_index"] for proof in control_proofs}
        literals = any(_literal(value) for value in render_values)
        block_items = [value for value in render_values if _building_block_item(value)]
        block_summaries = [_building_block_summary(value, blocks) for value in block_items]
        nested_invocations = [
            pair
            for offset, value in enumerate(run_values)
            if run_start + offset not in omitted_indices | guard_indices | effect_by_index.keys() and not _building_block_item(value)
            for pair in _nested_building_block_items(value, _child(pointer, run_start + offset))
        ]
        nested_summaries = [
            {**_building_block_summary(value, blocks), "source_pointer": invocation_pointer}
            for invocation_pointer, value in nested_invocations
        ]
        direct = any(_render_node(value) is not None or _condition_node(value) for value in render_values) or bool(block_items)
        # BuildingBlock invocations are opaque source placeholders.  Their
        # transitive closure determines whether the containing window requires
        # a runtime probe or is a permanent barrier; do not expose parameters
        # or executable definition JSON in source_expression.
        unsafe = forced_barrier or any(_unsafe_dynamic(value, blocks) for value in render_values if not isinstance(value, str) and not _building_block_item(value))
        unsafe_predicate = any(
            _has_non_read_only_condition(value, blocks)
            for value in render_values
            if not isinstance(value, str) and not _building_block_item(value)
        )
        # A forced barrier originates from an enclosing unsafe predicate.  Do
        # not relabel nested child windows as a new local predicate failure;
        # retain the parent stop while allowing ordinary pure children to keep
        # their existing probe disposition when reached independently.
        local_unsafe_predicate = unsafe_predicate and not forced_barrier
        kind, disposition, reason = "render-fragment", "no-template-needed", None
        identity_extra: dict[str, object] | None = None
        provenance: dict[str, object] | None = None
        if block_summaries:
            severity = {"no-template-needed": 0, "runtime-probe-required": 1, "permanent-barrier": 2}
            status = max((str(summary["status"]) for summary in block_summaries), key=lambda value: severity[value])
            codes = sorted({code for summary in block_summaries for code in summary["reason_codes"]})
            # An opaque invocation cannot mask an unsafe sibling expression in
            # the same render run.  Preserve the hard stop from non-BuildingBlock
            # content even when the block closure itself is static.
            if unsafe:
                status = "permanent-barrier"
                codes = sorted({*codes, "nested-effect-or-unknown"})
                if local_unsafe_predicate:
                    codes = sorted({*codes, "non-read-only-condition"})
            if status == "permanent-barrier":
                kind, disposition = "render-window-barrier", "permanent-barrier"
            elif status == "runtime-probe-required":
                kind, disposition = "building-block-render-window", "runtime-probe-required"
            else:
                kind, disposition = "building-block-render-window", "no-template-needed"
            reason = codes[0] if codes else "building-block-static-inline"
            # Bind each opaque target to its RFC6901 invocation pointer.  This
            # remains stable even when surrounding literals are coalesced.
            invocation_ids = []
            summary_index = 0
            assert run_start is not None
            for offset, value in enumerate(run_values):
                effect = effect_by_index.get(run_start + offset)
                if effect is not None:
                    value = effect["invocation"]
                if run_start + offset in omitted_indices or not _building_block_item(value):
                    continue
                summary = block_summaries[summary_index]
                summary_index += 1
                slot_number = summary_index
                token = f"⟦{slot_token_name(summary['target'], style='building-block')}:{slot_number:02d}⟧"
                summary["slot"] = slot_number
                summary["token"] = token
                summary["source_pointer"] = (effect["invocation_pointer"] if effect is not None
                                             else _child(pointer, run_start + offset))
                invocation_id = {"slot": slot_number, "token": token, "target": summary["target"], "source_pointer": summary["source_pointer"]}
                if effect is not None:
                    summary["invocation_kind"] = "doFuncs-body-effect"
                    summary["wrapper_pointer"] = effect["source_pointer"]
                    invocation_id.update({"invocation_kind": "doFuncs-body-effect",
                                          "wrapper_pointer": effect["source_pointer"]})
                invocation_ids.append(invocation_id)
            identity_extra = {"building_blocks": invocation_ids}
            if len(invocation_ids) == 1:
                identity_extra.update({"target": invocation_ids[0]["target"], "building_block_token": invocation_ids[0]["token"], "building_block_pointer": invocation_ids[0]["source_pointer"]})
            provenance = {"building_blocks": block_summaries}
        elif unsafe:
            # Unsafe descendants remain a runtime barrier. The source-only
            # coverage adapter can still retain this exact visible window as
            # opaque review slots without promoting it to a runtime probe.
            kind, disposition = "render-window-barrier", "permanent-barrier"
            reason = "non-read-only-condition" if local_unsafe_predicate else "nested-effect-or-unknown"
        elif forced_probe or any(_condition_node(value) for value in render_values):
            kind, disposition = "conditional-render-window", "runtime-probe-required"
        elif literals and direct:
            kind, disposition = "render-window", "templateable"
        if nested_summaries:
            # Nested invocations belong to the captured direct dynamic slot,
            # not to the parent direct-slot vector. Preserve their independent
            # exact call/params/closure proof while retaining runtime barriers.
            identity_extra = {} if identity_extra is None else identity_extra
            identity_extra["nested_building_blocks"] = [
                {
                    key: summary[key]
                    for key in (
                        "target", "source_pointer", "invocation_canonical_sha256",
                        "params_canonical_sha256", "closure_canonical_sha256",
                    )
                }
                for summary in nested_summaries
            ]
            provenance = {} if provenance is None else provenance
            provenance["nested_building_blocks"] = nested_summaries
        if control_proofs:
            provenance = {} if provenance is None else provenance
            provenance["source_review_controls"] = control_proofs
        if run_guards:
            provenance = {} if provenance is None else provenance
            provenance["source_review_guards"] = run_guards
        if run_effects:
            provenance = {} if provenance is None else provenance
            provenance["source_review_render_effects"] = run_effects
            frame = _inspect_source_review_effect_capture(
                run_values, blocks, source_pointer=pointer, source_start=run_start,
            )
            if frame is None:
                raise ImportValidationError("source effect frame lost its complete native source capture: " + pointer)
            provenance["source_review_effect_frame"] = frame
        evidence = templates.get(pointer)
        visible = (
            _semantic_building_block_expression(render_values, blocks)
            if block_summaries or nested_summaries
            else _visible_expression(render_values)
        )
        if run_guards:
            visible = _visible_expression([
                "" if run_start + offset in guard_indices else value
                for offset, value in enumerate(run_values)
                if run_start + offset not in omitted_indices
            ])
        captured_path = str(run_guards[0]["execution_path"]) if run_guards else execution_path
        captured = _make_record(document_id, pointer, [run_start, end], kind, disposition, execution_path=captured_path, reason=reason, reason_codes=codes if block_summaries else None, source_expression=visible, evidence=evidence, provenance=provenance, identity_extra=identity_extra, sort_path=sort_path)
        if run_guards or run_effects:
            captured["window_canonical_sha256"] = _sha(run_values)
            captured["window_structure_fingerprint"] = canonical_structure_fingerprint(run_values)
        records.append(captured)
        run_start, run_values, run_guards, run_effects = None, [], [], []

    for index, item in enumerate(array):
        item_pointer = _child(pointer, index)
        if index in source_frontiers:
            # A control frontier is an atomic source statement, not a promise
            # that the caller continues. Do not consume any prefix/suffix or
            # move a nested BB argument into an independently evaluated slot.
            flush(index)
            frontier = {**source_frontiers[index], "source_index": index,
                        "invocation_kind": "doFuncs-statement-body-effect-frontier"}
            statement = frontier["statement"]
            target = statement.get("buildingBlock")
            label = slot_token_name(target, style="building-block") if isinstance(target, str) else "StatementBodyEffect"
            token = f"⟦{label}:01⟧"
            slot = {
                "slot": 1, "token": token, "source_pointer": frontier["statement_pointer"],
                "source_node": deepcopy(statement), "source_node_sha256": frontier["statement_canonical_sha256"],
                "invocation_kind": frontier["invocation_kind"], "wrapper_pointer": item_pointer,
                **({"target": target} if isinstance(target, str) else {}),
            }
            record = _make_record(
                document_id, pointer, [index, index + 1], "render-window-barrier", "permanent-barrier",
                execution_path=execution_path, reason="source-only-opaque-statement-control-frontier",
                source_expression=token, sort_path=sort_path,
                identity_extra={"source_statement_effects": [slot]},
                provenance={"source_review_effect_frontiers": [frontier],
                            "source_review_frontier_caller": {
                                "source_pointer": pointer, "source_sha256": _sha(array),
                                "source_structure_fingerprint": canonical_structure_fingerprint(array),
                                "source_window": [0, len(array)], "atomic_statement_window": [index, index + 1],
                                "base_execution_path": execution_path,
                            }},
            )
            record["window_canonical_sha256"] = _sha(array[index:index + 1])
            record["window_structure_fingerprint"] = canonical_structure_fingerprint(array[index:index + 1])
            records.append(record)
            continue
        if source_review_only and run_effects and index not in effect_members:
            flush(index)
        if source_review_only and run_guards and is_body_sentence_boundary(item):
            flush(index)
        if source_review_only and isinstance(item, Mapping):
            control_proof = source_controls.get(index)
            if control_proof is None:
                control_proof = classify_source_review_control(item, blocks, source_pointer=item_pointer)
            if index in effect_members and (control_proof["transparent"] or index in effect_continuations):
                # A completed sentence or leading state update does not bank
                # native output. Preserve it in the exact effect component;
                # only its proven non-body projection is omitted for display.
                if run_start is None:
                    run_start = index
                run_values.append(item)
                continue
            if control_proof["transparent"]:
                # Transparent is a source proof, not a native flush claim. A
                # leading effect has no left prose to reconnect; explicit
                # complete fixed prose also keeps its independent owner.
                previous = next((value for value in reversed(run_values)
                                 if isinstance(value, str) and value.strip()), None)
                completed_fixed = (isinstance(previous, str) and (
                    previous.strip().endswith((".", "!", "?", ".'", '!"', '?"', '."', "!'", "?'"))
                    or is_body_sentence_boundary(previous)
                ) and bool(run_values) and isinstance(run_values[-1], str))
                if run_start is not None and not completed_fixed:
                    run_values.append(item)
                    continue
                flush(index)
                control_proof["source_index"] = index
                records.append(_make_record(
                    document_id, pointer, [index, index + 1],
                    "hard-control-barrier", "permanent-barrier",
                    execution_path=execution_path,
                    reason="source-review-transparent-independent-boundary",
                    source_expression="",
                    provenance={"source_review_controls": [control_proof]},
                    sort_path=sort_path,
                ))
                continue
            effect = source_effects.get(index)
            if effect is not None:
                # A guard owns fixed continuation only. Never smuggle a new
                # dynamic effect into that separate guarded execution path.
                if run_guards:
                    flush(index)
                lo = effect_starts[index]
                if run_start is not None and run_start < lo:
                    tail = run_values[lo - run_start:]
                    run_values = run_values[:lo - run_start]
                    flush(lo)
                    run_start, run_values = (lo if tail else None), tail
                if run_start is None:
                    run_start = index
                effect["source_index"] = index
                run_effects.append(effect)
                run_values.append(item)
                continue
            if run_guards:
                # The narrow guard contract owns fixed continuation and
                # transparent source controls only, not later dynamics.
                flush(index)
            from .source_review_control import classify_source_review_guard
            guard = classify_source_review_guard(
                item, blocks, source_pointer=item_pointer, source_index=index,
                base_execution_path=execution_path,
            )
            # Only an existing partial run and an immediate source-visible
            # continuation may be guarded. Never join two conditions or a
            # second guard; the default scanner still stops at this if.
            previous = run_values[-1] if run_values else None
            completed = isinstance(previous, str) and previous.strip().endswith((".", "!", "?", ".'", '!"', '?"', '."', "!'", "?'"))
            following = array[index + 1] if index + 1 < len(array) else None
            fixed_context = guard is not None and all(isinstance(value, str) or classify_source_review_control(
                value, blocks, source_pointer=_child(pointer, run_start + offset if run_start is not None else offset)
            )["transparent"] for offset, value in enumerate(run_values))
            if (guard is not None and run_start is not None and not run_guards
                    and fixed_context and not completed and isinstance(following, str)
                    and following.strip() and not is_body_sentence_boundary(following)):
                # A guarded sentence starts after an explicit source paragraph
                # marker, not at unrelated preceding fixed prose. Runtime
                # markup capture is unchanged; this trims only the guard view.
                markers = [offset for offset, value in enumerate(run_values)
                           if is_body_sentence_boundary(value)]
                if markers:
                    cut = markers[-1] + 1
                    tail = run_values[cut:]
                    tail_start = run_start + cut
                    run_values = run_values[:cut]
                    flush(tail_start)
                    run_start, run_values = (tail_start if tail else None), tail
                if run_values and any(_literal(value) for value in run_values):
                    run_values.append(item)
                    run_guards.append(guard)
                    continue
        if project_source_barriers:
            source_fact = source_barriers.get(item_pointer)
            if (source_fact is not None and not _condition_node(item)
                    and _render_node(item) is None
                    and not (source_review_only and _building_block_item(item))):
                flush(index)
                append_source_barrier(source_fact, item)
                continue
        # HTML paragraph markers are ordinary fixed literals. Only an AST
        # control/ownership boundary may end this render window.
        dynamic = _render_node(item)
        condition = _condition_node(item)
        terminal_branch = (condition or dynamic is not None or _building_block_item(item)) and body_window_may_exit(item, blocks)
        if terminal_branch:
            # Opaque text slots cannot propagate a branch exit to the parent
            # fixed skeleton. Keep the wrapper boundary and scan its arms.
            flush(index)
            reason = "dynamic-branch-early-exit-or-unproved-continuation"
            records.append(_make_record(
                document_id, pointer, [index, index + 1],
                "hard-control-barrier", "permanent-barrier",
                execution_path=execution_path, reason=reason,
                source_expression="", control_evidence=_control_evidence(
                    item, "hard-control-barrier", reason,
                ), sort_path=sort_path,
            ))
        if condition and not terminal_branch and not has_body_visible_output(item):
            # A predicate whose branches contain only controls has no body
            # slot. It is an execution boundary, even when the predicate is
            # read-only: joining prose across it would swallow an effect or a
            # divert and manufacture a window that the runtime never emits.
            flush(index)
            reason = "condition-control-only"
            records.append(_make_record(
                document_id, pointer, [index, index + 1],
                "hard-control-barrier", "permanent-barrier",
                execution_path=execution_path, reason=reason,
                source_expression="", control_evidence=_control_evidence(
                    item, "hard-control-barrier", reason,
                ), sort_path=sort_path,
            ))
            continue
        block_merge = False
        if _building_block_item(item):
            # Keep an invocation-only boundary record for provenance.  Coalesce
            # it into a render window only when adjacent visible/dynamic source
            # gives us surrounding text to preserve.
            # The default inventory retains runtime/SourceFacts boundaries.
            # A separate source-review scan may capture even an effectful or
            # parameterized invocation as one opaque direct source slot; it
            # does not make that invocation runtime-safe or execute it.
            block_merge = not terminal_branch and (source_review_only or _building_block_has_context(array, index))
        if isinstance(item, str) or dynamic is not None or condition or block_merge:
            if not terminal_branch:
                if run_start is None:
                    run_start = index
                run_values.append(item)
            if dynamic is not None:
                assert isinstance(item, Mapping)
                alternatives = item[dynamic]
                assert isinstance(alternatives, list)
                alternative_pointer = _child(_child(pointer, index), dynamic)
                for alternative_index, alternative in enumerate(alternatives):
                    alternative_path = f"{execution_path}/{dynamic}/{alternative_index}"
                    alternative_sort = (*sort_path, index, 0, alternative_index)
                    if isinstance(alternative, list):
                        records.extend(_scan_execution(document_id, alternative, _child(alternative_pointer, alternative_index), blocks, templates, source_barriers, execution_path=alternative_path, forced_probe=True, forced_barrier=forced_barrier or _has_non_read_only_condition(alternative, blocks), project_source_barriers=True, source_review_only=source_review_only, sort_path=alternative_sort))
                    elif isinstance(alternative, str):
                        if not is_body_sentence_boundary(alternative):
                            records.append(_make_record(document_id, alternative_pointer, [alternative_index, alternative_index + 1], "alternative-string", "no-template-needed", execution_path=alternative_path, source_expression=alternative, sort_path=(*sort_path, index, 0)))
                    else:
                        fact_pointer = _child(alternative_pointer, alternative_index)
                        source_fact = source_barriers.get(fact_pointer)
                        if source_fact is None:
                            raise ImportValidationError(
                                f"SourceFacts has no alternative barrier: "
                                f"{document_id}{fact_pointer}"
                            )
                        else:
                            append_source_barrier(source_fact, alternative)
            if condition:
                assert isinstance(item, Mapping)
                for label in ("then", "otherwise"):
                    child = item.get(label)
                    if isinstance(child, list):
                        label_index = tuple(item).index(label)
                        records.extend(_scan_execution(document_id, child, _child(_child(pointer, index), label), blocks, templates, source_barriers, execution_path=f"{execution_path}/{label}", forced_probe=True, forced_barrier=forced_barrier or not is_read_only_condition(item.get("condition"), blocks, mode="probe"), project_source_barriers=project_source_barriers, source_review_only=source_review_only, sort_path=(*sort_path, index, label_index)))
                    elif child is not None and not is_body_sentence_boundary(child):
                        reason = "condition-branch-not-array"
                        records.append(_make_record(document_id, pointer, [index, index + 1], "conditional-non-list", "permanent-barrier", execution_path=execution_path, reason=reason, source_expression=_visible_expression(child), control_evidence=_control_evidence(child, "conditional-non-list", reason), sort_path=sort_path))
            continue
        flush(index)
        if isinstance(item, Mapping) and set(item) & _HARD:
            hard = sorted(set(item) & _HARD)
            reason = f"hard-control:{hard[0]}"
            records.append(_make_record(document_id, pointer, [index, index + 1], "hard-control-barrier", "permanent-barrier", execution_path=execution_path, reason=reason, source_expression=_visible_expression(item), control_evidence=_control_evidence(item, "hard-control-barrier", reason), sort_path=sort_path))
        elif isinstance(item, Mapping) and set(item).issubset({"buildingBlock", "params"}) and "buildingBlock" in item:
            records.append(_build_block_record(document_id, pointer, index, item, blocks, execution_path=execution_path, sort_path=sort_path))
        elif isinstance(item, Mapping):
            if project_source_barriers:
                raise ImportValidationError(f"SourceFacts has no nested alternative barrier: {document_id}{item_pointer}")
            reason = "unknown-mapping"
            records.append(_make_record(document_id, pointer, [index, index + 1], "hard-control-barrier", "permanent-barrier", execution_path=execution_path, reason=reason, source_expression=_visible_expression(item), control_evidence=_control_evidence(item, "hard-control-barrier", reason), sort_path=sort_path))
        else:
            if project_source_barriers:
                raise ImportValidationError(f"SourceFacts has no nested alternative barrier: {document_id}{item_pointer}")
            reason = "bare-or-unknown-list"
            records.append(_make_record(document_id, pointer, [index, index + 1], "bare-or-unknown-list-barrier", "permanent-barrier", execution_path=execution_path, reason=reason, source_expression=_visible_expression(item), control_evidence=_control_evidence(item, "bare-or-unknown-list-barrier", reason), sort_path=sort_path))
    flush(len(array))
    if source_frontiers:
        for record in records:
            record_pointer = str(record["source_pointer"])
            if record_pointer == pointer:
                first = record["window"][0]
            elif record_pointer.startswith(pointer.rstrip("/") + "/"):
                relative = record_pointer[len(pointer.rstrip("/")) + 1:].split("/", 1)[0]
                if not relative.isdigit():
                    continue
                first = int(relative)
            else:
                continue
            guards = [{
                "proof_kind": "original-statement-continuation-dependency-v1",
                "effect_source_pointer": proof["source_pointer"],
                "effect_source_sha256": proof["source_sha256"],
                "effect_statement_pointer": proof["statement_pointer"],
                "effect_statement_sha256": proof["statement_canonical_sha256"],
                "effect_frontier_certificate_sha256": _sha(proof),
                "caller_source_pointer": pointer, "caller_source_sha256": _sha(array),
                "base_execution_path": execution_path,
                "continuation_condition": "original-statement-returned-without-divert",
            } for index, proof in source_frontiers.items() if index < first]
            if guards:
                provenance = record.setdefault("provenance", {})
                provenance["source_review_continuation_guards"] = guards
    return records


def _scan_stitches(
    document_id: str,
    document: Mapping[str, object],
    template_specs: Sequence[object] | None = None,
    *,
    source_review_only: bool = False,
) -> tuple[list[dict[str, object]], int]:
    stitches = document.get("stitches")
    if not isinstance(stitches, Mapping):
        raise ImportValidationError(f"body render document has no joined stitches: {document_id}")
    blocks = document.get("buildingBlocks")
    blocks = blocks if isinstance(blocks, Mapping) else {}
    from .source_facts import analyze_source_facts

    source_facts = analyze_source_facts(
        document,
        document_id=document_id,
        relative_path=f"Sorcery{document_id[-1]}/body.json",
    )
    source_barriers = {
        fact.source_pointer: fact
        for fact in source_facts.facts
        if fact.barrier and fact.source_pointer.startswith("/stitches/")
    }
    templates, template_count = _template_evidence(
        document_id, document, template_specs
    )
    records: list[dict[str, object]] = []

    def walk(value: object, pointer: str, path: tuple[int, ...]) -> None:
        if isinstance(value, list):
            records.extend(_scan_execution(document_id, value, pointer, blocks, templates, source_barriers, source_review_only=source_review_only, sort_path=path))
            return
        if not isinstance(value, Mapping):
            return
        for key_index, (key, child) in enumerate(value.items()):
            if key == "content" and isinstance(child, list):
                records.extend(_scan_execution(document_id, child, _child(pointer, "content"), blocks, templates, source_barriers, source_review_only=source_review_only, sort_path=(*path, key_index)))
                continue
            if key in {"params", "effect"} or (key == "condition" and "then" in value):
                continue
            if isinstance(child, (Mapping, list)):
                walk(child, _child(pointer, key), (*path, key_index))

    stitches_index = tuple(document).index("stitches")
    for name_index, (name, stitch) in enumerate(stitches.items()):
        walk(stitch, _child("/stitches", name), (stitches_index, name_index))
    record_pointers = {str(record["source_pointer"]) for record in records}
    for pointer in templates:
        if pointer not in record_pointers:
            raise ImportValidationError(f"template evidence has no boundary: {document_id}{pointer}")
    return records, template_count


def build_building_block_source_review_records(
    document_id: str, joined_document: Mapping[str, object],
) -> list[dict[str, object]]:
    """Discover opaque BB review windows separately from runtime inventory.

    SourceFacts may stop runtime capture at a parameterized/effectful call,
    even though that *source node* occupies one direct body slot between its
    surrounding literals. Review materialization needs that exact source
    window, not permission to execute or publish the call. This second scan
    preserves direct caller controls and state-only predicate boundaries and
    visits each branch/alternative independently. It never enters predicate
    or parameter trees as body slots and never expands a BB definition.

    Consume these records only for BB review candidate materialization. They
    are deliberately not appended by ``_assemble_body_render_inventory`` and
    must not be passed to runtime invocation admission. The default runtime
    inventory is unchanged, including its original closure dispositions.
    """
    if document_id not in {"s1", "s2"} or not isinstance(joined_document, Mapping):
        raise ImportValidationError("BB source review requires a joined s1/s2 document")
    scanned, _ = _scan_stitches(
        document_id, joined_document, (), source_review_only=True,
    )
    records: list[dict[str, object]] = []
    for record in scanned:
        identity = record["identity"]
        provenance = record.get("provenance")
        controls = provenance.get("source_review_controls") if isinstance(provenance, Mapping) else None
        guards = provenance.get("source_review_guards") if isinstance(provenance, Mapping) else None
        if not isinstance(identity, Mapping) or (
            not any(identity.get(key) for key in ("building_blocks", "nested_building_blocks", "source_statement_effects"))
            and not ((controls or guards) and record["boundary_kind"] != "hard-control-barrier")
        ):
            continue
        review = dict(record)
        review["identity"] = {**identity, "boundary_kind": "building-block-source-review-window"}
        review.update({
            "boundary_kind": "building-block-source-review-window",
            "disposition": "source-review-only",
            "runtime_boundary_kind": record["boundary_kind"],
            "runtime_disposition": record["disposition"],
            "evidence_scope": "source-only",
            "source_only": True,
            "publication": "review-only",
            "runtime_runnable": False,
            "runtime_probe_evidence_bound": False,
            "runtime_publication_claim": False,
        })
        records.append(review)
    return records


def _pointer_sort_path(document: object, pointer: str) -> tuple[int, ...]:
    return source_pointer_ordinal(document, pointer)


def _branch_records(frozen_inventory: Mapping[str, object], audit: BranchFlushAudit, documents: Mapping[str, object]) -> list[dict[str, object]]:
    """Bind the current AST audit to the persisted inventory provenance.

    ``audit_branch_flush`` intentionally reports drift in old inventory data
    without changing the current-source classification.  The body inventory,
    however, must not silently publish records when its persisted provenance
    is malformed or no longer names exactly the audited windows.  Keep the
    drift diagnostics available on ``BranchFlushAudit`` while enforcing this
    one-to-one identity/classification binding here.
    """
    # Validate the root before using Mapping methods.  Callers that load a
    # malformed JSON value (for example ``null`` or a list) should receive the
    # same actionable validation error as any other malformed inventory,
    # rather than an incidental ``AttributeError`` from ``.get`` below.
    if not isinstance(frozen_inventory, Mapping):
        raise ImportValidationError("branch-flush inventory root must be an object")
    schema_version = frozen_inventory.get("schema_version")
    if (
        isinstance(schema_version, bool)
        or not isinstance(schema_version, int)
        or schema_version != 1
    ):
        raise ImportValidationError("unsupported branch-flush inventory")
    raw_by_identity: dict[tuple[str, str, tuple[int, int]], tuple[str, Mapping[str, object]]] = {}
    for label in ("accepted", "excluded"):
        rows = frozen_inventory.get(label)
        if not isinstance(rows, list):
            raise ImportValidationError(f"branch-flush inventory {label} must be an array")
        for raw in rows:
            if not isinstance(raw, Mapping):
                raise ImportValidationError("branch-flush record must be an object")
            try:
                doc, pointer, window, _, _ = _parse_branch_record(raw, label)
            except ImportValidationError as exc:
                raise ImportValidationError("branch-flush record is invalid") from exc
            identity = (doc, pointer, window)
            if identity in raw_by_identity:
                raise ImportValidationError("duplicate branch-flush identity")
            raw_by_identity[identity] = (label, raw)
    audited = [("accepted", item) for item in audit.accepted] + [("excluded", item) for item in audit.excluded]
    audited_identities = [
        (item.document, item.source_pointer, item.window)
        for _, item in audited
    ]
    if len(audited_identities) != len(set(audited_identities)):
        raise ImportValidationError("duplicate audited branch-flush identity")
    frozen_identities = set(raw_by_identity)
    audited_identity_set = set(audited_identities)
    if frozen_identities != audited_identity_set:
        missing = audited_identity_set - frozen_identities
        extra = frozen_identities - audited_identity_set
        raise ImportValidationError(
            "branch-flush validated audit does not exactly match frozen identities "
            f"(current={len(audited_identity_set)} frozen={len(frozen_identities)} "
            f"missing={len(missing)} extra={len(extra)})"
        )
    # A current-source audit may legitimately reclassify an unchanged window;
    # ``audit_branch_flush`` records that as inventory drift.  A caller that
    # supplies an audit without that explicit drift evidence must still prove
    # its classifications against the frozen provenance below.
    classification_drift_reported = any(
        str(entry).startswith("classification:")
        for entry in audit.inventory_drift
    )
    result: list[dict[str, object]] = []
    for audited_label, item in audited:
        label, raw = raw_by_identity[(item.document, item.source_pointer, item.window)]
        if label != audited_label and not classification_drift_reported:
            raise ImportValidationError("branch-flush validated classification differs from frozen identity")
        # The current audited label is authoritative for disposition.  Frozen
        # labels remain provenance and are only used for the identity binding
        # above; an excluded row is never upgraded by its reason text.
        effective_label = audited_label
        audit_reason = getattr(item, "reason", None)
        reason = "accepted-abi-not-runtime-proven" if effective_label == "accepted" else str(audit_reason or "")
        disposition = "runtime-probe-required" if effective_label == "accepted" else "permanent-barrier"
        document = documents.get(item.document)
        if not isinstance(document, Mapping):
            raise ImportValidationError(f"branch-flush document is missing: {item.document}")
        try:
            content = resolve_pointer(document, item.source_pointer)
        except (KeyError, IndexError, TypeError, ValueError) as exc:
            raise ImportValidationError(f"branch-flush source pointer is missing: {item.document}{item.source_pointer}") from exc
        start, end = item.window
        if not isinstance(content, list) or start < 0 or end <= start or end > len(content):
            raise ImportValidationError(f"branch-flush window is stale: {item.document}{item.source_pointer}")
        source_window = content[start:end]
        source_expression = _visible_expression(source_window)
        if not source_expression.strip():
            raise ImportValidationError(f"branch-flush window has no visible source expression: {item.document}{item.source_pointer}")
        frozen_fingerprint = raw.get("source_fingerprint")
        evidence = {
            "audit_source_fingerprint": item.source_fingerprint,
            "frozen_source_fingerprint": frozen_fingerprint,
            "frozen_reason": raw.get("reason"),
            "window_canonical_sha256": _sha(source_window),
            "window_structure_fingerprint": canonical_structure_fingerprint(source_window),
            "backend_evidence": {"scope": "source-only", "runtime_probe_evidence_bound": False, "publication_claim": False, "reason": "requires-exact-runtime-probe"},
        }
        control_reason = "branch-flush-window-machine-structure"
        result.append(_make_record(item.document, item.source_pointer, list(item.window), "branch-flush-window", disposition, reason=reason, source_expression=source_expression, evidence=evidence, control_evidence=_control_evidence(source_window, "branch-flush-window", control_reason), sort_path=_pointer_sort_path(document, item.source_pointer)))
    return result


def _record_key(record: Mapping[str, object]) -> tuple[object, ...]:
    window = record["window"]
    assert isinstance(window, list)
    return (0 if record["document_id"] == "s1" else 1, record["_sort_path"], tuple(window), str(record["boundary_kind"]), str(record["execution_path"]), _sha(record["identity"]))


def _summary_counts(records: list[Mapping[str, object]]) -> tuple[dict[str, int], dict[str, int], dict[str, int]]:
    per_document = Counter(str(record["document_id"]) for record in records)
    boundary_kind = Counter(str(record["boundary_kind"]) for record in records)
    reason = Counter(str(record["reason"]) for record in records if record.get("reason") is not None)
    return (dict(sorted(per_document.items())), dict(sorted(boundary_kind.items())), dict(sorted(reason.items())))


def _public_record_key(record: Mapping[str, object]) -> tuple[object, ...]:
    window = record["window"]
    assert isinstance(window, list)
    source_ordinal = record["source_ordinal"]
    assert isinstance(source_ordinal, list)
    return (0 if record["document_id"] == "s1" else 1, tuple(source_ordinal), tuple(window), str(record["boundary_kind"]), str(record["execution_path"]), _sha(record["identity"]))


def _assemble_body_render_inventory(
    documents: Mapping[str, object],
    frozen_inventory: Mapping[str, object],
    branch_audit: BranchFlushAudit,
    template_specs: Mapping[str, Sequence[object]] | None = None,
) -> tuple[dict[str, object], dict[str, object]]:
    if set(documents) != {"s1", "s2"} or not all(isinstance(value, Mapping) for value in documents.values()):
        raise ImportValidationError("body render inventory requires joined s1 and s2 documents")
    scanned = [
        _scan_stitches(
            document_id,
            documents[document_id],
            None if template_specs is None else template_specs.get(document_id),
        )
        for document_id in ("s1", "s2")
    ]
    records = [record for document_records, _ in scanned for record in document_records]
    audit = branch_audit
    records.extend(_branch_records(frozen_inventory, audit, documents))
    records.sort(key=_record_key)
    for record in records:
        record.pop("_sort_path", None)
    identities = [json.dumps(record["identity"], ensure_ascii=False, sort_keys=True) for record in records]
    if len(identities) != len(set(identities)):
        raise ImportValidationError("duplicate body render boundary identity")
    counts = Counter(str(record["disposition"]) for record in records)
    per_document_counts, boundary_kind_counts, reason_counts = _summary_counts(records)
    template_counts = {document_id: count for document_id, (_, count) in zip(("s1", "s2"), scanned)}
    report: dict[str, object] = {"schema": "sorcery-body-render-boundary-inventory/v1", "evidence_scope": "source-only", "runtime_probe_evidence_bound": False, "runtime_publication_claim": False, "boundary_records": len(records), "disposition_counts": {name: counts[name] for name in _DISPOSITIONS}, "per_document_counts": per_document_counts, "boundary_kind_counts": boundary_kind_counts, "reason_counts": reason_counts, "records": records, "input_evidence": {"joined_document_canonical_sha256": {doc: _sha(documents[doc]) for doc in ("s1", "s2")}, "frozen_inventory_canonical_sha256": _sha(frozen_inventory)}, "review_evidence": {"authoritative_templates": {"per_document": template_counts, "total": sum(template_counts.values())}, "branch_universe": len(audit.accepted) + len(audit.excluded), "branch_accepted": len(audit.accepted), "branch_excluded": len(audit.excluded), "branch_inventory_drift": list(audit.inventory_drift), "branch_inventory_diagnostic": audit.inventory_diagnostic}}
    report["canonical_sha256"] = _sha(report)
    focus_records = [record for record in records if record["disposition"] in {"templateable", "runtime-probe-required"}]
    selected_barriers: set[tuple[str, str]] = set()
    selected_no_template: set[str] = set()
    for record in records:
        if record["disposition"] == "permanent-barrier":
            key = (str(record["document_id"]), str(record.get("reason", "")))
            if key not in selected_barriers:
                focus_records.append(record); selected_barriers.add(key)
        elif record["disposition"] == "no-template-needed" and str(record["document_id"]) not in selected_no_template:
            focus_records.append(record); selected_no_template.add(str(record["document_id"]))
    focus_records.sort(key=_public_record_key)
    focus_document_counts, focus_boundary_kind_counts, focus_reason_counts = _summary_counts(focus_records)
    focus = {"schema": "sorcery-body-render-boundary-focus/v1", "evidence_scope": "source-only", "runtime_probe_evidence_bound": False, "runtime_publication_claim": False, "inventory_canonical_sha256": report["canonical_sha256"], "input_evidence": report["input_evidence"], "boundary_records": len(focus_records), "disposition_counts": {name: sum(record["disposition"] == name for record in focus_records) for name in _DISPOSITIONS}, "per_document_counts": focus_document_counts, "boundary_kind_counts": focus_boundary_kind_counts, "reason_counts": focus_reason_counts, "records": focus_records}
    return report, focus


def build_body_render_inventory(
    documents: Mapping[str, object],
    frozen_inventory: Mapping[str, object],
    template_specs: Mapping[str, Sequence[object]] | None = None,
) -> tuple[dict[str, object], dict[str, object]]:
    """Assemble review records from the current branch AST audit."""

    return _assemble_body_render_inventory(
        documents,
        frozen_inventory,
        audit_branch_flush(documents, frozen_inventory),
        template_specs,
    )


def _capture_story_snapshot(source_root: Path) -> tuple[dict[str, object], dict[str, str], str]:
    """Read the four source files once and return their documents, per-file digests and tree digest."""
    documents: dict[str, object] = {}
    hashes: dict[str, str] = {}
    source_tree_digest = hashlib.sha256()
    for number in (1, 2):
        tree = source_root / f"s{number}_stub"
        main_path, ink_path = tree / f"Sorcery{number}.json", tree / f"Sorcery{number}.inkcontent"
        try:
            main_bytes, ink_bytes = main_path.read_bytes(), ink_path.read_bytes()
            main = json.loads(main_bytes.decode("utf-8"))
            indexed = main.get("indexed-content") if isinstance(main, Mapping) else None
            if not isinstance(indexed, Mapping) or indexed.get("filename") != ink_path.name:
                raise ImportValidationError(f"invalid indexed-content in {main_path}")
            documents[f"s{number}"] = join_story(main, ink_bytes)
        except ImportValidationError:
            raise
        except (OSError, UnicodeError, json.JSONDecodeError, ValueError) as exc:
            raise ImportValidationError(f"invalid authoritative story source: {main_path}") from exc
        for path, data in ((main_path, main_bytes), (ink_path, ink_bytes)):
            relative = path.relative_to(source_root).as_posix().encode("utf-8")
            # Length-prefix each raw payload so the direct stream remains
            # unambiguous even if a source file contains NUL bytes.
            source_tree_digest.update(relative)
            source_tree_digest.update(b"\0")
            source_tree_digest.update(len(data).to_bytes(8, "big"))
            source_tree_digest.update(data)
            hashes[path.relative_to(source_root).as_posix()] = hashlib.sha256(data).hexdigest()
    return documents, dict(sorted(hashes.items())), source_tree_digest.hexdigest()


def _overlap(left: Path, right: Path) -> bool:
    return left == right or left.is_relative_to(right) or right.is_relative_to(left)


def _unsafe_output(output: Path, source: Path, inventory: Path) -> bool:
    return any(_overlap(output, input_path) for input_path in (source, inventory, inventory.parent))


def _report_bytes(report: Mapping[str, object]) -> tuple[bytes, bytes]:
    from packages.packager.template_compiler import _text_report

    return (json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True).encode("utf-8") + b"\n", _text_report(report).encode("utf-8"))


def _rename_staging(staging: Path, output: Path) -> None:
    if os.name != "nt":
        raise OSError("body render atomic no-replace publication requires Windows")
    os.rename(staging, output)


def write_body_render_inventory(source_root: Path, branch_flush_inventory: Path, output_dir: Path) -> dict[str, object]:
    source = Path(source_root).resolve(strict=True)
    inventory_path = Path(branch_flush_inventory).resolve(strict=True)
    output = Path(output_dir).resolve(strict=False)
    if _unsafe_output(output, source, inventory_path):
        raise ValueError("output directory must not overlap source root or branch-flush inventory")
    if output.exists():
        raise ValueError(f"output directory must be fresh: {output}")
    documents, source_hashes, source_tree_sha256 = _capture_story_snapshot(source)
    frozen_bytes = inventory_path.read_bytes()
    try:
        frozen = json.loads(frozen_bytes.decode("utf-8"))
    except (UnicodeError, json.JSONDecodeError) as exc:
        raise ImportValidationError("invalid branch-flush inventory") from exc
    if not isinstance(frozen, Mapping):
        raise ImportValidationError("branch-flush inventory root must be an object")
    report, focus = build_body_render_inventory(documents, frozen)
    evidence = report["review_evidence"]
    assert isinstance(evidence, Mapping)
    # The documents and their provenance were captured together above.  Do not
    # re-read the source files as a writer gate: an editor is allowed to update
    # the game source while this source-only report is being assembled, and
    # the report remains a coherent snapshot of the bytes already captured.
    input_evidence = report["input_evidence"]
    assert isinstance(input_evidence, dict)
    input_evidence.update({"source_file_sha256": source_hashes, "source_file_algorithm": "sha256(raw-file-bytes)", "source_tree_sha256": source_tree_sha256, "source_tree_algorithm": "sha256(canonical-source-byte-stream:relative-path\\0byte-length\\0raw-file-bytes)", "frozen_inventory_bytes_sha256": hashlib.sha256(frozen_bytes).hexdigest(), "frozen_inventory_bytes_algorithm": "sha256(raw-utf8-json-bytes)"})
    report["canonical_sha256"] = _sha({key: value for key, value in report.items() if key != "canonical_sha256"})
    focus["inventory_canonical_sha256"] = report["canonical_sha256"]
    focus["input_evidence"] = input_evidence
    # Serialize each report once.  Re-encoding a large current-source
    # inventory for every output variant needlessly doubles peak memory and can
    # fail before the staging transaction begins.
    report_json, report_text = _report_bytes(report)
    focus_json, focus_text = _report_bytes(focus)
    expected = {"body-render-boundaries.json": report_json, "body-render-boundaries.txt": report_text, "body-render-boundary-focus.json": focus_json, "body-render-boundary-focus.txt": focus_text}
    parent = output.parent
    parent.mkdir(parents=True, exist_ok=True)
    staging = parent / f".{output.name}.staging-{uuid.uuid4().hex}"
    try:
        staging.mkdir()
        for name, data in expected.items():
            (staging / name).write_bytes(data)
        if {path.name for path in staging.iterdir()} != set(expected):
            raise OSError("body render staging bundle is incomplete")
        for name, data in expected.items():
            if (staging / name).read_bytes() != data:
                raise OSError("body render staging bundle byte validation failed")
        reread_report = json.loads((staging / "body-render-boundaries.json").read_text(encoding="utf-8"))
        reread_focus = json.loads((staging / "body-render-boundary-focus.json").read_text(encoding="utf-8"))
        if reread_report != report or reread_focus != focus:
            raise OSError("body render staging bundle semantic validation failed")
        _rename_staging(staging, output)
    except BaseException:
        if staging.exists():
            shutil.rmtree(staging)
        raise
    return {"output_dir": output, "boundary_records": report["boundary_records"], "disposition_counts": report["disposition_counts"], "canonical_sha256": report["canonical_sha256"]}
