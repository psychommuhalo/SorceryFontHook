"""Pure support for rendering body candidates as review-only translation rows.

This module deliberately has no filesystem or export side effects.  The graph is
accepted by protocol (rather than imported) so graph construction can evolve
independently of the review-row format.
"""

from __future__ import annotations

from packages.packager.primitives import child_pointer as _pointer_child
from .body_source_guards import _value, reprove_guarded_body_window, validate_body_source_guards

import json
import re
from collections import Counter, defaultdict
from dataclasses import dataclass, field, replace
from types import MappingProxyType
from typing import Mapping, Sequence

from .body_boundary_templates import BodyWindowIdentity, canonical_identity_record
from .body_candidate_graph import BodyCandidateGraph, BodyCandidateSequenceView
from .body_candidate_registry_bridge import (
    BodyCandidateRegistryBridge,
    BodyReuseDecision,
    BodyRouteAttribution,
    canonical_identity_key,
)
from packages.packager.core import ImportValidationError, TranslationRow, resolve_pointer
from .context_sanitize import sanitize_context
from .review_context import RowProvenance, nearest_template_owners, ownership_lines
from packages.packager.source_order import source_pointer_ordinal


_TOKEN_MARKER = re.compile(r"⟦[^⟦⟧]*⟧")
_MEMBERSHIP_HEADER = re.compile(
    r"^\s*(?:Template members|Template owners|Parent template|所属模板|所属槽位)\s*[:：]",
    re.IGNORECASE,
)
_MACHINE_MEMBERSHIP_HEADER = re.compile(
    r"^\s*(?:Template members|Template owners|Parent template)\s*[:：]",
    re.IGNORECASE,
)


def _without_generated_identity_residue(
    lines: Sequence[str], generated_labels: Mapping[str, str],
) -> list[str]:
    """Remove bare values only next to their source-proven generated label.

    The old payload sanitizer stripped Chinese navigation labels and left
    their identity values as continuation text. The caller supplies only
    current exact-owner/group labels, never labels inferred from old context.
    Notes, archives and loose identity copies outside this adjacent generated
    block remain untouched; this is not a text-wide deduplicator.
    """
    cleaned: list[str] = []
    for line in lines:
        residue = generated_labels.get(line)
        if residue is not None:
            while cleaned and cleaned[-1] == residue:
                cleaned.pop()
        cleaned.append(line)
    return cleaned


def refresh_template_membership(
    rows: Sequence[TranslationRow],
    provenance_by_identity: Mapping[tuple[str, str, str], RowProvenance],
) -> tuple[TranslationRow, ...]:
    """Render standalone navigation from current exact row and slot bindings."""
    active = {row.exact_identity for row in rows}
    members_by_root = {
        root: tuple(dict.fromkeys(member for member in proof.members
                                 if member in active and member != root and member[0] == root[0]))
        for root, proof in provenance_by_identity.items()
        if root in active and proof.owner_key == root[1]
    }
    owners = nearest_template_owners(members_by_root)

    def identity_label(identity: tuple[str, str, str]) -> str:
        return "::".join(
            value.replace("\r", "\\r").replace("\n", "\\n")
            for value in identity
        )

    def slot_tokens(owner: tuple[str, str, str], member: RowProvenance) -> tuple[str, ...]:
        pointer = member.source_pointer
        if pointer is None:
            return ()
        if member.window is not None:
            pointer = _pointer_child(pointer, member.window[0])
        return tuple(
            token for token, slot_pointer in provenance_by_identity[owner].slot_sources
            if _pointer_ancestor(slot_pointer, pointer) or _pointer_ancestor(pointer, slot_pointer)
        )

    refreshed = []
    for row in rows:
        identity = row.exact_identity
        is_root = identity in members_by_root
        old_lines = (row.context or "").splitlines()
        # Only current exact source joins can invalidate Chinese-only legacy
        # membership.  Unresolved historical roots retain their review hints.
        member = provenance_by_identity.get(identity, RowProvenance())
        pointer = member.source_pointer
        owner_ids = owners.get(identity, ())
        if isinstance(pointer, str) and pointer.startswith("/"):
            # Exact source joins and the current frontier authorize cleanup
            # of only the immediately adjacent generated owner display.
            old_lines = _without_generated_identity_residue(old_lines, {
                "所属模板：" + identity_label(owner): identity_label(owner)
                for owner in owner_ids
            })
        membership_header = (
            _MEMBERSHIP_HEADER
            if isinstance(pointer, str) and pointer.startswith("/")
            else _MACHINE_MEMBERSHIP_HEADER
        )
        if not is_root and identity not in owners and not any(
            membership_header.match(line) for line in old_lines
        ):
            refreshed.append(row)
            continue
        header = _MEMBERSHIP_HEADER if owner_ids or is_root else membership_header
        lines = [line for line in old_lines if not header.match(line)]
        lines.extend(ownership_lines(row.relative_path, [
            replace(provenance_by_identity[owner], slot_names=slot_tokens(owner, member))
            for owner in owner_ids
        ]))
        context = "\n".join(lines) if lines else ("" if row.context is not None else None)
        refreshed.append(replace(row, context=context) if context != row.context else row)
    return tuple(refreshed)

# Body-review roots predate the structured exporter and may still be present
# in a structure seed with only a ``Slots:`` context.  Their deterministic key
# contains the complete source identity, so it is sufficient to rebuild the
# provenance header without touching the row's translation or stage.
_BODY_KEY = re.compile(
    r"^(s[12])\.(?P<pointer>.+)\.(?P<start>\d+)-(?P<end>\d+)\."
    r"(?P<execution>[^.]+)\.__(?:body|postpositive)_template__$"
)


def refresh_body_row_context(row: TranslationRow) -> TranslationRow:
    """Refresh legacy body-root context from its exact synthetic key.

    Older body review exports used ``Slots:`` as their entire context.  Such
    rows are still valid translation/stage records, but the missing owner and
    source window makes them impossible to locate in the current story and
    causes the regeneration path to preserve stale context.  Body keys are
    generated from :class:`BodyWindowIdentity`; decode only that structured
    identity and retain the existing slot expressions verbatim (the source
    expression itself is represented by the row's current token skeleton).

    This helper deliberately does not infer identity from translated text and
    never changes ``translation`` or ``stage``.  Rows whose key is not in the
    body-root format are returned unchanged.
    """

    if not isinstance(row, TranslationRow):
        raise TypeError("row must be a TranslationRow")
    match = _BODY_KEY.fullmatch(row.key)
    if match is None:
        return row
    context = row.context or ""
    slot_lines: list[str] = []
    in_slots = False
    for line in context.splitlines():
        if line == "Slots:":
            in_slots = True
            continue
        if not in_slots:
            continue
        if line.startswith("BuildingBlocks:"):
            break
        if line.startswith("⟦") and " = " in line:
            token, expression = line.split(" = ", 1)
            if _TOKEN_MARKER.fullmatch(token):
                slot_lines.append(f"{token} = {expression}")
    if not slot_lines:
        # Do not manufacture slot payload for malformed/foreign rows; the
        # ordinary exporter will report them through its existing diagnostics.
        return row
    document_id = match.group(1)
    pointer = "/" + match.group("pointer").replace(".", "/")
    execution = match.group("execution").replace("-", "/")
    start, end = int(match.group("start")), int(match.group("end"))
    identity = {
        "document_id": document_id,
        "source_pointer": pointer,
        "window": [start, end],
        "execution_path": execution,
    }
    refreshed = body_candidate_context(
        {"identity": identity, "source_expression": row.original},
        tuple(
            {
                "token": line.split(" = ", 1)[0],
                "source_expression": line.split(" = ", 1)[1],
            }
            for line in slot_lines
        ),
    )
    # Preserve explicit BuildingBlock pointer annotations from newer rows;
    # legacy Slots-only rows simply have none to append.
    if "BuildingBlocks:" in context:
        refreshed += "\nBuildingBlocks:" + context.split("BuildingBlocks:", 1)[1]
    for line in context.splitlines():
        if line.startswith("Template slot sources: ") and line not in refreshed.splitlines():
            refreshed += "\n" + line
    return replace(row, context=sanitize_context(refreshed))


def _identity_record(identity: object) -> dict[str, object]:
    """Return the four-field identity used in deterministic body keys."""
    if isinstance(identity, Mapping):
        source = identity
    else:
        source = {}
    document = source.get("document_id", source.get("document", _value(identity, "document_id", _value(identity, "document", None))))
    pointer = source.get("source_pointer", _value(identity, "source_pointer", None))
    window = source.get("window", _value(identity, "window", None))
    execution = source.get("execution_path", _value(identity, "execution_path", "root"))
    if isinstance(window, tuple):
        window = list(window)
    if isinstance(window, Sequence) and not isinstance(window, (str, bytes, bytearray)):
        window = list(window)
    if not isinstance(document, str) or not isinstance(pointer, str) or not isinstance(window, list) or len(window) != 2 or not isinstance(execution, str):
        raise ImportValidationError("body candidate identity is not a canonical four-field identity")
    return {
        "document_id": document,
        "source_pointer": pointer,
        "window": window,
        "execution_path": execution,
    }


def _identity_key(identity: object) -> str:
    return json.dumps(_identity_record(identity), ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def _deterministic_key(source_kind: str, identity: object) -> str:
    del source_kind
    canonical = _identity_record(identity)
    pointer = str(canonical["source_pointer"]).strip("/").replace("/", ".")
    start, end = canonical["window"]
    execution = str(canonical["execution_path"]).replace("/", "-")
    return f"{canonical['document_id']}.{pointer}.{start}-{end}.{execution}.__body_template__"


def _paths(value: object) -> tuple[str, ...]:
    if value is None:
        from packages.packager.story_routes import AUTHORITATIVE_TRANSLATION_PATHS

        return tuple(AUTHORITATIVE_TRANSLATION_PATHS)
    if isinstance(value, Mapping):
        result: list[str] = []
        for path in value.values():
            if isinstance(path, str):
                result.append(path)
            elif isinstance(path, Sequence) and not isinstance(path, (str, bytes, bytearray)):
                if not all(isinstance(item, str) for item in path):
                    raise ImportValidationError("authoritative route mapping contains a non-string path")
                result.extend(path)
            else:
                raise ImportValidationError("authoritative route mapping contains a non-string path")
        return tuple(result)
    if isinstance(value, Sequence) and not isinstance(value, (str, bytes, bytearray)):
        if not all(isinstance(path, str) for path in value):
            raise ImportValidationError("authoritative paths must contain strings")
        return tuple(value)
    raise ImportValidationError("authoritative_paths must be a sequence or route mapping")


def _owner(candidate: object) -> str:
    owner = _value(candidate, "owner", None)
    if owner is None:
        identity = _value(candidate, "identity", None)
        owner = _value(identity, "document_id", _value(identity, "document", None))
    if owner in {"s1", "s2"}:
        return str(owner)
    raise ImportValidationError(f"unsupported body route owner: {owner!r}")


def _route_for(record: object, candidate: object, authoritative_paths: object) -> str:
    paths = _paths(authoritative_paths)
    if not paths:
        raise ImportValidationError("no authoritative translation routes are available")
    route_map = authoritative_paths if isinstance(authoritative_paths, Mapping) else None
    owner = _owner(candidate)

    # The graph may already have resolved a concrete route.  Accept it only if
    # it is in the authoritative allow-list; body.json is never invented.
    candidates: list[str] = []
    for source in (record, candidate):
        for field in ("relative_path", "route", "route_path"):
            path = _value(source, field, None)
            if isinstance(path, str) and path in paths:
                candidates.append(path)
    if route_map is not None:
        mapped = route_map.get(owner)
        if isinstance(mapped, str):
            candidates.append(mapped)
    candidates = list(dict.fromkeys(candidates))
    if route_map is not None:
        mapped_for_owner: list[str] = []
        for alias, mapped in route_map.items():
            if alias in (owner, f"{owner}-reference") and isinstance(mapped, str):
                mapped_for_owner.append(mapped)
        mapped_for_owner = list(dict.fromkeys(mapped_for_owner))
        if len(mapped_for_owner) > 1:
            raise ImportValidationError(f"multiple authoritative routes for body owner {owner}")
        candidates.extend(item for item in mapped_for_owner if item not in candidates)
    if len(candidates) == 1:
        return candidates[0]
    if len(candidates) > 1:
        raise ImportValidationError(f"multiple authoritative routes for body owner {owner}")

    # Narrow owner aliases are useful for synthetic graphs and route maps.  A
    # broad Sorcery1 allow-list intentionally remains ambiguous and fails closed.
    aliases = (owner, f"Sorcery{owner[-1]}")
    owner_paths = [path for path in paths if any(path == alias or path.startswith(alias + "/") or path.startswith(alias + "-") for alias in aliases)]
    if len(owner_paths) != 1:
        raise ImportValidationError(f"multiple authoritative routes for body owner {owner}")
    return owner_paths[0]


def _materialized(record: object) -> bool:
    marker = _value(record, "materialization", None)
    if marker is None:
        return True
    if isinstance(marker, bool):
        return marker
    return str(marker).lower() not in {"omitted", "excluded", "barrier", "not-materialized", "inventory-only"}


def _slot_fields(slot: object) -> tuple[str, str]:
    token = _value(slot, "token", None)
    expression = _value(slot, "source_expression", _value(slot, "behavior", ""))
    if not isinstance(token, str) or not token:
        raise ImportValidationError("body slot token is missing")
    return token, expression if isinstance(expression, str) else str(expression)


def body_candidate_context(candidate: object, slots: Sequence[object] | None = None) -> str:
    """Build the translator-facing context from one exact body candidate.

    Body rows are review-only, but their context is still used by the
    translator and by the ordering helper.  Keep the complete candidate
    identity next to the source expression so a row can be located in the
    current story without relying on a stale legacy context or on row order.
    The identity is read directly from ``candidate.identity``; no text or
    final-string inference is involved.
    """

    identity = _identity_record(_value(candidate, "identity", None))
    start, end = identity["window"]
    expression = _value(candidate, "source_expression", "")
    if slots is None:
        slots = tuple(_value(candidate, "slots", ()))
    lines = [
        f"Source owner: {identity['document_id']}",
        f"Source pointer: {identity['source_pointer']}",
        f"Source window: [{start}, {end}]",
        f"Source execution path: {identity['execution_path']}",
        f"Source expression: {expression if isinstance(expression, str) else str(expression)}",
        "Slots:",
    ]
    guards = tuple(_value(candidate, "source_guards", ()))
    if guards:
        lines.insert(-1, "Source guards: " + json.dumps(list(guards), ensure_ascii=False, sort_keys=True))
    for slot in slots:
        token, source_expression = _slot_fields(slot)
        lines.append(f"{token} = {source_expression or '∅'}")
    sources = [
        {"token": _slot_fields(slot)[0], "source_pointer": _value(slot, "absolute_pointer")}
        for slot in slots
        if isinstance(_value(slot, "absolute_pointer"), str)
        and _value(slot, "absolute_pointer").startswith("/")
    ]
    if sources:
        lines.append("Template slot sources: " + json.dumps(sources, ensure_ascii=False))
    for field, header in (("source_statement_effects", "Source statement effects"),
                          ("source_frame", "Source frame")):
        evidence = _value(candidate, field, None)
        if evidence:
            lines.append(header + ": " + json.dumps(evidence, ensure_ascii=False, sort_keys=True))
    return "\n".join(lines)


def reprove_body_guard_context(row: TranslationRow, source_documents: Mapping[str, object],
                              source_tree_sha256: str) -> object | None:
    """Validate the public row's typed guard projection against current source."""
    context = row.context or ""
    headers = [line[len("Source guards: "):] for line in context.splitlines()
               if line.startswith("Source guards: ")]
    if not headers and "⟦SourceGuard:" not in row.original:
        return None
    if len(headers) != 1:
        raise ImportValidationError("public body source guard metadata missing or repeated")
    try:
        guards = json.loads(headers[0])
        fields = {}
        for name in ("owner", "pointer", "window", "execution path"):
            prefix = f"Source {name}: "
            values = [line[len(prefix):] for line in context.splitlines() if line.startswith(prefix)]
            if len(values) != 1:
                raise ValueError("source identity field missing/repeated")
            fields[name] = values[0]
        identity = BodyWindowIdentity(fields["owner"], fields["pointer"],
                                      tuple(json.loads(fields["window"])), fields["execution path"])
        fresh = reprove_guarded_body_window(identity, guards, source_documents, source_tree_sha256)
        expected = body_candidate_context(fresh)
        # Membership/navigation and translator notes may follow the current
        # source header. Every source-machine line must be the exact fresh one.
        if row.original != fresh.original or any(line not in context.splitlines()
                for line in expected.splitlines()):
            raise ValueError("source guard public skeleton/slot projection drift")
        for line in expected.splitlines():
            prefix = line.split(': ', 1)[0] + ': ' if ': ' in line else line
            if line.startswith('⟦'):
                prefix = line.split(' = ', 1)[0] + ' = '
            if sum(item.startswith(prefix) for item in context.splitlines()) != 1:
                raise ValueError("source guard public machine metadata repeated")
        return fresh
    except (ValueError, TypeError, KeyError, json.JSONDecodeError) as exc:
        raise ImportValidationError("public body source guard proof drift") from exc


def _render_context(candidate: object, slots: Sequence[object]) -> str:
    return body_candidate_context(candidate, slots)


def _building_block_slots(candidate: object) -> tuple[dict[str, object], ...]:
    """Validate and expose opaque BuildingBlock slots from a body candidate.

    Render-window inventory records carry exact invocation pointers in their
    identity/provenance.  Keep those pointers in translator-facing context as
    metadata while preserving the opaque ``⟦BuildingBlock:NN⟧`` token in the
    sentence itself; no definition evaluation or final-string parsing occurs.
    """
    identity = _value(candidate, "identity", None)
    raw = _value(identity, "building_blocks", _value(candidate, "building_blocks", ()))
    if raw is None:
        return ()
    if not isinstance(raw, Sequence) or isinstance(raw, (str, bytes, bytearray)):
        raise ImportValidationError("body building-block slot metadata is malformed")
    result: list[dict[str, object]] = []
    for index, item in enumerate(raw, 1):
        if not isinstance(item, Mapping):
            raise ImportValidationError("body building-block slot metadata is malformed")
        number = item.get("slot", index)
        token = item.get("token", f"⟦BuildingBlock:{number:02d}⟧")
        target = item.get("target")
        pointer = item.get("source_pointer")
        if type(number) is not int or number != index or not isinstance(token, str) or not token.startswith("⟦BuildingBlock:") or not token.endswith("⟧"):
            raise ImportValidationError("body building-block slot numbering is not contiguous")
        if not isinstance(target, str) or not target or not isinstance(pointer, str) or not pointer.startswith("/"):
            raise ImportValidationError("body building-block slot pointer is missing")
        result.append({"number": number, "token": token, "target": target, "source_pointer": pointer})
    return tuple(result)


def _row_fields(row: object) -> tuple[str, str, str, int, str | None, str | None]:
    if isinstance(row, Mapping) and "row" in row and not isinstance(row.get("original"), str):
        nested = row.get("row")
        if nested is not None:
            nested_fields = _row_fields(nested)
            wrapper_path = row.get("relative_path", row.get("path", ""))
            if not nested_fields[0] and isinstance(wrapper_path, str):
                return (wrapper_path,) + nested_fields[1:]
            return nested_fields
    return (
        str(_value(row, "relative_path", "")),
        str(_value(row, "key", "")),
        str(_value(row, "original", "")),
        _value(row, "stage", 0),
        _value(row, "translation", ""),
        _value(row, "context", None),
    )


def _bridge_lookup(mapping: object, identity: object) -> object | None:
    """Lookup bridge maps by the frozen four-field identity, without aliases."""
    if not isinstance(mapping, Mapping):
        raise ImportValidationError("body candidate bridge identity map is malformed")
    try:
        value = mapping.get(identity)
    except (TypeError, ValueError):
        value = None
    if value is not None:
        return value
    canonical = _identity_record(identity)
    key = (canonical["document_id"], canonical["source_pointer"], tuple(canonical["window"]), canonical["execution_path"])
    return mapping.get(key)


def _strict_bridge_evidence(
    candidate_bridge: BodyCandidateRegistryBridge,
    identity_obj: object,
    candidate: object,
    authoritative_paths: object,
) -> tuple[str, BodyRouteAttribution, BodyReuseDecision]:
    """Return route/decision proven by the registry bridge, failing closed."""
    if not isinstance(candidate_bridge, BodyCandidateRegistryBridge):
        raise TypeError("candidate_bridge must be BodyCandidateRegistryBridge")
    raw_window = _value(identity_obj, "window", None)
    if type(raw_window) is not tuple:
        raise ImportValidationError("body candidate bridge identity window must be a tuple")
    identity = _identity_record(identity_obj)
    start, end = identity["window"]
    if (
        not isinstance(identity["document_id"], str)
        or not identity["document_id"]
        or not isinstance(identity["source_pointer"], str)
        or not isinstance(identity["execution_path"], str)
        or not identity["execution_path"]
        or type(start) is not int
        or type(end) is not int
        or start < 0
        or end < start
    ):
        raise ImportValidationError("body candidate bridge identity has invalid canonical types")
    try:
        BodyWindowIdentity(
            identity["document_id"],
            identity["source_pointer"],
            (start, end),
            identity["execution_path"],
        )
    except (TypeError, ValueError) as exc:
        raise ImportValidationError("body candidate bridge identity is not a valid document/pointer/window") from exc
    route = _bridge_lookup(candidate_bridge.route_by_identity, identity_obj)
    decision = _bridge_lookup(candidate_bridge.reuse_by_identity, identity_obj)
    if not isinstance(route, BodyRouteAttribution) or not isinstance(decision, BodyReuseDecision):
        raise ImportValidationError("body candidate bridge lacks per-identity route/reuse evidence")
    if _identity_record(route.identity) != identity or _identity_record(decision.identity) != identity:
        raise ImportValidationError("body candidate bridge identity mismatch")
    paths = _paths(authoritative_paths)
    if not all(isinstance(path, str) and path for path in paths) or len(set(paths)) != len(paths):
        raise ImportValidationError("authoritative translation paths are not strict")
    if route.status != "mapped" or not isinstance(route.relative_path, str) or not route.relative_path or route.relative_path not in paths:
        raise ImportValidationError("body candidate bridge route is not mapped to an authoritative path")
    slots = tuple(_value(candidate, "slots", ()))
    if not isinstance(route.slots, tuple) or len(route.slots) != len(slots):
        raise ImportValidationError("body candidate bridge slot attribution is incomplete")
    expected_slots: list[int] = []
    for slot in slots:
        number = _value(slot, "number", None)
        if type(number) is not int or number <= 0:
            raise ImportValidationError("body candidate bridge slot number is not a positive integer")
        pointer = _value(slot, "absolute_pointer", None)
        if not isinstance(pointer, str) or not pointer or not pointer.startswith("/"):
            raise ImportValidationError("body candidate bridge slot pointer is missing")
        expected_slots.append(number)
    if expected_slots != list(range(1, len(slots) + 1)):
        raise ImportValidationError("body candidate bridge slot numbering is not contiguous")
    for expected, evidence in zip(slots, route.slots):
        if not isinstance(evidence, Mapping) or evidence.get("status") != "mapped":
            raise ImportValidationError("body candidate bridge slot attribution is unresolved")
        if (
            type(evidence.get("number")) is not int
            or evidence.get("number") != _value(expected, "number", None)
            or evidence.get("pointer") != _value(expected, "absolute_pointer", None)
        ):
            raise ImportValidationError("body candidate bridge slot attribution identity mismatch")
    if decision.decision not in {"append", "reuse"}:
        raise ImportValidationError(
            "body candidate bridge reuse decision is unresolved: "
            f"{identity['document_id']}:{identity['source_pointer']}:"
            f"{identity['window']}:{identity['execution_path']} "
            f"route={route.status} provenance={dict(decision.provenance)}"
        )
    if decision.decision == "reuse":
        if not isinstance(decision.baseline_row, TranslationRow):
            raise ImportValidationError("body candidate bridge reuse lacks an exact baseline row")
        if decision.baseline_row.relative_path != route.relative_path:
            raise ImportValidationError("body candidate bridge baseline route mismatch")
        captures = decision.provenance.get("captures") if isinstance(decision.provenance, Mapping) else None
        if not isinstance(captures, Sequence) or isinstance(captures, (str, bytes, bytearray)):
            raise ImportValidationError("body candidate bridge reuse lacks capture provenance")
        slot_captures: list[Mapping[str, object]] = []
        for item in captures:
            if not isinstance(item, Mapping):
                raise ImportValidationError("body candidate bridge capture provenance is malformed")
            if item.get("kind") == "literal":
                continue
            raw_slot = item.get("slot")
            if raw_slot is not None and (type(raw_slot) is not int or raw_slot <= 0):
                raise ImportValidationError("body candidate bridge capture slot number is not a positive integer")
            if type(raw_slot) is int and raw_slot > 0:
                slot_captures.append(item)
        slot_captures.sort(key=lambda item: item["slot"])
        capture_slots = [item["slot"] for item in slot_captures]
        if capture_slots != expected_slots:
            raise ImportValidationError("body candidate bridge capture slot closure failed")
        for slot, capture in zip(slots, slot_captures):
            capture_path = capture.get("runtime_path", capture.get("path"))
            expected_path = _value(slot, "absolute_pointer", None)
            if not isinstance(capture_path, str) or not isinstance(expected_path, str):
                raise ImportValidationError("body candidate bridge capture path is missing")
            prefix = identity["document_id"] + "/"
            if capture_path.startswith(prefix):
                capture_path = capture_path[len(identity["document_id"]):]
            if capture_path != expected_path:
                raise ImportValidationError("body candidate bridge capture path closure failed")
        if (
            not isinstance(decision.baseline_row.key, str)
            or not decision.baseline_row.key
            or not isinstance(decision.baseline_row.original, str)
            or not decision.baseline_row.original
            or (decision.baseline_row.context is not None and not isinstance(decision.baseline_row.context, str))
        ):
            raise ImportValidationError("body candidate bridge baseline semantic token is missing")
        if (
                not isinstance(decision.baseline_row.translation, str)
            or type(decision.baseline_row.stage) is not int
            or decision.baseline_row.stage < 0
        ):
            raise ImportValidationError("body candidate bridge baseline row types are invalid")
        baseline_identity = decision.provenance.get("baseline_exact_identity") if isinstance(decision.provenance, Mapping) else None
        if (
            not isinstance(baseline_identity, Sequence)
            or isinstance(baseline_identity, (str, bytes, bytearray))
            or tuple(baseline_identity) != decision.baseline_row.exact_identity
        ):
            raise ImportValidationError("body candidate bridge baseline exact identity mismatch")
    elif decision.baseline_row is not None:
        raise ImportValidationError("append bridge decision must not carry a baseline row")
    return route.relative_path, route, decision


def _source_document(source_documents: object, document_id: str) -> object:
    if not isinstance(source_documents, Mapping):
        raise ImportValidationError("authoritative source_documents must be a mapping")
    if document_id in source_documents:
        value = source_documents[document_id]
        return _value(value, "document", value)
    if f"{document_id}-reference" in source_documents:
        value = source_documents[f"{document_id}-reference"]
        return _value(value, "document", value)
    docs = source_documents.get("documents")
    if isinstance(docs, Mapping) and document_id in docs:
        value = docs[document_id]
        return _value(value, "document", value)
    if isinstance(docs, Sequence) and not isinstance(docs, (str, bytes, bytearray)):
        for item in docs:
            if _value(item, "id", _value(item, "document_id", None)) == document_id:
                return _value(item, "document", item)
    raise ImportValidationError(f"missing authoritative source document: {document_id}")


def _registry_entries(registry_snapshot: object) -> tuple[Mapping[str, object], ...]:
    if not isinstance(registry_snapshot, Mapping):
        raise ImportValidationError("authoritative registry_snapshot must be a mapping")
    raw: list[object] = []
    for field in ("entries", "template_owned"):
        value = registry_snapshot.get(field, ())
        if isinstance(value, Mapping):
            value = tuple(value.values())
        if not isinstance(value, Sequence) or isinstance(value, (str, bytes, bytearray)):
            raise ImportValidationError(f"registry {field} is malformed")
        raw.extend(value)
    result: list[Mapping[str, object]] = []
    for item in raw:
        if not isinstance(item, Mapping):
            raise ImportValidationError("registry entry is malformed")
        path = item.get("translation_file")
        key = item.get("key")
        pointer = item.get("json_pointer")
        document = item.get("document")
        sentinel = item.get("original_sentinel")
        original = sentinel.get("value") if isinstance(sentinel, Mapping) else None
        if not all(isinstance(value, str) for value in (path, key, pointer, document, original)):
            continue
        result.append(item)
    return tuple(result)


@dataclass(frozen=True)
class _RegistrySeedIndex:
    """Read-only indexes shared by every candidate in one render pass."""

    entries: tuple[Mapping[str, object], ...]
    exact: Mapping[tuple[str, str], tuple[Mapping[str, object], ...]]
    closure: Mapping[tuple[str, str], tuple[Mapping[str, object], ...]]


@dataclass(frozen=True)
class _LegacySeedIndex:
    exact: Mapping[tuple[str, str, str], tuple[tuple[object, tuple[str, str, str, int, str | None, str | None]], ...]]
    # BuildingBlock leaves are addressed by the route and the exact source
    # pointer reconstructed from their legacy key.  Keep the route/key/pointer
    # index as provenance, and the route/pointer buckets for O(1) leaf lookup;
    # both maps retain the original row order and row identity.
    building_block_by_route_key_pointer: Mapping[
        tuple[str, str, str],
        tuple[tuple[object, tuple[str, str, str, int, str | None, str | None]], ...],
    ] = field(default_factory=lambda: MappingProxyType({}))
    building_block_by_pointer: Mapping[
        tuple[str, str],
        tuple[tuple[object, tuple[str, str, str, int, str | None, str | None]], ...],
    ] = field(default_factory=lambda: MappingProxyType({}))


def _legacy_seed_index(legacy_rows_by_path: Mapping[str, Sequence[object]]) -> _LegacySeedIndex:
    exact: dict[tuple[str, str, str], list[tuple[object, tuple[str, str, str, int, str | None, str | None]]]] = defaultdict(list)
    building_block_by_route_key_pointer: dict[
        tuple[str, str, str],
        list[tuple[object, tuple[str, str, str, int, str | None, str | None]]],
    ] = defaultdict(list)
    building_block_by_pointer: dict[
        tuple[str, str],
        list[tuple[object, tuple[str, str, str, int, str | None, str | None]]],
    ] = defaultdict(list)
    for rows in legacy_rows_by_path.values():
        for row in rows:
            fields = _row_fields(row)
            item = (row, fields)
            exact[fields[:3]].append(item)
            for pointer in _legacy_building_block_key_pointers(fields[1]):
                building_block_by_route_key_pointer[(fields[0], fields[1], pointer)].append(item)
                building_block_by_pointer[(fields[0], pointer)].append(item)
    return _LegacySeedIndex(
        MappingProxyType({identity: tuple(rows) for identity, rows in exact.items()}),
        MappingProxyType({identity: tuple(rows) for identity, rows in building_block_by_route_key_pointer.items()}),
        MappingProxyType({identity: tuple(rows) for identity, rows in building_block_by_pointer.items()}),
    )


def _registry_seed_index(registry_snapshot: object) -> _RegistrySeedIndex:
    entries = _registry_entries(registry_snapshot)
    exact: dict[tuple[str, str], list[Mapping[str, object]]] = defaultdict(list)
    closure: dict[tuple[str, str], list[Mapping[str, object]]] = defaultdict(list)
    for entry in entries:
        document = entry.get("document")
        pointer = entry.get("json_pointer")
        if not isinstance(document, str) or not isinstance(pointer, str):
            continue
        # Index the reference-document alias under its base document while
        # preserving the original registry tuple order across both sources.
        index_documents = [document]
        if document.endswith("-reference"):
            index_documents.append(document[: -len("-reference")])
        for indexed_document in index_documents:
            exact[(indexed_document, pointer)].append(entry)
        parts = pointer.split("/")
        for index in range(1, len(parts)):
            indexed_pointer = "/" + "/".join(parts[1 : index + 1])
            for indexed_document in index_documents:
                closure[(indexed_document, indexed_pointer)].append(entry)
    return _RegistrySeedIndex(
        entries,
        {key: tuple(value) for key, value in exact.items()},
        {key: tuple(value) for key, value in closure.items()},
    )


def _registry_index_entries(
    index: _RegistrySeedIndex,
    document_id: str,
    pointer: str,
    *,
    descendants: bool = False,
) -> tuple[Mapping[str, object], ...]:
    source = index.closure if descendants else index.exact
    return source.get((document_id, pointer), ())


def _legacy_row_for_entry(
    entry: Mapping[str, object],
    legacy_index: _LegacySeedIndex,
) -> tuple[tuple[object, tuple[str, str, str, int, str | None, str | None]] | None, str | None]:
    path, key = entry.get("translation_file"), entry.get("key")
    sentinel = entry.get("original_sentinel")
    original = sentinel.get("value") if isinstance(sentinel, Mapping) else None
    if not all(isinstance(value, str) for value in (path, key, original)):
        return None, "missing"
    hits = legacy_index.exact.get((path, key, original), ())
    if len(hits) > 1:
        return None, "duplicate"
    if not hits:
        return None, "missing"
    return hits[0], None


_SOURCE_ONLY_LAYOUT_GAP = re.compile(
    r"(?:\s|<br\s*/?>|</?(?:b|i|u|em|strong|s|small|sup|sub)>)*", re.IGNORECASE,
)


def _is_source_only_layout_gap(value: object) -> bool:
    """Only fixed whitespace/known formatting tags, never prose or attributes.

    Copy the exact current AST bytes; this is not a translation donor.  An
    existing author/registry row must still be validated before this fallback.
    Attribute-bearing/unknown tags may contain visible text and fail closed.
    """
    return isinstance(value, str) and _SOURCE_ONLY_LAYOUT_GAP.fullmatch(value) is not None


def _usable_seed_translation(
    indexed_row: tuple[object, tuple[str, str, str, int, str | None, str | None]] | None,
) -> tuple[str | None, int | None]:
    if indexed_row is None:
        return None, None
    _, fields = indexed_row
    _, _, _, stage, translation, _ = fields
    # An exact approved empty leaf is an intentional deletion.  Stage-zero
    # empty drafts and whitespace are not that contract and still fall back
    # to source.  This is donor payload, never whole-parent approval.
    if translation == "" and isinstance(stage, int) and not isinstance(stage, bool) and stage > 0:
        return "", stage
    if not isinstance(translation, str) or (translation != " " and not translation.strip()):
        return None, stage if isinstance(stage, int) and not isinstance(stage, bool) else None
    # HTML tags are fixed bytes, not English prose.  Untranslated prose is
    # never promoted to a Chinese draft.
    prose = re.sub(r"<[^>]*>", "", translation)
    if re.search(r"[A-Za-z]", prose):
        return None, stage if isinstance(stage, int) and not isinstance(stage, bool) else None
    return translation, stage if isinstance(stage, int) and not isinstance(stage, bool) else None


# The historical BuildingBlock export used a compact path notation in its
# keys (``else``, ``cyc`` and ``seq``) instead of RFC-6901 JSON pointers.  It
# is still useful as a migration carrier, but only when that notation binds to
# the candidate's exact source pointer and source literal.  Keep this parser
# deliberately small: it is provenance conversion, not a text matcher.
_LEGACY_BB_PATH_PARTS = {
    "else": "otherwise",
    "cyc": "cycle",
    "seq": "sequence",
}


def _legacy_building_block_key_pointers(key: object) -> tuple[str, ...]:
    """Return every pointer a legacy key can denote for a BB target.

    The target name is not separately stored in a legacy row.  A candidate
    proves which dotted prefix is its target; indexing every possible prefix
    lets lookup retain that exact candidate check without rescanning rows.
    Malformed suffixes are omitted, matching the old parser's ``None`` result.
    """
    if not isinstance(key, str) or not key.startswith("BB."):
        return ()
    suffix = key[len("BB.") :]
    pointers: list[str] = []
    for separator in (index for index, value in enumerate(suffix) if value == "."):
        target = suffix[:separator]
        if not target:
            continue
        remainder = suffix[separator + 1 :]
        pointer = f"/buildingBlocks/{target}"
        if remainder:
            parts = remainder.split(".")
            if any(not part for part in parts):
                continue
            for part in parts:
                pointer = _pointer_child(pointer, _LEGACY_BB_PATH_PARTS.get(part, part))
        pointers.append(pointer)
    return tuple(pointers)


def _legacy_building_block_pointer(candidate: object, key: object) -> str | None:
    """Map one legacy ``BB.<target>`` key to an exact source pointer.

    Legacy rows do not carry registry pointers.  Their structural key is
    sufficient only for BuildingBlock definitions, where the target name and
    child path are part of the source schema.  Every other key returns
    ``None`` so no unrelated row can be borrowed by equal wording.
    """
    if not isinstance(key, str):
        return None
    identity = _identity_record(_value(candidate, "identity", None))
    base = identity["source_pointer"]
    if not isinstance(base, str) or not base.startswith("/buildingBlocks/"):
        return None
    parts = base.split("/")
    if len(parts) < 3 or not parts[2]:
        return None
    target = parts[2]
    prefix = f"BB.{target}."
    if not key.startswith(prefix):
        return None
    pointer = f"/buildingBlocks/{target}"
    suffix = key[len(prefix) :]
    if not suffix:
        return pointer
    for part in suffix.split("."):
        if not part:
            return None
        part = _LEGACY_BB_PATH_PARTS.get(part, part)
        pointer = _pointer_child(pointer, part)
    return pointer


def _legacy_building_block_index_pointer(candidate: object, pointer: str) -> str | None:
    """Validate an indexed pointer against the candidate's BB target."""
    identity = _identity_record(_value(candidate, "identity", None))
    base = identity["source_pointer"]
    if not isinstance(base, str) or not base.startswith("/buildingBlocks/"):
        return None
    parts = base.split("/")
    if len(parts) < 3 or not parts[2]:
        return None
    root = f"/buildingBlocks/{parts[2]}"
    if pointer != root and not pointer.startswith(root + "/"):
        return None
    return pointer


def _legacy_building_block_leaf(
    candidate: object,
    path: str,
    pointer: str,
    source_value: str,
    rows: Sequence[object],
    legacy_index: _LegacySeedIndex | None = None,
) -> tuple[tuple[object, tuple[str, str, str, int, str | None, str | None]] | None, str | None]:
    """Find one exact legacy leaf for a BuildingBlock source literal.

    The return state is ``missing``, ``duplicate`` or ``source-mismatch``;
    callers must keep the whole root blank for any unresolved required
    literal.  A valid match still goes through ``_usable_seed_translation``
    before it can enter a draft.
    """
    if legacy_index is not None:
        indexed_pointer = _legacy_building_block_index_pointer(candidate, pointer)
        if indexed_pointer is not None:
            pointer_hits = legacy_index.building_block_by_pointer.get((path, indexed_pointer), ())
            exact_hits = tuple(item for item in pointer_hits if item[1][2] == source_value)
            if len(pointer_hits) > 1:
                return None, "duplicate"
            if not exact_hits:
                return None, "source-mismatch" if pointer_hits else "missing"
            return exact_hits[0], None

    # Keep the historical scan as the compatibility path when no immutable
    # index is supplied (or when the candidate cannot be proven to be a BB).
    pointer_hits: list[tuple[object, tuple[str, str, str, int, str | None, str | None]]] = []
    exact_hits: list[tuple[object, tuple[str, str, str, int, str | None, str | None]]] = []
    for row in rows:
        fields = _row_fields(row)
        if fields[0] != path:
            continue
        mapped = _legacy_building_block_pointer(candidate, fields[1])
        if mapped != pointer:
            continue
        item = (row, fields)
        pointer_hits.append(item)
        if fields[2] == source_value:
            exact_hits.append(item)
    if len(pointer_hits) > 1:
        return None, "duplicate"
    if not exact_hits:
        return None, "source-mismatch" if pointer_hits else "missing"
    return exact_hits[0], None


@dataclass(frozen=True)
class _BodySeed:
    translation: str
    context_slots: Mapping[str, str]
    status: str
    reasons: tuple[str, ...]
    fallback_pointers: tuple[str, ...]
    exact_triples: tuple[tuple[str, str, str], ...]
    stages: tuple[int, ...]


def _pointer_ancestor(ancestor: str, pointer: str) -> bool:
    """Return whether one canonical JSON pointer contains the other."""
    return (
        ancestor == pointer
        or (ancestor == "" and pointer.startswith("/"))
        or pointer.startswith(ancestor + "/")
    )


def _parent_slot_matches(parent_identity: object, child_identity: object, slot: object) -> bool:
    """Mirror graph parent ownership for a parent slot and child identity."""
    child_record = _identity_record(child_identity)
    parent_record = _identity_record(parent_identity)
    if child_record["document_id"] != parent_record["document_id"]:
        return False
    child_pointer = child_record["source_pointer"]
    slot_pointer = _value(slot, "absolute_pointer", None)
    parent_pointer = parent_record["source_pointer"]
    if not isinstance(slot_pointer, str):
        return False
    if not isinstance(parent_pointer, str) or not _pointer_ancestor(parent_pointer, slot_pointer):
        return False
    # A nested child can be represented by the slot container itself or by a
    # more specific pointer below it.  Conversely, a child template can own a
    # slot below its own pointer.  Both directions are exact source ancestry;
    # neither relies on row order, token text, or branch labels.
    return _pointer_ancestor(slot_pointer, child_pointer) or _pointer_ancestor(child_pointer, slot_pointer)


def _leftmost_parent_slot(parent_candidate: object, child_identity: object, slots: Sequence[object]) -> object | None:
    matching = [
        slot
        for slot in slots
        if _parent_slot_matches(_value(parent_candidate, "identity", None), child_identity, slot)
    ]
    if not matching:
        return None
    original = _value(parent_candidate, "original", "")

    def order(slot: object) -> tuple[int, int]:
        token = _value(slot, "token", "")
        position = original.find(token) if isinstance(original, str) and isinstance(token, str) else -1
        return (position if position >= 0 else 10**9, int(_value(slot, "number", 0)))

    return min(matching, key=order)


def _ordering_metadata(
    candidate: object,
    source_documents: object,
    registry_snapshot: object,
    dfs_indexes: Mapping[str, int],
    parent_info: Mapping[str, tuple[object, int | None]],
    registry_index: _RegistrySeedIndex | None = None,
) -> dict[str, object]:
    """Build the frozen, JSON-ready ordering contract for one emission.

    Parent/child membership comes only from candidate ``child_identities``;
    slot ownership is then proven by the parent's frozen slot pointer.  No
    digest or hash is included in this metadata.
    """
    identity_obj = _value(candidate, "identity", None)
    identity = _identity_record(identity_obj)
    identity_key = _identity_key(identity_obj)
    parent = parent_info.get(identity_key)
    parent_identity = _identity_record(parent[0]) if parent is not None else None
    parent_slot_number = parent[1] if parent is not None else None
    if registry_index is None and registry_snapshot is not None:
        registry_index = _registry_seed_index(registry_snapshot)
    document_id = str(identity["document_id"])
    source_document = _source_document(source_documents, document_id) if registry_index is not None else None
    child_ids = tuple(_value(candidate, "child_identities", ()))
    child_by_slot: dict[int, list[dict[str, object]]] = defaultdict(list)
    slots = tuple(_value(candidate, "slots", ()))
    for child in child_ids:
        child_record = _identity_record(child)
        matching = _leftmost_parent_slot(candidate, child, slots)
        if matching is not None:
            child_by_slot[int(_value(matching, "number", 0))].append(child_record)

    # A registry row can be visible through several nested slot pointers and
    # through both ``entries`` and ``template_owned``.  Assign each exact
    # triple to the most-specific slot once, then retain source-pointer order.
    owned: dict[tuple[str, str, str], tuple[int, int, str, tuple[int, object]]] = {}
    owned_by_slot: dict[int, list[tuple[str, tuple[int, object], tuple[str, str, str]]]] = defaultdict(list)
    for slot in slots:
        number = _value(slot, "number", None)
        pointer = _value(slot, "absolute_pointer", None)
        if type(number) is not int or not isinstance(pointer, str):
            raise ImportValidationError("body ordering slot metadata is malformed")
        for entry in (_registry_index_entries(registry_index, document_id, pointer, descendants=True) if registry_index is not None else ()):
            entry_pointer = entry.get("json_pointer")
            sentinel = entry.get("original_sentinel")
            original = sentinel.get("value") if isinstance(sentinel, Mapping) else None
            if not isinstance(entry_pointer, str) or not (entry_pointer == pointer or entry_pointer.startswith(pointer + "/")):
                continue
            if not all(isinstance(value, str) for value in (entry.get("translation_file"), entry.get("key"), original)):
                continue
            triple = (str(entry.get("translation_file")), str(entry.get("key")), str(original))
            assert source_document is not None
            pointer_order = source_pointer_ordinal(source_document, entry_pointer)
            rank = (pointer.count("/"), -number, entry_pointer, pointer_order)
            prior = owned.get(triple)
            if prior is None or rank[:2] > prior[:2]:
                owned[triple] = rank
    for triple, (_depth, neg_number, entry_pointer, pointer_order) in owned.items():
        owned_by_slot[-neg_number].append((entry_pointer, pointer_order, triple))

    slot_metadata: list[dict[str, object]] = []
    for slot in slots:
        token, _ = _slot_fields(slot)
        number = _value(slot, "number", None)
        pointer = _value(slot, "absolute_pointer", None)
        if type(number) is not int or not isinstance(pointer, str):
            raise ImportValidationError("body ordering slot metadata is malformed")
        exacts_with_pointer = sorted(owned_by_slot.get(number, ()), key=lambda item: (item[1], item[2]))
        exacts = [item[2] for item in exacts_with_pointer]
        slot_metadata.append({
            "number": number,
            "token": token,
            "absolute_pointer": pointer,
            "legacy_exact_identities": [list(item) for item in exacts],
            "child_identities": child_by_slot.get(number, []),
        })
    return {
        "dfs_index": int(dfs_indexes[identity_key]),
        "source_ordinal": list(_value(candidate, "source_ordinal", ())),
        "parent_identity": parent_identity,
        "parent_slot_number": parent_slot_number,
        "slots": slot_metadata,
    }


def _seed_body_from_source(
    candidate: object,
    path: str,
    legacy_rows_by_path: Mapping[str, Sequence[object]],
    source_documents: object,
    registry_snapshot: object,
    registry_index: _RegistrySeedIndex | None = None,
    legacy_index: _LegacySeedIndex | None = None,
) -> _BodySeed:
    """Compose a review draft from a frozen AST and exact registry triples."""
    identity = _identity_record(_value(candidate, "identity", None))
    try:
        document = _source_document(source_documents, str(identity["document_id"]))
        source = resolve_pointer(document, str(identity["source_pointer"]))
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError) as exc:
        return _BodySeed("", {}, "missing", ("body-source-pointer-missing",), (), (), ())
    if not isinstance(source, list):
        return _BodySeed("", {}, "missing", ("body-source-window-missing",), (), (), ())
    start, end = identity["window"]
    if end > len(source):
        return _BodySeed("", {}, "missing", ("body-source-window-missing",), (), (), ())
    if registry_index is None:
        registry_index = _registry_seed_index(registry_snapshot)
    if legacy_index is None:
        legacy_index = _legacy_seed_index(legacy_rows_by_path)
    slot_map: dict[str, tuple[str, int]] = {}
    emission_map: dict[str, tuple[str, int]] = {}
    effect_expressions: dict[str, str] = {}
    slots = tuple(_value(candidate, "slots", ()))
    for slot in slots:
        token, _ = _slot_fields(slot)
        pointer = _value(slot, "absolute_pointer", None)
        if not isinstance(pointer, str):
            return _BodySeed("", {}, "missing", ("body-slot-pointer-missing",), (), (), ())
        slot_map[pointer] = (token, int(_value(slot, "number", 0)))
        emission_pointer = pointer
        if str(_value(slot, "behavior", "")).startswith("buildingBlock-body-effect: "):
            # The proved statement keeps its identity inside doFuncs while
            # its body token occupies the wrapper's original source position.
            if not pointer.endswith("/doFuncs/0"):
                return _BodySeed("", {}, "missing", ("body-effect-slot-pointer-invalid",), (), (), ())
            emission_pointer = pointer[:-len("/doFuncs/0")]
            try:
                invocation = resolve_pointer(document, pointer)
                wrapper = resolve_pointer(document, emission_pointer)
                expression = json.loads(str(_value(slot, "source_expression", "")))
            except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
                return _BodySeed("", {}, "missing", ("body-effect-slot-source-invalid",), (), (), ())
            canonical = lambda value: json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
            if (canonical(wrapper) != canonical({"doFuncs": [invocation]})
                    or canonical(invocation) != canonical(expression)):
                return _BodySeed("", {}, "missing", ("body-effect-slot-source-mismatch",), (), (), ())
            effect_expressions[pointer] = canonical(invocation)
        if emission_pointer in emission_map:
            return _BodySeed("", {}, "missing", ("body-slot-position-ambiguous",), (), (), ())
        emission_map[emission_pointer] = slot_map[pointer]
    document_id = str(identity["document_id"])
    # BuildingBlock definitions are the only legacy route whose leaf keys
    # encode enough source structure to migrate safely.  Their roots are
    # review-only and therefore intentionally absent from the runtime
    # registry; all required fixed literals must still bind exactly.
    strict_legacy_building_block = str(identity["source_pointer"]).startswith("/buildingBlocks/")
    fallback: list[str] = []
    reasons: list[str] = []
    triples: list[tuple[str, str, str]] = []
    stages: list[int] = []
    shape_fallback = False

    def render_leaf(value: str, pointer: str) -> str:
        # Empty alternatives are the source representation of an omitted
        # branch (for example ``{ of Kharé| of the city|}``), not translator
        # leaves.  They need no registry/legacy carrier and must not make an
        # otherwise complete root look partially migrated.
        if value == "":
            return ""
        # Registry entries are route-owned; never let a same-document entry
        # from another translation file seed this candidate.
        rows = tuple(
            entry
            for entry in _registry_index_entries(registry_index, document_id, pointer)
            if entry.get("translation_file") == path
        )
        if len(rows) != 1:
            if not rows and strict_legacy_building_block:
                legacy_row, legacy_state = _legacy_building_block_leaf(
                    candidate,
                    path,
                    pointer,
                    value,
                    legacy_rows_by_path.get(path, ()),
                    legacy_index,
                )
                if legacy_row is not None:
                    translated, stage = _usable_seed_translation(legacy_row)
                    if stage is not None:
                        stages.append(stage)
                    triple = (path, legacy_row[1][1], legacy_row[1][2])
                    triples.append(triple)
                    if translated is not None:
                        return translated
                    fallback.append(pointer)
                    reasons.append("body-legacy-translation-unusable")
                    return value
                if legacy_state == "missing" and _is_source_only_layout_gap(value):
                    return value
                fallback.append(pointer)
                reasons.append(f"body-legacy-{legacy_state or 'missing'}")
                return value
            if not rows and _is_source_only_layout_gap(value):
                return value
            fallback.append(pointer)
            reasons.append("body-registry-missing" if not rows else "body-registry-ambiguous")
            return value
        entry = rows[0]
        sentinel = entry.get("original_sentinel")
        expected = sentinel.get("value") if isinstance(sentinel, Mapping) else None
        if expected != value:
            fallback.append(pointer)
            reasons.append("body-registry-sentinel-mismatch")
            return value
        triple = (str(entry["translation_file"]), str(entry["key"]), str(expected))
        triples.append(triple)
        indexed_row, state = _legacy_row_for_entry(entry, legacy_index)
        translated, stage = _usable_seed_translation(indexed_row)
        if stage is not None:
            stages.append(stage)
        if translated is None:
            fallback.append(pointer)
            reasons.append(f"body-legacy-{state or 'missing'}")
            return value
        return translated

    def render_context(value: object, pointer: str) -> str:
        if isinstance(value, str):
            return render_leaf(value, pointer)
        if isinstance(value, list):
            return "".join(render_context(item, _pointer_child(pointer, index)) for index, item in enumerate(value))
        if not isinstance(value, Mapping):
            return ""
        if "condition" in value and "then" in value:
            then = render_context(value.get("then"), _pointer_child(pointer, "then"))
            otherwise = render_context(value.get("otherwise", ""), _pointer_child(pointer, "otherwise"))
            return "{" + then + "|" + otherwise + "}"
        if len(value) == 1:
            key = next(iter(value))
            alternatives = value[key]
            if isinstance(alternatives, list):
                rendered = "|".join(render_context(item, _pointer_child(_pointer_child(pointer, key), index)) for index, item in enumerate(alternatives))
                return ("[" + rendered + "]") if key == "tag" else ("{" + rendered + "}")
        return ""

    def render_source_context(value: object, pointer: str) -> str:
        """Render visible slot branches from source AST, without translations."""
        if isinstance(value, str):
            return value
        if isinstance(value, list):
            return "".join(render_source_context(item, _pointer_child(pointer, index)) for index, item in enumerate(value))
        if not isinstance(value, Mapping):
            return ""
        if "condition" in value and "then" in value:
            then = render_source_context(value.get("then"), _pointer_child(pointer, "then"))
            otherwise = render_source_context(value.get("otherwise", ""), _pointer_child(pointer, "otherwise"))
            return "{" + then + "|" + otherwise + "}"
        if len(value) == 1:
            key = next(iter(value))
            alternatives = value[key]
            if isinstance(alternatives, list):
                rendered = "|".join(
                    render_source_context(item, _pointer_child(_pointer_child(pointer, key), index))
                    for index, item in enumerate(alternatives)
                )
                return ("[" + rendered + "]") if key == "tag" else ("{" + rendered + "}")
        return ""

    def render_main(value: object, pointer: str) -> str:
        slot = emission_map.get(pointer)
        if slot is not None:
            return slot[0]
        if isinstance(value, str):
            return render_leaf(value, pointer)
        if isinstance(value, list):
            return "".join(render_main(item, _pointer_child(pointer, index)) for index, item in enumerate(value))
        if not isinstance(value, Mapping):
            return ""
        # A condition/dynamic node without a proven candidate slot is not
        # evaluated; leave a conservative empty segment and mark partial.
        return ""

    def render_shape(value: object, pointer: str) -> str:
        slot = emission_map.get(pointer)
        if slot is not None:
            return slot[0]
        if isinstance(value, str):
            return value
        if isinstance(value, list):
            return "".join(render_shape(item, _pointer_child(pointer, index)) for index, item in enumerate(value))
        return ""

    window = source[start:end]
    translation = "".join(render_main(item, _pointer_child(str(identity["source_pointer"]), start + index)) for index, item in enumerate(window))
    context_slots: dict[str, str] = {}
    for pointer, (token, _number) in slot_map.items():
        source_value = resolve_pointer(document, pointer)
        # Keep registry/legacy evidence collection in render_context, while
        # exposing only source-language visible branches to the review row.
        # BuildingBlock roots are deliberately opaque: their dynamic BB/cycle
        # payload is represented by the root token and must not make the root
        # depend on every historical leaf underneath that payload.
        if not strict_legacy_building_block:
            render_context(source_value, pointer)
        context_slots[token] = (effect_expressions[pointer] if pointer in effect_expressions
                                else render_source_context(source_value, pointer))
    expected_original = _value(candidate, "original", "")
    source_shape = "".join(render_shape(item, _pointer_child(str(identity["source_pointer"]), start + index)) for index, item in enumerate(window))
    if isinstance(expected_original, str) and source_shape != expected_original:
        residual = _TOKEN_MARKER.sub("", expected_original)
        residual_prose = re.sub(r"<[^>]*>", "", residual)
        is_branch = (
            _value(candidate, "category", None) == "branch"
            or _value(candidate, "boundary_kind", None) == "branch-window"
        )
        if is_branch and not re.search(r"[A-Za-z]", residual_prose):
            translation = expected_original
            reasons.append("body-source-shape-token-skeleton")
            shape_fallback = True
        else:
            reasons.append("body-source-shape-mismatch")
            return _BodySeed("", context_slots, "missing", tuple(dict.fromkeys(reasons)), tuple(dict.fromkeys(fallback)), tuple(dict.fromkeys(triples)), tuple(dict.fromkeys(stages)))
    if isinstance(expected_original, str) and translation:
        preview = translation
        for token, context in context_slots.items():
            # Context is not inlined into the body draft; this is only a
            # structural sanity check for slot closure.
            del context
            if preview.count(token) != 1:
                reasons.append("body-token-closure")
    severe = {"body-registry-ambiguous", "body-registry-sentinel-mismatch", "body-legacy-duplicate"}
    if any(reason in severe for reason in reasons):
        return _BodySeed("", context_slots, "missing", tuple(dict.fromkeys(reasons)), tuple(dict.fromkeys(fallback)), tuple(dict.fromkeys(triples)), tuple(dict.fromkeys(stages)))
    if strict_legacy_building_block and fallback:
        # A root assembled from old leaves is useful only if every fixed
        # literal is proven.  Never publish a half-translated sentence that
        # silently leaves English around a tokenized BuildingBlock call.
        reasons.append("body-legacy-incomplete")
        return _BodySeed(
            "",
            context_slots,
            "missing",
            tuple(dict.fromkeys(reasons)),
            tuple(dict.fromkeys(fallback)),
            tuple(dict.fromkeys(triples)),
            tuple(dict.fromkeys(stages)),
        )
    status = "partial" if shape_fallback else ("full" if not fallback and translation else ("partial" if translation else "missing"))
    return _BodySeed(translation, context_slots, status, tuple(dict.fromkeys(reasons)), tuple(dict.fromkeys(fallback)), tuple(dict.fromkeys(triples)), tuple(dict.fromkeys(stages)))


def seed_body_review_root_from_legacy(
    candidate: object,
    path: str,
    legacy_rows_by_path: Mapping[str, Sequence[object]],
    source_documents: object,
    *,
    legacy_index: _LegacySeedIndex | None = None,
) -> _BodySeed:
    """Compose a source-only root from exact historical BuildingBlock leaves.

    Regeneration has no runtime registry entry for review-only roots.  Expose
    the same strict seed seam used by ``render_body_review_rows`` so the JSON
    regeneration path cannot fall back to wording or a physical row order.
    An empty registry is intentional: ``_seed_body_from_source`` then proves
    each fixed literal through the legacy ``BB.<target>`` structural key.
    """
    return _seed_body_from_source(
        candidate,
        path,
        legacy_rows_by_path,
        source_documents,
        {"entries": []},
        legacy_index=legacy_index,
    )


@dataclass(frozen=True)
class BodyRowEmission:
    row: TranslationRow
    relative_path: str
    identity: Mapping[str, object]
    source_kind: str
    sidecar: Mapping[str, object]
    migration_reasons: tuple[str, ...] = ()

    def to_record(self) -> dict[str, object]:
        context = sanitize_context(self.row.context)
        return {
            "relative_path": self.relative_path,
            "row": {
                "key": self.row.key,
                "original": self.row.original,
                "translation": self.row.translation,
                "stage": self.row.stage,
                "context": context,
            },
            "identity": dict(self.identity),
            "source_kind": self.source_kind,
            "sidecar": dict(self.sidecar),
            "migration_reasons": list(self.migration_reasons),
        }


@dataclass(frozen=True)
class BodyRowSet:
    emissions: tuple[BodyRowEmission, ...]
    rows_by_path: Mapping[str, tuple[TranslationRow, ...]]
    sidecar_records: tuple[Mapping[str, object], ...]
    migration_summary: Mapping[str, object]

    @property
    def candidate_count(self) -> int:
        return int(self.migration_summary.get("candidate_count", len(self.emissions)))

    @property
    def appended_row_count(self) -> int:
        return int(self.migration_summary.get("appended_row_count", sum(len(rows) for rows in self.rows_by_path.values())))

    @property
    def reused_row_count(self) -> int:
        return int(self.migration_summary.get("reused_row_count", 0))

    @property
    def unresolved_candidate_count(self) -> int:
        return int(self.migration_summary.get("unresolved_candidate_count", 0))

    def to_report(self) -> dict[str, object]:
        context_cleaned = int(self.migration_summary.get("context_cleaned", 0))
        serialized_rows: dict[str, list[dict[str, object]]] = {}
        for path, rows in self.rows_by_path.items():
            serialized: list[dict[str, object]] = []
            for row in rows:
                context = sanitize_context(row.context)
                if context != row.context:
                    context_cleaned += 1
                serialized.append(
                    {
                        "key": row.key,
                        "original": row.original,
                        "translation": row.translation,
                        "stage": row.stage,
                        "context": context,
                    }
                )
            serialized_rows[path] = serialized
        summary = dict(self.migration_summary)
        summary["context_cleaned"] = context_cleaned
        return {
            "emissions": [emission.to_record() for emission in self.emissions],
            "rows_by_path": serialized_rows,
            "sidecar_records": [dict(record) for record in self.sidecar_records],
            "migration_summary": summary,
        }

    def to_json(self) -> str:
        return json.dumps(self.to_report(), ensure_ascii=False, sort_keys=True, indent=2) + "\n"


RowIdentity = tuple[str, str, str]


@dataclass(frozen=True)
class BodyRowSequenceView:
    """Immutable L3 sequence with exact materialized row identities.

    ``source`` is the already closed L2 graph view.  This adapter only binds
    each occurrence to the row that was actually materialized (including a
    reused baseline row); it never derives a route, key, or original from
    candidate text or physical row order.
    """

    source: BodyCandidateSequenceView
    source_to_row: tuple[tuple[BodyWindowIdentity, RowIdentity], ...]
    physical_rows: tuple[RowIdentity, ...]
    row_components: tuple[tuple[RowIdentity, ...], ...]


def _exact_row_identity(row: object) -> RowIdentity:
    if not isinstance(row, TranslationRow):
        raise ImportValidationError("body row binding requires TranslationRow emissions")
    identity = row.exact_identity
    if (
        not isinstance(identity, tuple)
        or len(identity) != 3
        or any(not isinstance(value, str) for value in identity)
        or not identity[0]
        or not identity[1]
    ):
        raise ImportValidationError("body row binding has incomplete exact row identity")
    return identity


def bind_body_row_sequence(
    source: BodyCandidateSequenceView,
    bridge: BodyCandidateRegistryBridge,
    emissions: Sequence[BodyRowEmission],
) -> BodyRowSequenceView:
    """Bind every closed source occurrence to one authoritative emitted row.

    The source view owns occurrence and component order.  Registry route/reuse
    evidence and the materialized emission own the exact row triple.  Any
    missing, duplicated, or conflicting proof raises before a partial view is
    returned.
    """
    if not isinstance(source, BodyCandidateSequenceView):
        raise ImportValidationError("body row binding requires BodyCandidateSequenceView")
    if not isinstance(bridge, BodyCandidateRegistryBridge):
        raise ImportValidationError("body row binding requires BodyCandidateRegistryBridge")
    if isinstance(emissions, (str, bytes, bytearray)):
        raise ImportValidationError("body row emissions must be a sequence")
    try:
        emission_tuple = tuple(emissions)
    except TypeError as exc:
        raise ImportValidationError("body row emissions must be a sequence") from exc
    try:
        source_ids = tuple(source.source_identities)
    except TypeError as exc:
        raise ImportValidationError(
            "body row binding source identities are not a sequence"
        ) from exc
    try:
        source_id_set = set(source_ids)
    except TypeError as exc:
        raise ImportValidationError("body row binding source identities are not hashable") from exc
    if len(source_id_set) != len(source_ids):
        raise ImportValidationError("body row binding has duplicate source identities")
    if len(emission_tuple) != len(source_ids):
        raise ImportValidationError("body row binding requires one emission per source identity")

    # Validate the immutable L2 projection shape before consuming it.  These
    # are closure checks over facts already carried by the source view; do not
    # reconstruct graph edges or infer missing parents here.
    def _closed_identity_pairs(
        values: object, label: str, *, value_label: str
    ) -> dict[BodyWindowIdentity, object]:
        try:
            entries = tuple(values)
        except TypeError as exc:
            raise ImportValidationError(f"body row binding source {label} is not a sequence") from exc
        result: dict[BodyWindowIdentity, object] = {}
        for entry in entries:
            if not isinstance(entry, (tuple, list)) or len(entry) != 2:
                raise ImportValidationError(f"body row binding source {label} entry is malformed")
            identity, value = entry
            try:
                known_identity = identity in source_id_set
                duplicate_identity = identity in result
            except TypeError as exc:
                raise ImportValidationError(
                    f"body row binding source {label} identity is not hashable"
                ) from exc
            if not known_identity:
                raise ImportValidationError(f"body row binding source {label} has unknown identity")
            if duplicate_identity:
                raise ImportValidationError(f"body row binding source {label} has duplicate identity")
            result[identity] = value
        if set(result) != source_id_set:
            raise ImportValidationError(
                f"body row binding source {label} identities are not closed"
            )
        return result

    edge_map = _closed_identity_pairs(source.edges, "edges", value_label="children")
    for parent, children in edge_map.items():
        try:
            child_tuple = tuple(children)
        except TypeError as exc:
            raise ImportValidationError(
                "body row binding source edges children are not a sequence"
            ) from exc
        try:
            child_set = set(child_tuple)
        except TypeError as exc:
            raise ImportValidationError(
                "body row binding source edges contain an unhashable endpoint"
            ) from exc
        if len(child_set) != len(child_tuple):
            raise ImportValidationError("body row binding source edges have duplicate child")
        try:
            unknown_child = any(child not in source_id_set for child in child_tuple)
        except TypeError as exc:
            raise ImportValidationError(
                "body row binding source edges contain an unhashable endpoint"
            ) from exc
        if unknown_child:
            raise ImportValidationError("body row binding source edges have unknown endpoint")

    ordinal_map = _closed_identity_pairs(
        source.source_ordinals, "source ordinal", value_label="ordinal"
    )
    for ordinal in ordinal_map.values():
        if not isinstance(ordinal, tuple) or any(
            not isinstance(value, int) or isinstance(value, bool) for value in ordinal
        ):
            raise ImportValidationError("body row binding source ordinal is malformed")

    # In particular, no missing/extra component member may be silently ignored.
    try:
        physical = tuple(source.physical_identities)
        physical_set = set(physical)
    except TypeError as exc:
        raise ImportValidationError(
            "body row binding source physical sequence is not hashable"
        ) from exc
    if len(physical) != len(source_ids) or len(physical_set) != len(physical) or physical_set != source_id_set:
        raise ImportValidationError("body row binding source physical sequence is not closed")
    try:
        components = tuple(tuple(component) for component in source.components)
    except TypeError as exc:
        raise ImportValidationError(
            "body row binding source components are not a sequence"
        ) from exc
    flattened = tuple(identity for component in components for identity in component)
    if any(not component for component in components):
        raise ImportValidationError("body row binding source components are not canonical")
    try:
        flattened_set = set(flattened)
    except TypeError as exc:
        raise ImportValidationError(
            "body row binding source components contain an unhashable identity"
        ) from exc
    if flattened != physical or len(flattened_set) != len(flattened):
        raise ImportValidationError("body row binding source components are not canonical")
    try:
        unknown_component = any(identity not in source_id_set for identity in flattened)
    except TypeError as exc:
        raise ImportValidationError(
            "body row binding source components contain an unhashable identity"
        ) from exc
    if unknown_component:
        raise ImportValidationError("body row binding source component has unknown identity")

    by_identity: dict[BodyWindowIdentity, BodyRowEmission] = {}
    row_identities_by_identity: dict[BodyWindowIdentity, RowIdentity] = {}
    row_ids: set[RowIdentity] = set()
    canonical_sources = {
        json.dumps(canonical_identity_record(identity), ensure_ascii=False, sort_keys=True): identity
        for identity in source_ids
    }
    for emission in emission_tuple:
        if not isinstance(emission, BodyRowEmission):
            raise ImportValidationError("body row binding requires BodyRowEmission values")
        try:
            marker = json.dumps(dict(emission.identity), ensure_ascii=False, sort_keys=True)
        except (TypeError, ValueError) as exc:
            raise ImportValidationError("body emission has malformed source identity") from exc
        identity = canonical_sources.get(marker)
        if identity is None:
            raise ImportValidationError("body emission has unknown source identity")
        if identity in by_identity:
            raise ImportValidationError("body row binding has duplicate source emission")
        row_identity = _exact_row_identity(emission.row)
        if emission.relative_path != row_identity[0] or emission.row.relative_path != row_identity[0]:
            raise ImportValidationError("body emission path disagrees with exact row identity")
        if row_identity in row_ids:
            raise ImportValidationError("body row binding reuses one exact row for multiple occurrences")
        try:
            bridge_key = canonical_identity_key(identity)
            route = bridge.route_by_identity.get(identity)
            if route is None:
                route = bridge.route_by_identity[bridge_key]
            reuse = bridge.reuse_by_identity.get(identity)
            if reuse is None:
                reuse = bridge.reuse_by_identity[bridge_key]
        except (KeyError, TypeError) as exc:
            raise ImportValidationError("body row binding lacks registry route/reuse proof") from exc
        if (
            route.identity != identity
            or route.status != "mapped"
            or not route.relative_path
            or route.relative_path != row_identity[0]
        ):
            raise ImportValidationError("body row binding route proof is missing or disagrees")
        if reuse.identity != identity or reuse.decision not in {"append", "reuse"}:
            raise ImportValidationError("body row binding reuse proof is unresolved")
        if reuse.decision == "reuse":
            if reuse.baseline_row is None or _exact_row_identity(reuse.baseline_row) != row_identity:
                raise ImportValidationError("body reused emission does not match baseline exact row")
        elif reuse.baseline_row is not None:
            raise ImportValidationError("body append emission unexpectedly carries baseline row")
        by_identity[identity] = emission
        row_identities_by_identity[identity] = row_identity
        row_ids.add(row_identity)

    if set(by_identity) != set(source_ids):
        raise ImportValidationError("body row binding is missing a source occurrence")
    # Freeze the authoritative row identities once all emission proofs have
    # passed.  The three sequence projections below are pure order views over
    # this immutable index; they must not re-read row fields (which used to
    # make each row identity be validated four times for append emissions).
    row_identity_index = MappingProxyType(
        dict(row_identities_by_identity)
    )
    source_to_row = tuple((identity, row_identity_index[identity]) for identity in source_ids)
    physical_rows = tuple(row_identity_index[identity] for identity in physical)
    row_components = tuple(
        tuple(row_identity_index[identity] for identity in component)
        for component in components
    )
    return BodyRowSequenceView(source, source_to_row, physical_rows, row_components)


def render_body_review_rows(
    graph: BodyCandidateGraph,
    legacy_rows_by_path: Mapping[str, Sequence[object]],
    *,
    authoritative_paths: object = None,
    candidate_bridge: object = None,
    source_documents: object = None,
    registry_snapshot: object = None,
    seed_registry_snapshot: object = None,
) -> BodyRowSet:
    """Render review-only rows in the selected L2 physical sequence."""
    by_identity = {record.candidate.identity: record for record in graph.records}
    records = tuple(by_identity[identity] for identity in graph.sequence_view.physical_identities)
    if not isinstance(legacy_rows_by_path, Mapping):
        raise TypeError("legacy_rows_by_path must be a mapping")
    bridge_mode = candidate_bridge is not None
    if bridge_mode and not isinstance(candidate_bridge, BodyCandidateRegistryBridge):
        raise TypeError("candidate_bridge must be BodyCandidateRegistryBridge")
    seed_mode = source_documents is not None or registry_snapshot is not None
    if seed_mode and (source_documents is None or registry_snapshot is None):
        raise ImportValidationError("source_documents and registry_snapshot must be supplied together")
    registry_index = _registry_seed_index(registry_snapshot) if seed_mode else None
    if seed_registry_snapshot is not None and not seed_mode:
        raise ImportValidationError("seed registry requires authoritative source documents and registry")
    seed_registry = registry_snapshot if seed_registry_snapshot is None else seed_registry_snapshot
    seed_registry_index = registry_index if seed_registry_snapshot is None else _registry_seed_index(seed_registry)
    legacy_index = _legacy_seed_index(legacy_rows_by_path) if seed_mode else None
    # The bridge is required only when callers opt into authoritative route
    # evidence; synthetic/unit graphs remain valid regardless of their size.
    materialized_records = tuple(record for record in records if _materialized(record))
    # The bridge path is the production source-only/review-only route.  Keep
    # the legacy absorption diagnostic for synthetic/non-source-only callers,
    # but report the actual writer contract for source-only candidates: their
    # baseline rows are retained and only review rows are added.
    source_only_review_mode = bridge_mode or all(
        _value(candidate, "source_only", False) is True
        and _value(candidate, "publication", None) == "review-only"
        and _value(candidate, "runtime_runnable", None) is False
        for candidate in (_value(record, "candidate", None) for record in materialized_records)
    )
    dfs_indexes: dict[str, int] = {}
    record_by_identity: dict[str, object] = {}
    for index, record in enumerate(materialized_records):
        candidate = _value(record, "candidate", None)
        if candidate is None:
            continue
        identity_obj = _value(candidate, "identity", None)
        identity_key = _identity_key(identity_obj)
        dfs_indexes[identity_key] = index
        record_by_identity[identity_key] = record
    parent_candidates: dict[str, tuple[object, int | None]] = {}
    for record in materialized_records:
        parent_candidate = _value(record, "candidate", None)
        if parent_candidate is None:
            continue
        parent_identity = _value(parent_candidate, "identity", None)
        parent_slots = tuple(_value(parent_candidate, "slots", ()))
        for child_identity in tuple(_value(parent_candidate, "child_identities", ())):
            child_key = _identity_key(child_identity)
            if child_key not in record_by_identity:
                continue
            child_candidate = _value(record_by_identity[child_key], "candidate", None)
            parent_owner = _value(parent_candidate, "owner", None)
            child_owner = _value(child_candidate, "owner", None)
            if parent_owner is not None and child_owner is not None and parent_owner != child_owner:
                raise ImportValidationError("body child identity route owner mismatch")
            parent_route = _value(parent_candidate, "relative_path", None)
            child_route = _value(child_candidate, "relative_path", None)
            if isinstance(parent_route, str) and isinstance(child_route, str) and parent_route != child_route:
                raise ImportValidationError("body child identity route mismatch")
            matching_slot = _leftmost_parent_slot(parent_candidate, child_identity, parent_slots)
            if matching_slot is None:
                raise ImportValidationError("body child identity does not map to a parent slot")
            candidate_parent = (parent_identity, int(_value(matching_slot, "number", 0)))
            previous = parent_candidates.get(child_key)
            if previous is not None and _identity_key(previous[0]) != _identity_key(parent_identity):
                raise ImportValidationError("body child identity has multiple parent candidates")
            parent_candidates[child_key] = candidate_parent
    seen_identity: set[str] = set()
    seen_keys: set[str] = set()
    emissions: list[BodyRowEmission] = []
    buckets: dict[str, list[TranslationRow]] = defaultdict(list)
    sidecars: list[Mapping[str, object]] = []
    reasons_counter: Counter[str] = Counter()
    skipped = 0
    candidate_count = 0
    appended_row_count = 0
    reused_row_count = 0
    blank_count = 0
    context_cleaned = 0
    route_counts: Counter[str] = Counter()
    composition_counts: Counter[str] = Counter()
    composition_legacy_identities: set[tuple[str, str, str]] = set()
    slot_legacy_identities: set[tuple[str, str, str]] = set()
    node_row_identities: set[tuple[str, str, str]] = set()

    for record in records:
        if not _materialized(record):
            skipped += 1
            reasons_counter["not-materialized"] += 1
            continue
        candidate_count += 1
        candidate = _value(record, "candidate", None)
        if candidate is None:
            raise ImportValidationError("materialized body record has no candidate")
        identity_obj = _value(candidate, "identity", None)
        identity = _identity_record(identity_obj)
        validate_body_source_guards(candidate, source_documents)
        identity_key = json.dumps(identity, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
        if identity_key in seen_identity:
            raise ImportValidationError("duplicate materialized body identity")
        seen_identity.add(identity_key)
        source_kind = _value(record, "source_kind", _value(candidate, "boundary_kind", "body"))
        if not isinstance(source_kind, str) or not source_kind:
            raise ImportValidationError("body source_kind must be a non-empty string")
        if bridge_mode:
            owner = _value(candidate, "owner", None)
            if not isinstance(owner, str) or owner not in {"s1", "s2"}:
                raise ImportValidationError("body candidate owner must be an explicit s1/s2 route owner")
            path, route_evidence, reuse_evidence = _strict_bridge_evidence(
                candidate_bridge, identity_obj, candidate, authoritative_paths
            )
        else:
            owner = _owner(candidate)
            path = _route_for(record, candidate, authoritative_paths)
            route_evidence = None
            reuse_evidence = None
        route_counts[path] += 1
        buckets.setdefault(path, [])
        key = _deterministic_key(source_kind, identity_obj)
        original = _value(candidate, "original", None)
        slots = tuple(_value(candidate, "slots", ()))
        if not isinstance(original, str) or not original:
            raise ImportValidationError("body candidate original is missing")
        if not slots:
            raise ImportValidationError("body candidate has no slots")
        seen_tokens: set[str] = set()
        for slot in slots:
            token, _ = _slot_fields(slot)
            if token in seen_tokens:
                raise ImportValidationError(f"body candidate token closure failed: duplicate token {token}")
            seen_tokens.add(token)
            if original.count(token) != 1:
                raise ImportValidationError(f"body candidate token closure failed: {token}")
        expected_tokens = {str(_value(slot, "token", "")) for slot in slots}
        extras = [token for token in _TOKEN_MARKER.findall(original) if token not in expected_tokens]
        if extras:
            raise ImportValidationError(f"body candidate token closure failed: unknown token {extras[0]}")
        migration_reasons = () if bridge_mode else ("legacy-missing",)
        is_reused = reuse_evidence is not None and reuse_evidence.decision == "reuse"
        legacy_row = reuse_evidence.baseline_row if is_reused else None
        translation = legacy_row.translation if legacy_row is not None else ""
        seed = None
        if seed_mode and not is_reused:
            seed = _seed_body_from_source(
                candidate,
                path,
                legacy_rows_by_path,
                source_documents,
                seed_registry,
                seed_registry_index,
                legacy_index,
            )
            migration_reasons = tuple(dict.fromkeys(migration_reasons + seed.reasons))
            if seed.status != "missing":
                translation = seed.translation
        if is_reused:
            reused_row_count += 1
        if is_reused and legacy_row is not None:
            key = legacy_row.key
        if key in seen_keys:
            raise ImportValidationError("duplicate materialized body key")
        seen_keys.add(key)
        context = _render_context(candidate, slots)
        bb_slots = _building_block_slots(candidate)
        if bb_slots:
            # Keep exact pointers beside the source sentence.  The slot token
            # remains opaque and is never expanded into a definition body.
            context += "\nBuildingBlocks:"
            context += "\n" + "\n".join(
                f"{item['token']} -> {item['target']} @ {item['source_pointer']}"
                for item in bb_slots
            )
        if seed is not None and seed.status != "missing" and not bridge_mode:
            # The legacy unbridged draft API derives visible source branches
            # alongside its translation seed.  In the authoritative bridge
            # path, source display belongs to the fresh, source-reproved
            # candidate above, not to this migration renderer: it cannot
            # expand opaque BB calls or distinguish transparent controls.
            # Seed translations, exact carriers/stages and archive evidence
            # still flow unchanged through both paths.
            prefix, separator, _ = context.partition("\nSlots:")
            lines = [prefix, "Slots:"] if separator else ["Slots:"]
            for token, slot_context in seed.context_slots.items():
                lines.append(f"{token} = {slot_context}")
            lines.extend(line for line in context.splitlines()
                         if line.startswith("Template slot sources: "))
            context = "\n".join(lines)
        # Keep the exact legacy key/translation when a draft is reused, but
        # never carry its context forward.  Context is derived from the
        # current source candidate above; an old ParaTranz context may contain
        # translated full sentences or leaf expressions and must not become a
        # source/identity candidate on the next review export.
        row_context_changed = False
        if is_reused and legacy_row is not None:
            legacy_context = _value(legacy_row, "context", None)
            # A body row's context is derived from the current exact
            # candidate.  Reusing a legacy context (even when it contains no
            # CJK) leaves stale pointers/windows and can make the row appear
            # to belong to a different story location after regeneration.
            # Preserve only the legacy row's translation/stage/key here.
            reused_context = context
            row_context_changed = reused_context != legacy_context
            row = replace(
                legacy_row,
                relative_path=path,
                context=reused_context,
            )
        else:
            row = TranslationRow(path, key, original, translation, 0, context)
        cleaned_row_context = sanitize_context(row.context)
        row_context_changed = row_context_changed or cleaned_row_context != row.context
        row = replace(row, context=cleaned_row_context)
        if row_context_changed:
            context_cleaned += 1
        evidence = _value(record, "control_evidence", {})
        sidecar = {
            "publication_gate": "closed",
            "data_status": "draft",
            "runtime_runnable": False,
            "publication": False,
            "runtime_publication_claim": False,
            "control_evidence": dict(evidence) if isinstance(evidence, Mapping) else {},
        }
        ordering = _ordering_metadata(
            candidate,
            source_documents,
            registry_snapshot,
            dfs_indexes,
            parent_candidates,
            registry_index,
        )
        if is_reused and legacy_row is not None:
            matches = tuple(re.findall(r"(⟦[^⟦⟧]*:(\d{2})⟧)", legacy_row.original))
            baseline_tokens = {int(number): token for token, number in matches}
            ordering_slots = ordering["slots"]
            slot_numbers = [slot["number"] for slot in ordering_slots]
            if len(matches) == len(baseline_tokens) and sorted(baseline_tokens) == slot_numbers:
                for slot in ordering_slots:
                    slot["token"] = baseline_tokens[slot["number"]]
        sidecar["ordering"] = ordering
        node_row_identities.add((row.relative_path, row.key, row.original))
        slot_legacy_identities.update(
            tuple(exact)
            for slot in ordering["slots"]
            for exact in slot["legacy_exact_identities"]
        )
        if seed is not None:
            composition_counts[seed.status] += 1
            sidecar.update(
                {
                    "composition_status": seed.status,
                    "composition_exact_triples": [list(item) for item in seed.exact_triples],
                    "composition_stages": list(seed.stages),
                    "composition_fallback_pointers": list(seed.fallback_pointers),
                    "composition": {
                        "status": seed.status,
                        "exact_triples": [list(item) for item in seed.exact_triples],
                        "stages": list(seed.stages),
                        "fallback_pointers": list(seed.fallback_pointers),
                    },
                }
            )
            composition_legacy_identities.update(seed.exact_triples)
        if bridge_mode:
            assert route_evidence is not None and reuse_evidence is not None
            sidecar.update(
                {
                    "runtime_publication_claim": False,
                    "source_only": True,
                    "publication": False,
                    "owner": owner,
                    "disposition": "reused" if is_reused else "append",
                    "route_provenance": route_evidence.to_record(),
                    "reuse_provenance": dict(reuse_evidence.provenance),
                    "bridge_decision": reuse_evidence.decision,
                }
            )
        emission = BodyRowEmission(row, path, identity, source_kind, sidecar, migration_reasons)
        emissions.append(emission)
        if not is_reused:
            buckets[path].append(row)
            appended_row_count += 1
        if not translation:
            blank_count += 1
        sidecar_record = {"relative_path": path, "identity": identity, "source_kind": source_kind, "sidecar": dict(sidecar), "migration_reasons": list(migration_reasons), "disposition": "reused" if is_reused else "append"}
        if bridge_mode:
            sidecar_record["owner"] = owner
        sidecars.append(sidecar_record)
        reasons_counter.update(migration_reasons)

    reason_counts = dict(sorted(reasons_counter.items()))
    absorbed_legacy_identities = (
        (composition_legacy_identities - slot_legacy_identities - node_row_identities) & legacy_index.exact.keys()
        if legacy_index is not None
        else set()
    )
    summary: dict[str, object] = {
        "emissions": len(emissions),
        "candidate_count": candidate_count,
        "appended_row_count": appended_row_count,
        "reused_row_count": reused_row_count,
        "unresolved_candidate_count": candidate_count - appended_row_count - reused_row_count,
        "migrated_count": 0,
        "blank_count": blank_count,
        "context_cleaned": context_cleaned,
        "route_counts": dict(sorted(route_counts.items())),
        "paths": len(buckets),
        "skipped": skipped,
        "reasons": reason_counts,
        "migration_reasons": reason_counts,
        "legacy_rows_unchanged": source_only_review_mode or not absorbed_legacy_identities,
    }
    if seed_mode:
        summary["composition_counts"] = dict(sorted(composition_counts.items()))
    if bridge_mode:
        assert candidate_bridge is not None
        summary["bridge_summary"] = dict(candidate_bridge.summary)
    return BodyRowSet(tuple(emissions), {path: tuple(rows) for path, rows in buckets.items()}, tuple(sidecars), summary)


__all__ = (
    "BodyRowEmission",
    "BodyRowSequenceView",
    "BodyRowSet",
    "bind_body_row_sequence",
    "body_candidate_context",
    "refresh_body_row_context",
    "refresh_template_membership",
    "render_body_review_rows",
    "seed_body_review_root_from_legacy",
)
