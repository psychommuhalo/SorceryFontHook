"""Static, source-only coverage for exact body render windows.

This module is intentionally independent of the generic template discoverer.  It
consumes body-inventory records, re-proves each templateable window against the
authoritative joined document, and returns review-only candidates.
"""

from __future__ import annotations

from packages.packager.ast_schema import (
    BARRIER_KEYS as _HARD,
    is_condition_node as _condition_node,
    is_nullable_node as _nullable,
    is_render_node as _render_node,
    slot_token_name as body_visible_slot_name,
)
from packages.packager.source_order import _execution_path

import re
from collections import Counter
from dataclasses import dataclass, replace
from typing import Mapping, Sequence

from packages.packager.primitives import _canonical_sha256 as _sha, child_pointer as _child
from .body_boundary_templates import (
    BodySlot,
    BodyTemplateCandidate,
    BodyWindowIdentity,
    canonical_identity_record,
    is_body_dynamic_leaf,
    reproof_body_window,
    render_body_window_skeleton,
)
from packages.packager.structured_templates import condition_token_name
from packages.packager.primitives import ImportValidationError, _pointer_tokens, canonical_pointer, resolve_pointer
from packages.packager.structured_templates import _representative


_STRICT_KEYS = frozenset(
    (
        "identity",
        "window_canonical_sha256",
        "window_structure_fingerprint",
        "source_tree_sha256",
        "evidence_scope",
        "runtime_probe_evidence_bound",
        "runtime_publication_claim",
        "emitted",
        "runtime_runnable",
        "source_only",
        "publication",
        "runtime_probe_status",
    )
)

# A body-boundary candidate is always a review-only row.  Older inventories
# sometimes carried the generic ``.__template__`` (or the postpositive
# variant) in ``key``; preserving that suffix makes the row look like a
# runtime template to consumers which classify rows by suffix.  Normalize all
# known synthetic suffixes at this boundary so the source inventory cannot
# reintroduce the old shape.
_SYNTHETIC_TEMPLATE_SUFFIXES = (
    ".__template__",
    ".__body_template__",
    ".__postpositive_template__",
)


def _canonical_body_template_key(value: object) -> str:
    """Return ``value`` with exactly the review-only body suffix.

    The inventory key is descriptive metadata, not identity.  Strip any
    synthetic suffix supplied by a prior exporter (including repeated stale
    suffixes) and append the one suffix owned by this module.  This keeps body
    candidates out of the ordinary runtime-template classification while
    preserving their stable, human-readable prefix.
    """

    key = str(value or "")
    changed = True
    while changed:
        changed = False
        for suffix in _SYNTHETIC_TEMPLATE_SUFFIXES:
            if key.endswith(suffix):
                key = key[: -len(suffix)]
                changed = True
                break
    return f"{key}.__body_template__"


def canonical_body_owner(route: str) -> str:
    """Canonicalize the four supported body routes, rejecting aliases."""
    aliases = {"s1": "s1", "s1-reference": "s1", "s2": "s2", "s2-reference": "s2"}
    try:
        return aliases[route]
    except (KeyError, TypeError) as exc:
        raise ImportValidationError(f"unsupported body owner route: {route!r}") from exc


def _identity(record: Mapping[str, object]) -> BodyWindowIdentity:
    raw = record.get("identity")
    source = raw if isinstance(raw, Mapping) else record
    if isinstance(raw, Mapping):
        for field in ("document_id", "source_pointer", "window", "execution_path"):
            if field in record and field in raw:
                outer = tuple(record[field]) if field == "window" and isinstance(record[field], list) else record[field]
                nested = tuple(raw[field]) if field == "window" and isinstance(raw[field], list) else raw[field]
                if outer != nested:
                    raise ImportValidationError(f"body record identity mismatch for {field}")
    try:
        document_id = source["document_id"]
        pointer = source["source_pointer"]
        window = source["window"]
        path = source["execution_path"]
    except KeyError as exc:
        raise ImportValidationError(f"body record missing identity field: {exc.args[0]}") from exc
    if isinstance(window, list):
        window = tuple(window)
    try:
        return BodyWindowIdentity(document_id, pointer, window, path)  # type: ignore[arg-type]
    except (TypeError, ValueError) as exc:
        raise ImportValidationError(f"invalid body window identity: {record!r}") from exc


def _generic_evidence_is_trusted(value: Mapping[str, object], identity: BodyWindowIdentity) -> bool:
    """Recognize the authoritative structured-template inventory schema."""
    required = ("layout_id", "pointer", "source_fingerprint", "full_source_sentence")
    if any(key not in value for key in required):
        return False
    layout_id, pointer, fingerprint, sentence = (value[key] for key in required)
    if not isinstance(layout_id, str) or not layout_id:
        return False
    if not isinstance(pointer, str) or pointer != identity.source_pointer:
        return False
    if not isinstance(fingerprint, str) or re.fullmatch(r"[0-9a-f]{64}", fingerprint) is None:
        return False
    return isinstance(sentence, str)


def _derived_strict(identity: BodyWindowIdentity, source_tree_sha256: str, document: object) -> dict[str, object]:
    strict: dict[str, object] = {
        "identity": canonical_identity_record(identity),
        "source_tree_sha256": source_tree_sha256,
        "evidence_scope": "source-only",
        "runtime_probe_evidence_bound": False,
        "runtime_publication_claim": False,
        "emitted": False,
        "runtime_runnable": False,
        "source_only": True,
        "publication": "review-only",
        "runtime_probe_status": "not-probed",
    }
    try:
        content = resolve_pointer(document, identity.source_pointer)
        window = content[identity.window[0] : identity.window[1]] if isinstance(content, list) else None
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        window = None
    if "window_canonical_sha256" not in strict and window is not None:
        strict["window_canonical_sha256"] = _sha(window)
    if "window_structure_fingerprint" not in strict and window is not None:
        from packages.packager.structured_templates import canonical_structure_fingerprint

        strict["window_structure_fingerprint"] = canonical_structure_fingerprint(window)
    return strict


def _strict_overlay(record: Mapping[str, object], identity: BodyWindowIdentity, source_tree_sha256: str, document: object) -> tuple[dict[str, object], bool]:
    """Build complete reproof evidence and classify only trusted overlays as existing."""
    supplied: Mapping[str, object] | None = None
    explicit = False
    trusted_generic = False
    for key in ("strict_record", "strict_evidence"):
        if key in record:
            explicit = True
            value = record[key]
            if isinstance(value, Mapping) and value:
                supplied = value
            break
    if supplied is None and not explicit:
        evidence = record.get("evidence")
        if isinstance(evidence, Mapping) and _generic_evidence_is_trusted(evidence, identity):
            # Generic inventory evidence proves template provenance, while the
            # strict reproof record is derived from the authoritative document.
            supplied = None
            explicit = True
            trusted_generic = True
    if supplied is None and not explicit and "evidence" not in record and (_STRICT_KEYS - {"identity"}) & set(record):
        # Backwards-compatible top-level strict records used by static fixtures.
        supplied = record
        explicit = True
    strict = _derived_strict(identity, source_tree_sha256, document)
    had_strict = trusted_generic
    if supplied is not None:
        candidate = dict(supplied)
        required = _STRICT_KEYS | {"identity"}
        if required.issubset(candidate):
            supplied_identity = candidate.get("identity")
            if isinstance(supplied_identity, Mapping) and set(supplied_identity) == set(canonical_identity_record(identity)) | {"boundary_kind"}:
                # Inventory records carry a descriptive boundary_kind in identity;
                # strict identity itself is the frozen four-field identity.
                candidate["identity"] = {key: supplied_identity[key] for key in canonical_identity_record(identity)}
            if isinstance(candidate.get("identity"), Mapping):
                strict.update(candidate)
                had_strict = True
    return strict, had_strict






def _dynamic_node_kind(value: object) -> str | None:
    """Return the direct dynamic-leaf kind shared by body-boundary helpers."""

    if not is_body_dynamic_leaf(value):
        return None
    if _condition_node(value):
        return "condition"
    render = _render_node(value)
    if render is not None:
        return render
    if isinstance(value, Mapping) and isinstance(value.get("buildingBlock"), str):
        return "buildingBlock"
    return None


def _visible(value: object) -> str:
    if isinstance(value, str):
        return value
    if isinstance(value, (list, tuple)):
        return "".join(_visible(item) for item in value)
    if not isinstance(value, Mapping):
        return ""
    dynamic = _render_node(value)
    if dynamic:
        alternatives = value[dynamic]
        assert isinstance(alternatives, list)
        inside = "|".join(_visible(item) or "∅" for item in alternatives)
        return f"[{inside}]" if dynamic == "tag" else f"{{{inside}}}"
    if isinstance(value, Mapping) and isinstance(value.get("buildingBlock"), str):
        return "{BuildingBlock:" + str(value["buildingBlock"]) + "}"
    if _condition_node(value):
        return "{" + _visible(value.get("then", "")) + "|" + _visible(value.get("otherwise", "")) + "}"
    return ""


def _validate_window(identity: BodyWindowIdentity, _document: object, window: object) -> bool:
    if not isinstance(window, (tuple, list)):
        return False
    direct: list[str] = []
    literals = False

    def nested(value: object) -> bool:
        nonlocal literals
        if isinstance(value, str):
            literals = literals or bool(value.strip())
            return True
        if isinstance(value, list):
            return all(nested(item) for item in value)
        if not isinstance(value, Mapping):
            return False
        if set(value) & _HARD:
            return False
        if _condition_node(value):
            # The predicate is deliberately opaque.  Only the visible branches
            # are recursively checked for hard controls or unknown mappings.
            return nested(value["then"]) and ("otherwise" not in value or nested(value["otherwise"]))
        if _dynamic_node_kind(value) == "buildingBlock":
            # BuildingBlock invocation data is an opaque direct leaf.  Its
            # definition and control closure are proven by the dedicated BB
            # classifier; static skeleton validation must not evaluate params.
            return True
        key = _render_node(value)
        if key:
            return nested(value[key])  # type: ignore[index]
        return False

    for item in window:
        if isinstance(item, str):
            literals = literals or bool(item.strip())
            continue
        if not isinstance(item, Mapping) or set(item) & _HARD:
            return False
        kind = _dynamic_node_kind(item)
        if kind == "condition":
            if not nested(item.get("then")):
                return False
            if "otherwise" in item and not nested(item.get("otherwise")):
                return False
            direct.append("condition")
            continue
        if kind is None:
            return False
        direct.append(kind)
        if kind == "buildingBlock":
            continue
        if not nested(item[kind]):
            return False
    return literals and bool(direct)


def _slots(identity: BodyWindowIdentity, window: Sequence[object]) -> tuple[BodySlot, ...]:
    result: list[BodySlot] = []
    for index, item in enumerate(window, identity.window[0]):
        kind = _dynamic_node_kind(item)
        if kind == "condition":
            then_text = _visible(item.get("then", ""))
            otherwise_text = _visible(item.get("otherwise", ""))
            name = condition_token_name(then_text, otherwise_text)
            pointer = _child(identity.source_pointer, index)
            token = f"⟦{name}:{len(result) + 1:02d}⟧"
            result.append(BodySlot(len(result) + 1, token, pointer, "condition",
                                   _nullable(item.get("then", "")) or _nullable(item.get("otherwise", "")),
                                   _visible(item)))
            continue
        if kind is None:
            continue
        pointer = _child(identity.source_pointer, index)
        # Reuse the body-visible naming policy so static candidates use
        # representative leaf text (for example, ``Will``/``Bid``) rather than
        # generic render behavior names (``Sequence``/``Cycle``).
        if kind == "buildingBlock":
            name = body_visible_slot_name(str(item["buildingBlock"]))
            behavior = f"buildingBlock: {item['buildingBlock']}"
        else:
            name = body_visible_slot_name(_representative(item))
            behavior = kind
        token = f"⟦{name}:{len(result) + 1:02d}⟧"
        result.append(BodySlot(len(result) + 1, token, pointer, behavior, _nullable(item), _visible(item)))
    return tuple(result)


def _category(slots: Sequence[BodySlot]) -> str:
    if len(slots) == 1 and slots[0].behavior == "sequence":
        return "sequence"
    if len(slots) == 1 and slots[0].behavior == "cycle":
        return "cycle"
    return "mixed"


def _route_owner(document_id: str, routes: object) -> str:
    expected = canonical_body_owner(document_id)
    if routes is None:
        return expected
    candidates: list[str] = []
    if isinstance(routes, Mapping):
        for alias, value in routes.items():
            if not isinstance(alias, str) or not isinstance(value, str):
                raise ImportValidationError("body owner routes must map strings to strings")
            owner = canonical_body_owner(alias)
            target = canonical_body_owner(value)
            if owner == expected:
                candidates.append(target)
    elif isinstance(routes, Sequence) and not isinstance(routes, (str, bytes)):
        for route in routes:
            if not isinstance(route, str):
                raise ImportValidationError("body owner routes must contain strings")
            owner = canonical_body_owner(route)
            if owner == expected:
                candidates.append(owner)
    else:
        raise ImportValidationError("body owner routes must be a mapping or sequence")
    if len(candidates) != 1 or candidates[0] != expected:
        raise ImportValidationError(f"multiple route owners for body document {document_id}")
    return expected


@dataclass(frozen=True)
class BodyTemplateDiscovery:
    candidates: tuple[BodyTemplateCandidate, ...]
    templateable_identities: tuple[BodyWindowIdentity, ...]
    existing_strict: tuple[BodyWindowIdentity, ...]
    omitted: tuple[BodyWindowIdentity, ...]
    coverage: Mapping[str, int]
    omitted_counts: Mapping[str, int]
    reasons: Mapping[str, int]

    @property
    def all_templateable_identities(self) -> tuple[BodyWindowIdentity, ...]:
        return self.templateable_identities

    @property
    def existing_strict_identities(self) -> tuple[BodyWindowIdentity, ...]:
        return self.existing_strict

    @property
    def omitted_identities(self) -> tuple[BodyWindowIdentity, ...]:
        return self.omitted

    @property
    def coverage_counts(self) -> dict[str, int]:
        return {
            **dict(self.coverage),
            "existing_strict": len(self.existing_strict),
            "omitted": len(self.omitted),
        }


def classify_body_records(records: Sequence[Mapping[str, object]]) -> dict[str, object]:
    counts = Counter(str(record.get("disposition", "missing")) for record in records)
    reasons = Counter(str(record.get("reason", "")) for record in records if record.get("reason") is not None)
    return {"counts": dict(counts), "reasons": dict(reasons)}


def discover_body_boundary_templates(
    records: Sequence[Mapping[str, object]],
    joined_documents: Mapping[str, object],
    source_tree_sha256: str,
    routes: object = None,
) -> BodyTemplateDiscovery:
    """Discover only strict source candidates from ``templateable`` records.

    Other inventory dispositions remain classification evidence and are never
    promoted to candidates; identity uniqueness is enforced across the
    templateable universe after that disposition filter.
    """
    if (
        not isinstance(source_tree_sha256, str)
        or re.fullmatch(r"[0-9a-f]{64}", source_tree_sha256) is None
        or source_tree_sha256 == "0" * 64
    ):
        raise ImportValidationError("source_tree_sha256 must be a SHA-256 digest")
    identities: list[BodyWindowIdentity] = []
    existing: list[BodyWindowIdentity] = []
    omitted: list[BodyWindowIdentity] = []
    candidates: list[BodyTemplateCandidate] = []
    seen: set[BodyWindowIdentity] = set()
    seen_slot_pointers: set[str] = set()
    omitted_counts: Counter[str] = Counter()
    reasons: Counter[str] = Counter()
    category_counts: Counter[str] = Counter()
    for record in records:
        if not isinstance(record, Mapping):
            raise ImportValidationError("body inventory record must be an object")
        identity = _identity(record)
        disposition = str(record.get("disposition", ""))
        if disposition != "templateable":
            omitted_counts[disposition or "missing"] += 1
            if record.get("reason") is not None:
                reasons[str(record["reason"])] += 1
            continue
        if identity in seen:
            raise ImportValidationError(f"duplicate body window identity: {canonical_identity_record(identity)}")
        seen.add(identity)
        identities.append(identity)
        document = joined_documents.get(identity.document_id)
        if document is None:
            raise ImportValidationError(f"unknown authoritative document: {identity.document_id}")
        if _execution_path(document, identity.source_pointer) != identity.execution_path:
            raise ImportValidationError(f"execution path does not match source pointer: {identity.source_pointer}")
        strict, had_strict = _strict_overlay(record, identity, source_tree_sha256, document)
        if strict.get("source_tree_sha256") != source_tree_sha256:
            raise ImportValidationError(f"source tree digest drift for {identity.document_id}")
        if had_strict:
            existing.append(identity)
        else:
            omitted.append(identity)
        try:
            proof = reproof_body_window(identity, joined_documents, strict, _validate_window)
        except (TypeError, ValueError, ImportValidationError) as exc:
            raise ImportValidationError(f"body source reproof failed for {identity.source_pointer} {identity.window}: {exc}") from exc
        window = proof["source_window"]
        assert isinstance(window, tuple)
        slots = _slots(identity, window)
        for slot in slots:
            if slot.absolute_pointer in seen_slot_pointers:
                raise ImportValidationError(f"duplicate body slot absolute pointer: {slot.absolute_pointer}")
        seen_slot_pointers.update(slot.absolute_pointer for slot in slots)
        category = _category(slots)
        if had_strict:
            pass
        else:
            category_counts[category] += 1
            omitted_counts[category] += 1
        owner = _route_owner(identity.document_id, routes)
        relative_path = str(record.get("relative_path") or f"Sorcery{identity.document_id[-1]}/body.json")
        key = _canonical_body_template_key(
            record.get("key")
            or f"{identity.document_id}.{identity.source_pointer.strip('/').replace('/', '.')}.{identity.window[0]}-{identity.window[1]}.{identity.execution_path.replace('/', '-') }"
        )
        slot_tokens: dict[int, str] = {}
        slot_iter = iter(slots)
        for index, item in enumerate(window):
            if _dynamic_node_kind(item) is not None:
                slot_tokens[index] = next(slot_iter).token
        try:
            original = render_body_window_skeleton(window, slot_tokens)
        except (TypeError, ValueError) as exc:
            raise ImportValidationError(
                f"body source skeleton failed for {identity.source_pointer} {identity.window}: {exc}"
            ) from exc
        candidates.append(
            BodyTemplateCandidate(
                identity=identity,
                boundary_kind=str(record.get("boundary_kind") or "render-window"),
                category=category,
                owner=owner,
                relative_path=relative_path,
                key=key,
                original=original,
                source_expression=_visible(window),
                source_fingerprint=str(proof["window_structure_fingerprint"]),
                window_sha256=str(proof["window_canonical_sha256"]),
                source_tree_sha256=str(proof["source_tree_sha256"]),
                slots=slots,
            )
        )
    candidates.sort(key=lambda candidate: (candidate.owner, _pointer_tokens(candidate.identity.source_pointer), candidate.identity.window, candidate.identity.execution_path))
    # Bind nested strict windows to the parent slot that owns their source
    # pointer.  This remains source metadata only; no AST is copied or moved.
    linked: list[BodyTemplateCandidate] = []
    for candidate in candidates:
        children = [
            other.identity
            for other in candidates
            if other.identity != candidate.identity
            and any(
                _pointer_tokens(other.identity.source_pointer)[: len(_pointer_tokens(slot.absolute_pointer))]
                == _pointer_tokens(slot.absolute_pointer)
                for slot in candidate.slots
            )
        ]
        children.sort(key=lambda identity: (_pointer_tokens(identity.source_pointer), identity.window, identity.execution_path))
        linked.append(replace(candidate, child_identities=tuple(children)))
    candidates = linked
    coverage = {"templateable": len(candidates), "sequence": category_counts["sequence"], "cycle": category_counts["cycle"], "mixed": category_counts["mixed"]}
    return BodyTemplateDiscovery(tuple(candidates), tuple(identities), tuple(existing), tuple(omitted), coverage, dict(omitted_counts), dict(reasons))


classify_body_boundary_records = classify_body_records


__all__ = (
    "BodyTemplateDiscovery",
    "canonical_body_owner",
    "classify_body_records",
    "classify_body_boundary_records",
    "discover_body_boundary_templates",
)
