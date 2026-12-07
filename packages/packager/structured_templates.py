"""Deterministic discovery of pure dynamic-sentence template layouts.

This module deliberately describes source ASTs without changing them.  The
compiler can later choose a fixed-shape rewrite or late binding from the
unchanged pointers recorded here.
"""

from __future__ import annotations

import hashlib
import json
import re
from dataclasses import dataclass, replace
from pathlib import PurePosixPath
from typing import Any, Iterable, Mapping, Sequence

from .ast_schema import (
    BARRIER_KEYS as _SIDE_EFFECT_NODES,
    RENDER_KEYS,
    VISIBLE_WORD as _VISIBLE_WORD,
    WORD as _WORD,
    is_condition_node as _condition_boundary,
    is_read_only_condition as _read_only_condition_predicate,
    slot_token_name,
    slot_token_name as body_visible_slot_name,
)
from .core import TranslationRow
from .primitives import ImportValidationError, _pointer_tokens, canonical_pointer, resolve_pointer


_RENDER_NODES = RENDER_KEYS | {"condition"}
_OPTION_NODE_FIELDS = frozenset(
    (
        "option",
        "linkPath",
        "condition",
        "mapRef",
        "entranceMapRef",
        "teleport",
        "userInfo",
        "debugOnlyOption",
    )
)
_ACTION_NODE_FIELDS = frozenset(("action", "userInfo"))
_TOKEN = re.compile(r"⟦[^⟧]+⟧")


@dataclass(frozen=True)
class SlotSpec:
    number: int
    name: str
    source_pointer: str
    runtime_path: str
    behavior: str
    nullable: bool
    representative: str
    source_expression: str = ""


@dataclass(frozen=True)
class TemplateSpec:
    relative_path: str
    key: str
    source_pointer: str
    layout_id: str
    canonical_original: str
    source_fingerprint: str
    slots: tuple[SlotSpec, ...]
    child_layout_ids: tuple[str, ...]
    source_child_count: int
    source_slot_indices: tuple[int, ...]
    fixed_shape_eligible: bool
    execution_mode: str
    full_source_sentence: str
    parent_layout_id: str | None
    parent_slot_number: int | None
    parent_slot_name: str | None
    # Opaque BuildingBlock templates are deliberately review-only.  The
    # generic discovery path keeps these at their safe defaults; callers must
    # opt in with explicit source-only evidence before any such slot can be
    # represented.
    evidence_scope: str = "runtime"
    runtime_probe_evidence_bound: bool = True
    # Runtime templates opt in by default.  Source-only/dynamic-only drafts
    # override this explicitly below, so a false claim remains a hard
    # non-publication signal for every downstream consumer.
    runtime_publication_claim: bool = True
    source_only: bool = False
    publication: str = "runtime"

    @property
    def runtime_probe_required(self) -> bool:
        """Whether this draft needs a runtime probe before publication.

        Dynamic-only arrays have no literal boundary to anchor a rewrite, so
        their source shape is useful for review but is not runtime evidence.
        Keep this as derived metadata to avoid adding a second publication
        gate or changing the persisted row schema.
        """
        return self.execution_mode == "dynamic-only"

    @property
    def runtime_probe_status(self) -> str:
        return "probe-required" if self.runtime_probe_required else "not-probed"

    @property
    def source_only_flags(self) -> dict[str, object]:
        """Publication flags for review-only template drafts.

        Generic templates have runtime defaults.  Dynamic-only arrays and
        explicitly evidenced opaque BuildingBlocks use restrictive flags so
        consumers can keep them out of runtime publication.
        """
        flags = {
            "evidence_scope": self.evidence_scope,
            "runtime_probe_evidence_bound": self.runtime_probe_evidence_bound,
            "runtime_publication_claim": self.runtime_publication_claim,
            "source_only": self.source_only,
            "publication": self.publication,
        }
        if self.runtime_probe_required:
            flags["runtime_probe_status"] = self.runtime_probe_status
        return flags


def template_spec_allows_publication(spec: TemplateSpec) -> bool:
    """Return whether ``spec`` may enter a runtime publication path.

    This is intentionally the single shared policy point for exporter,
    registry, and render-inventory consumers.  A source-only marker, an
    explicit review-only publication, or an explicit false runtime claim is
    sufficient to keep the layout out of runtime publication.
    """

    return (
        getattr(spec, "source_only", False) is not True
        and getattr(spec, "publication", "runtime") != "review-only"
        and getattr(spec, "runtime_publication_claim", True) is not False
    )


@dataclass(frozen=True)
class _OpaqueBuildingBlockEvidence:
    """Validated, source-only permission to expose opaque BB invocations.

    A BuildingBlock is never inferred from source shape.  This small internal
    projection is populated only by :func:`_parse_opaque_building_block_evidence`
    after the caller has supplied explicit non-publishable evidence.  The
    source AST itself remains untouched.
    """

    # Keep the target bound to the exact invocation pointer.  A target-only
    # allow-list would turn every call to (for example) ``CapNth`` into a
    # template, including calls that have a different closure or state.
    invocations: Mapping[str, str]
    representatives: Mapping[str, str]

    def permits(self, value: object, path: tuple[str | int, ...]) -> bool:
        if not isinstance(value, Mapping) or set(value) not in ({"buildingBlock"}, {"buildingBlock", "params"}):
            return False
        target = value.get("buildingBlock")
        if not isinstance(target, str):
            return False
        return self.invocations.get(_pointer_text(path)) == target

    def representative(self, value: Mapping[str, object], path: tuple[str | int, ...]) -> str:
        pointer = _pointer_text(path)
        explicit = self.representatives.get(pointer)
        if explicit:
            return explicit
        target = value.get("buildingBlock")
        return str(target) if isinstance(target, str) else "BuildingBlock"


def _canonical_shape(value: object, field: str | None = None) -> object:
    """Return a JSON-safe AST shape that intentionally omits localized text."""
    if value is None:
        return ["null"]
    if isinstance(value, bool):
        return ["bool", value]
    if isinstance(value, int | float):
        return ["number", value]
    if isinstance(value, str):
        if field == "condition":
            return ["control-string", value]
        return ["string"]
    if isinstance(value, list):
        return ["array", [_canonical_shape(item, field) for item in value]]
    if isinstance(value, Mapping):
        return [
            "object",
            [[key, _canonical_shape(value[key], key)] for key in sorted(value)],
        ]
    return ["unsupported", type(value).__qualname__]


def canonical_structure_fingerprint(node: object) -> str:
    """Hash the node's canonical AST shape, independently of leaf wording."""
    canonical = json.dumps(
        _canonical_shape(node), ensure_ascii=False, separators=(",", ":"), allow_nan=False
    )
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def _recognized_node(value: object) -> bool:
    if not isinstance(value, Mapping) or len(value) == 0:
        return False
    if set(value) & _SIDE_EFFECT_NODES:
        return False
    if "condition" in value:
        return _condition_boundary(value) and isinstance(value["condition"], str)
    return len(value) == 1 and next(iter(value)) in _RENDER_NODES


def _expression_condition_boundary(value: object) -> bool:
    """Return whether a condition carries an executable expression predicate."""

    return _condition_boundary(value) and isinstance(value.get("condition"), Mapping)


def _is_control_node(value: object, path: tuple[str | int, ...]) -> bool:
    """Return whether ``value`` is an AST control node, not a container.

    Ink documents use mappings for both AST nodes and named containers.  A
    stitch can legitimately be named ``return`` (or ``option``/``func``), so
    checking ``set(value) & _SIDE_EFFECT_NODES`` is too broad: it treats a
    complete ``stitches`` mapping as a control barrier.  Control nodes have a
    small, shape-defined field set; named stitch containers are traversed by
    key, including when one of those names collides with a control keyword.

    ``path`` is used for the one ambiguous schema position: a mapping whose
    path ends in ``stitches`` is the named-stitch container itself, never one
    control node.  This also keeps a one-stitch container named ``return``
    from being mistaken for ``{"return": ...}``.
    """
    if not isinstance(value, Mapping) or not value or (
        path and path[-1] in {"stitches", "buildingBlocks"}
    ):
        return False
    keys = set(value)
    if "buildingBlock" in keys:
        # BuildingBlock has its own hard barrier in ``walk``.  Keep it out of
        # this predicate so the two policies cannot accidentally diverge.
        return False
    if len(keys) == 1 and next(iter(keys)) in {
        "set",
        "get",
        "divert",
        "doFuncs",
        "return",
        "func",
    }:
        return True
    if keys == {"func", "params"}:
        return True
    if "action" in keys and keys.issubset(_ACTION_NODE_FIELDS):
        return True
    if "option" in keys and keys.issubset(_OPTION_NODE_FIELDS):
        return True
    # A mapping carrying a control keyword but not matching its exact shape is
    # still executable data.  Treat malformed variants as barriers instead of
    # recursively discovering render-looking payloads below them.
    return bool(keys & _SIDE_EFFECT_NODES)


def _is_pure(value: object) -> bool:
    if isinstance(value, str):
        return True
    if isinstance(value, list):
        return all(_is_pure(item) for item in value)
    if not _recognized_node(value):
        return False
    assert isinstance(value, Mapping)
    if "condition" in value:
        return _is_pure(value["then"]) and (
            "otherwise" not in value or _is_pure(value["otherwise"])
        )
    key = next(iter(value))
    return isinstance(value[key], list) and all(_is_pure(item) for item in value[key])


def _representative(value: object) -> str:
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        return "".join(_representative(item) for item in value)
    if not isinstance(value, Mapping) or not _recognized_node(value):
        return ""
    if "condition" in value:
        primary = _representative(value["then"])
        return primary or _representative(value.get("otherwise", ""))
    key = next(iter(value))
    values = value[key]
    assert isinstance(values, list)
    for candidate in values:
        rendered = _representative(candidate)
        if rendered:
            return f"[{rendered}]" if key == "tag" else rendered
    return ""


def _behavior(value: Mapping[str, Any]) -> str:
    if "condition" in value:
        return f"condition: {value['condition']}"
    return next(iter(value))


def _slot_name(representative: str) -> str:
    return slot_token_name(representative, style="structured")


def _punctuation_suffix(representative: str) -> str:
    punctuation = "".join(ch for ch in representative if not ch.isspace())
    return "Period" if punctuation == "." else "Punctuation"


def _readable_alternative_name(value: Mapping[str, Any]) -> str | None:
    """Name a punctuation/word choice from both of its visible alternatives."""
    if "condition" in value:
        alternatives = (value.get("then", ""), value.get("otherwise", ""))
    else:
        alternatives = tuple(value[next(iter(value))])
    punctuation_names: list[str] = []
    word_names: list[str] = []
    for alternative in alternatives:
        representative = _representative(alternative)
        name = _slot_name(representative)
        if name != "Value":
            word_names.append(name)
            continue
        punctuation = "".join(ch for ch in representative if not ch.isspace())
        if punctuation and set(punctuation) <= {"-", "–", "—"}:
            punctuation_names.append("Dash")
    if punctuation_names and word_names:
        return f"{punctuation_names[0]}Or{word_names[0]}"
    return None


def _contextual_slot_name(node: list[Any], index: int, value: Mapping[str, Any]) -> str:
    """Repair only legacy ``Value`` slots from their render-boundary evidence."""
    representative = _representative(value)
    name = _slot_name(representative)
    if name != "Value":
        return name
    alternative_name = _readable_alternative_name(value)
    if alternative_name is not None:
        return alternative_name
    for adjacent in (*reversed(node[:index]), *node[index + 1 :]):
        adjacent_words = _WORD.findall(
            re.sub(r"<[^>]*>", " ", _representative(adjacent))
        )
        if adjacent_words:
            context = "".join(
                word[:1].upper() + word[1:] for word in adjacent_words[-3:]
            )
            return context + _punctuation_suffix(representative)
    return name


def _unabstracted(value: object) -> str:
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        return "".join(_unabstracted(item) for item in value)
    if not isinstance(value, Mapping) or not _recognized_node(value):
        return ""
    if "condition" in value:
        then = _unabstracted(value["then"]) or "∅"
        otherwise = _unabstracted(value.get("otherwise", "")) or "∅"
        return f"{{{then}|{otherwise}}}"
    key = next(iter(value))
    alternatives = value[key]
    assert isinstance(alternatives, list)
    rendered = "|".join(_unabstracted(item) or "∅" for item in alternatives)
    if key == "tag":
        return f"[{rendered}]"
    return f"{{{rendered}}}"


def _fixed_shape_eligible(node: list[Any], slot_indices: tuple[int, ...]) -> bool:
    """Whether every literal boundary has an existing string child to rewrite."""
    if not slot_indices:
        return False
    boundaries = [range(0, slot_indices[0])]
    boundaries.extend(range(left + 1, right) for left, right in zip(slot_indices, slot_indices[1:]))
    boundaries.append(range(slot_indices[-1] + 1, len(node)))
    return all(any(isinstance(node[index], str) for index in boundary) for boundary in boundaries)


def _source_prefix(translation_file: str) -> tuple[str, str]:
    normalized = translation_file.replace("\\", "/")
    path = PurePosixPath(normalized)
    parts = path.parts
    game = next((part for part in parts if re.fullmatch(r"Sorcery[12]", part)), "Sorcery")
    filename = path.name
    for suffix in ("_extract.csv.json", ".csv.json", ".json"):
        if filename.endswith(suffix):
            filename = filename[: -len(suffix)]
            break
    return normalized, f"{game}.{filename}"


def _layout_prefix(document_id: str, translation_file: str) -> str:
    match = re.fullmatch(r"s([12])(?:-fight)?-([A-Za-z0-9_-]+)", document_id)
    if match:
        return f"s{match.group(1)}:{match.group(2)}"
    match = re.fullmatch(r"s([12]):([A-Za-z0-9_-]+)", document_id)
    if match:
        return document_id
    _, key_prefix = _source_prefix(translation_file)
    game, _, name = key_prefix.partition(".")
    part = game[-1] if game[-1:] in {"1", "2"} else document_id
    return f"s{part}:{name}"


def _pointer_text(path: tuple[str | int, ...]) -> str:
    return canonical_pointer(path)


def _proper_pointer_ancestor(ancestor: str, descendant: str) -> bool:
    ancestor_tokens = _pointer_tokens(ancestor)
    descendant_tokens = _pointer_tokens(descendant)
    return (
        len(ancestor_tokens) < len(descendant_tokens)
        and descendant_tokens[: len(ancestor_tokens)] == ancestor_tokens
    )


def _pointer_ast_order_key(pointer: str) -> tuple[tuple[int, int | str], ...]:
    """Sort source pointers in AST order, including condition branches."""
    branch_order = {"then": 0, "otherwise": 1}
    result: list[tuple[int, int | str]] = []
    for token in _pointer_tokens(pointer):
        if token.isascii() and token.isdecimal():
            result.append((0, int(token)))
        elif token in branch_order:
            result.append((1, branch_order[token]))
        else:
            result.append((2, token))
    return tuple(result)


def _nearest_parent_links(
    specs: tuple[TemplateSpec, ...],
) -> dict[str, tuple[TemplateSpec, SlotSpec]]:
    """Return only unambiguous nearest-template/owning-slot relationships."""
    links: dict[str, tuple[TemplateSpec, SlotSpec]] = {}
    by_pointer: dict[tuple, list[TemplateSpec]] = {}
    for spec in specs:
        by_pointer.setdefault(tuple(_pointer_tokens(spec.source_pointer)), []).append(spec)
    for child in specs:
        tokens = tuple(_pointer_tokens(child.source_pointer))
        nearest = []
        for depth in range(len(tokens) - 1, -1, -1):
            nearest = [parent for parent in by_pointer.get(tokens[:depth], ())
                       if parent.layout_id != child.layout_id]
            if nearest:
                break
        if len(nearest) != 1:
            continue
        parent = nearest[0]
        owning_slots = [
            slot
            for slot in parent.slots
            if _proper_pointer_ancestor(slot.source_pointer, child.source_pointer)
        ]
        if len(owning_slots) == 1:
            links[child.layout_id] = (parent, owning_slots[0])
    return links


def indexed_template_relations(specs):
    """Find publication parents using source-slot prefixes within each route."""
    slots = {}
    children = {spec.layout_id: [] for spec in specs}
    for spec in specs:
        for slot in spec.slots:
            slots.setdefault((spec.relative_path, slot.source_pointer), set()).add(spec.layout_id)

    parents = {}
    for spec in specs:
        parent = None
        pointer = spec.source_pointer
        while pointer:
            pointer = pointer.rpartition("/")[0]
            owners = slots.get((spec.relative_path, pointer))
            if owners:
                parent = max((owner for owner in owners if owner != spec.layout_id), default=None)
                if parent is not None:
                    children[parent].append(spec.layout_id)
                    break
        parents[spec.layout_id] = parent

    roots = {}
    for layout in parents:
        root = layout
        seen = set()
        while parents[root] is not None:
            if root in seen:
                raise ImportValidationError("template relation cycle")
            seen.add(root)
            root = parents[root]
        roots[layout] = root
    return parents, {key: tuple(sorted(values)) for key, values in children.items()}, roots


def close_source_template_parent_selection(
    discovered: Sequence[TemplateSpec],
    selected: Sequence[TemplateSpec],
    source_document: object,
    *,
    adapter_version: int = 2,
) -> tuple[TemplateSpec, ...]:
    """Close selected rows over their exact current-source ancestor owners.

    A parent with materialized child templates may have no ordinary legacy
    leaves of its own. Selecting only those children is not a closed source
    hierarchy. This adds their proved ancestors without detaching children,
    invoking source code, changing runtime flags, or guessing from English.
    """
    candidates = tuple(discovered)
    by_layout = {spec.layout_id: spec for spec in candidates}
    if len(by_layout) != len(candidates):
        raise ImportValidationError("duplicate discovered source template layout")
    expected_links = _nearest_parent_links(candidates)
    included: set[str] = set()
    pending = list(selected)
    while pending:
        spec = pending.pop()
        if by_layout.get(spec.layout_id) != spec:
            raise ImportValidationError("selected template is not its discovered source occurrence")
        if spec.layout_id in included:
            continue
        node = resolve_pointer(source_document, spec.source_pointer)
        prefix = spec.layout_id.rsplit(":", 1)[0]
        if (
            not isinstance(node, list)
            or len(node) != spec.source_child_count
            or _layout_for(prefix, tuple(_pointer_tokens(spec.source_pointer))) != spec.layout_id
            or hashlib.sha256(
                f"adapter-v{adapter_version}:{canonical_structure_fingerprint(node)}".encode("utf-8")
            ).hexdigest() != spec.source_fingerprint
        ):
            raise ImportValidationError("selected template has stale or wrong current source geometry")
        slots_by_index = dict(zip(spec.source_slot_indices, spec.slots))
        if len(slots_by_index) != len(spec.slots):
            raise ImportValidationError("selected template has ambiguous current source slots")
        skeleton = []
        for index, value in enumerate(node):
            if isinstance(value, str):
                skeleton.append(value)
                continue
            slot = slots_by_index.get(index)
            if slot is None or slot.source_pointer != spec.source_pointer + f"/{index}":
                raise ImportValidationError("selected template slot lacks exact current source pointer")
            if _recognized_node(value) and slot.source_expression != _unabstracted(value):
                raise ImportValidationError("selected template slot expression differs from current source")
            skeleton.append(f"⟦{slot.name}:{slot.number:02d}⟧")
        if "".join(skeleton) != spec.canonical_original:
            raise ImportValidationError("selected template fixed skeleton differs from current source")
        included.add(spec.layout_id)
        expected = expected_links.get(spec.layout_id)
        if expected is None:
            if spec.parent_layout_id is not None:
                raise ImportValidationError("selected template parent is absent or ambiguous in current source")
            continue
        parent, slot = expected
        if (
            parent.relative_path != spec.relative_path
            or spec.parent_layout_id != parent.layout_id
            or spec.parent_slot_number != slot.number
            or spec.parent_slot_name != slot.name
        ):
            raise ImportValidationError("selected template parent/slot disagrees with current source")
        pending.append(parent)
    return tuple(spec for spec in candidates if spec.layout_id in included)


def _key_for(key_prefix: str, path: tuple[str | int, ...]) -> str:
    public = ["else" if token == "otherwise" else str(token) for token in path]
    return f"{key_prefix}.{'.'.join(public)}.__template__"


def _layout_for(prefix: str, path: tuple[str | int, ...]) -> str:
    return f"{prefix}:{'.'.join(str(token) for token in path)}"


def _nested_list_paths(node: Mapping[str, Any], path: tuple[str | int, ...]) -> Iterable[tuple[str | int, ...]]:
    if "condition" in node:
        for key in ("then", "otherwise"):
            if isinstance(node.get(key), list):
                yield (*path, key)
        return
    key = next(iter(node))
    values = node[key]
    if isinstance(values, list):
        for index, value in enumerate(values):
            if isinstance(value, list):
                yield (*path, key, index)


def _parse_opaque_building_block_evidence(
    evidence: object,
) -> _OpaqueBuildingBlockEvidence:
    """Validate explicit source-only BB evidence without accepting publication.

    Accepted input is either an inventory-like mapping with ``records`` or a
    sequence of records.  Only exact invocation pointers and their target names
    are consumed; every record must carry source-only/non-publishable flags and
    a BuildingBlock render-window identity.  This intentionally rejects a bare
    boolean/list opt-in, so generic discovery cannot accidentally expose BBs.
    """
    container: Mapping[str, object] | None = evidence if isinstance(evidence, Mapping) else None
    if container is not None:
        raw_records = container.get("records")
        if raw_records is None:
            raw_records = container.get("building_block_records")
        if raw_records is None:
            raw_records = container.get("invocations")
        # A single persisted inventory record is also a useful explicit
        # evidence value.  Keep the accepted surface small and record-shaped.
        if raw_records is None and any(
            key in container
            for key in ("boundary_kind", "identity", "source_pointer", "building_block_pointer")
        ):
            raw_records = [container]
    else:
        raw_records = evidence
    if isinstance(raw_records, Mapping):
        # A compact pointer -> target form is convenient for callers that have
        # already selected exact source occurrences.  It is still explicit
        # source-only evidence; no target-only allow-list is accepted.
        raw_records = [
            {
                "boundary_kind": "building-block-invocation",
                "building_block_pointer": pointer,
                "target": target,
            }
            for pointer, target in raw_records.items()
        ]
    if not isinstance(raw_records, Sequence) or isinstance(raw_records, (str, bytes, bytearray)):
        raise ValueError("opaque_building_block_evidence must contain records")
    invocations: dict[str, str] = {}
    representatives: dict[str, str] = {}
    inherited_scope = container.get("evidence_scope") if container is not None else None
    inherited_probe_bound = (
        container.get("runtime_probe_evidence_bound") if container is not None else None
    )
    inherited_publication_claim = (
        container.get("runtime_publication_claim")
        if container is not None
        else None
    )
    inherited_publication = container.get("publication") if container is not None else None
    if inherited_scope is not None and inherited_scope != "source-only":
        raise ValueError("opaque BuildingBlock evidence must be source-only")
    if inherited_probe_bound is not None and inherited_probe_bound is not False:
        raise ValueError("opaque BuildingBlock evidence cannot claim runtime/probe")
    if inherited_publication_claim is not None and inherited_publication_claim is not False:
        raise ValueError("opaque BuildingBlock evidence cannot claim runtime/publication")
    if inherited_publication not in (None, False, "review-only"):
        raise ValueError("opaque BuildingBlock evidence cannot claim publication")
    for record in raw_records:
        if not isinstance(record, Mapping):
            raise ValueError("opaque BuildingBlock evidence record must be an object")
        # Evidence is source-only by contract.  Runtime/probe claims are never
        # accepted as a discovery permission.
        scope = record.get("evidence_scope", inherited_scope)
        if scope is not None and scope != "source-only":
            raise ValueError("opaque BuildingBlock evidence must be source-only")
        if (
            record.get("runtime_publication_claim", inherited_publication_claim or False)
            is not False
            or record.get("runtime_probe_evidence_bound", inherited_probe_bound or False)
            is not False
        ):
            raise ValueError("opaque BuildingBlock evidence cannot claim runtime/publication")
        identity = record.get("identity")
        if not isinstance(identity, Mapping):
            identity = record
        kind = record.get("boundary_kind", identity.get("boundary_kind"))
        if kind not in {
            "building-block-invocation",
            "building-block-render-window",
            # Parameterized/unsafe sibling windows are emitted by the body
            # inventory as barriers, while their exact opaque BB entries are
            # still useful source-only review evidence.
            "render-window-barrier",
        }:
            continue
        entries = identity.get("building_blocks", record.get("building_blocks"))
        if entries is None:
            pointer = identity.get("building_block_pointer", record.get("building_block_pointer"))
            target = identity.get("target", record.get("target"))
            entries = [{"source_pointer": pointer, "target": target}]
        if not isinstance(entries, Sequence) or isinstance(entries, (str, bytes, bytearray)):
            raise ValueError("opaque BuildingBlock evidence pointers are invalid")
        for entry in entries:
            if not isinstance(entry, Mapping):
                raise ValueError("opaque BuildingBlock evidence pointer is invalid")
            pointer = entry.get("source_pointer")
            target = entry.get("target")
            if not isinstance(pointer, str) or not pointer.startswith("/") or not isinstance(target, str) or not target:
                raise ValueError("opaque BuildingBlock evidence pointer/target is invalid")
            try:
                pointer_tokens = _pointer_tokens(pointer)
            except ValueError as exc:
                raise ValueError("opaque BuildingBlock evidence pointer is invalid") from exc
            if _pointer_text(pointer_tokens) != pointer:
                raise ValueError("opaque BuildingBlock evidence pointer is not canonical")
            previous = invocations.get(pointer)
            if previous is not None and previous != target:
                raise ValueError("opaque BuildingBlock evidence has conflicting invocation targets")
            invocations[pointer] = target
            visible = entry.get("representative", entry.get("source_expression"))
            if isinstance(visible, str) and visible:
                representatives.setdefault(pointer, visible)
    if not invocations:
        raise ValueError("opaque BuildingBlock evidence contains no invocations")
    return _OpaqueBuildingBlockEvidence(dict(invocations), dict(representatives))


def _reproof_opaque_building_block_evidence(
    source_document: object,
    evidence: _OpaqueBuildingBlockEvidence,
) -> None:
    """Bind each explicit opaque occurrence to the current source AST.

    The evidence is a review hint, not a second source of truth.  Re-resolve
    each pointer and require the exact ``buildingBlock`` invocation shape,
    including the target named by the evidence.  This keeps a stale or
    accidentally broad inventory from producing a draft for another call.
    """
    for pointer, target in evidence.invocations.items():
        try:
            value = resolve_pointer(source_document, pointer)
        except Exception as exc:
            raise ValueError(f"opaque BuildingBlock source pointer is stale: {pointer}") from exc
        if (
            not isinstance(value, Mapping)
            or set(value) not in ({"buildingBlock"}, {"buildingBlock", "params"})
            or value.get("buildingBlock") != target
        ):
            raise ValueError(f"opaque BuildingBlock source pointer does not match target: {pointer}")


def discover_templates(
    translation_file: str,
    document_id: str,
    source_document: object,
    *,
    adapter_version: int = 2,
    opaque_building_block_evidence: object | None = None,
    nested_review_only: bool = False,
) -> tuple[TemplateSpec, ...]:
    """Discover pure, re-orderable concat layouts without mutating the source.

    ``BuildingBlock`` invocations are barriers in the ordinary route.  A
    caller may explicitly pass source-only inventory evidence to expose exact
    invocation pointers as opaque, single slots for review.  Such specs are
    marked non-publishable and are never enabled merely because their source
    shape happens to look renderable.

    ``nested_review_only`` enables the narrow source-audit route for pure
    multi-render arrays hidden below a branch or render alternative.  It
    returns only candidates absent from ordinary discovery, and every result
    is source-only/review-only.  The route walks exact source pointers; it does
    not evaluate, rewrite, or flatten the AST.  Function and BuildingBlock
    payloads remain barriers, as does an impure ``sequence`` node.
    """
    if isinstance(adapter_version, bool) or not isinstance(adapter_version, int) or adapter_version < 1:
        raise ValueError("adapter_version must be a positive integer")
    relative_path, key_prefix = _source_prefix(translation_file)
    layout_prefix = _layout_prefix(document_id, translation_file)
    opaque_evidence = (
        None
        if opaque_building_block_evidence is None
        else _parse_opaque_building_block_evidence(opaque_building_block_evidence)
    )
    if opaque_evidence is not None:
        _reproof_opaque_building_block_evidence(source_document, opaque_evidence)

    building_blocks = (
        source_document.get("buildingBlocks", {})
        if isinstance(source_document, Mapping)
        else {}
    )
    if not isinstance(building_blocks, Mapping):
        building_blocks = {}

    def opaque(value: object, path: tuple[str | int, ...]) -> bool:
        return opaque_evidence is not None and opaque_evidence.permits(value, path)

    def recognized(value: object, path: tuple[str | int, ...]) -> bool:
        return _recognized_node(value) or opaque(value, path)

    purity: dict[object, bool] = {}

    def pure(value: object, path: tuple[str | int, ...]) -> bool:
        # Opaque evidence applies to a source occurrence, so include its path.
        key = id(value) if opaque_evidence is None else (id(value), path)
        if key not in purity:
            purity[key] = compute_purity(value, path)
        return purity[key]

    def compute_purity(value: object, path: tuple[str | int, ...]) -> bool:
        if isinstance(value, str):
            return True
        if isinstance(value, list):
            return all(pure(item, (*path, index)) for index, item in enumerate(value))
        if opaque(value, path):
            return True
        if not _recognized_node(value):
            return False
        assert isinstance(value, Mapping)
        if "condition" in value:
            return pure(value["then"], (*path, "then")) and (
                "otherwise" not in value or pure(value["otherwise"], (*path, "otherwise"))
            )
        key = next(iter(value))
        values = value[key]
        return isinstance(values, list) and all(
            pure(item, (*path, key, index)) for index, item in enumerate(values)
        )

    def singleton_selector(value: object) -> bool:
        # The containing list is one exact render window even without fixed
        # text. Its selector alternatives remain branches, not concat members.
        # A tag or opaque invocation alone is not a selector publication root.
        if not isinstance(value, list) or len(value) != 1:
            return False
        node = value[0]
        return _recognized_node(node) and (
            "condition" in node
            or (len(node) == 1 and next(iter(node)) in {"sequence", "cycle", "random"})
        )

    def template_concat(value: object, path: tuple[str | int, ...]) -> bool:
        if not isinstance(value, list) or not pure(value, path):
            return False
        direct_render_nodes = tuple(
            item
            for index, item in enumerate(value)
            if _recognized_node(item)
        )
        direct_nodes = tuple(
            item
            for index, item in enumerate(value)
            if recognized(item, (*path, index))
        )
        has_literal = any(isinstance(item, str) and item != "" for item in value)
        # Pure selector-only windows own a complete branch display too. They
        # share the existing review-only dynamic contract, never runtime proof.
        return bool(direct_nodes) and (
            has_literal
            or singleton_selector(value)
            or (
                len(direct_render_nodes) >= 2
                and len(direct_render_nodes) == len(direct_nodes)
            )
        )

    def expression_condition_branches(
        value: Mapping[str, object], path: tuple[str | int, ...]
    ) -> list[TemplateSpec]:
        """Walk only proven-safe render lists below a BuildingBlock condition."""
        if (
            not path
            or path[0] != "buildingBlocks"
            or not _expression_condition_boundary(value)
            or not _read_only_condition_predicate(value["condition"], building_blocks)
        ):
            return []

        def walk_branch(value: object, branch_path: tuple[str | int, ...]) -> list[TemplateSpec]:
            """Find safe render windows while keeping branch barriers closed."""
            if isinstance(value, list):
                if pure(value, branch_path):
                    return walk(value, branch_path)
                descendants: list[TemplateSpec] = []
                for index, item in enumerate(value):
                    item_path = (*branch_path, index)
                    if isinstance(item, list):
                        descendants.extend(walk_branch(item, item_path))
                    elif isinstance(item, Mapping):
                        if _expression_condition_boundary(item):
                            descendants.extend(expression_condition_branches(item, item_path))
                        elif _recognized_node(item) and pure(item, item_path):
                            descendants.extend(walk(item, item_path))
                return descendants
            if isinstance(value, Mapping):
                if _expression_condition_boundary(value):
                    return expression_condition_branches(value, branch_path)
                if _recognized_node(value) and pure(value, branch_path):
                    return walk(value, branch_path)
            return []

        descendants: list[TemplateSpec] = []
        for branch in ("then", "otherwise"):
            branch_value = value.get(branch)
            branch_path = (*path, branch)
            descendants.extend(walk_branch(branch_value, branch_path))
        return descendants

    def representative(value: object, path: tuple[str | int, ...]) -> str:
        if isinstance(value, str):
            return value
        if isinstance(value, list):
            return "".join(representative(item, (*path, index)) for index, item in enumerate(value))
        if opaque(value, path):
            assert isinstance(value, Mapping)
            return opaque_evidence.representative(value, path) if opaque_evidence else "BuildingBlock"
        if not isinstance(value, Mapping) or not _recognized_node(value):
            return ""
        if "condition" in value:
            primary = representative(value["then"], (*path, "then"))
            return primary or representative(value.get("otherwise", ""), (*path, "otherwise"))
        key = next(iter(value))
        values = value[key]
        assert isinstance(values, list)
        for index, candidate in enumerate(values):
            rendered = representative(candidate, (*path, key, index))
            if rendered:
                return f"[{rendered}]" if key == "tag" else rendered
        return ""

    def nullable(value: object, path: tuple[str | int, ...]) -> bool:
        if isinstance(value, str):
            return value == ""
        if isinstance(value, list):
            return all(nullable(item, (*path, index)) for index, item in enumerate(value))
        if opaque(value, path):
            return False
        if not isinstance(value, Mapping) or not _recognized_node(value):
            return False
        if "condition" in value:
            return nullable(value["then"], (*path, "then")) or nullable(value.get("otherwise", ""), (*path, "otherwise"))
        key = next(iter(value))
        values = value[key]
        assert isinstance(values, list)
        return any(nullable(item, (*path, key, index)) for index, item in enumerate(values))

    def unabstracted(value: object, path: tuple[str | int, ...]) -> str:
        if isinstance(value, str):
            return value
        if isinstance(value, list):
            return "".join(unabstracted(item, (*path, index)) for index, item in enumerate(value))
        if opaque(value, path):
            target = value.get("buildingBlock") if isinstance(value, Mapping) else None
            return f"{{BuildingBlock:{target}}}"
        if not isinstance(value, Mapping) or not _recognized_node(value):
            return ""
        if "condition" in value:
            then = unabstracted(value["then"], (*path, "then")) or "∅"
            otherwise = unabstracted(value.get("otherwise", ""), (*path, "otherwise")) or "∅"
            return f"{{{then}|{otherwise}}}"
        key = next(iter(value))
        alternatives = value[key]
        assert isinstance(alternatives, list)
        rendered = "|".join(unabstracted(item, (*path, key, index)) or "∅" for index, item in enumerate(alternatives))
        return f"[{rendered}]" if key == "tag" else f"{{{rendered}}}"

    def make_spec(
        node: list[Any],
        path: tuple[str | int, ...],
        descendants: list[TemplateSpec],
        *,
        review_only: bool = False,
    ) -> TemplateSpec:
        slots: list[SlotSpec] = []
        original: list[str] = []
        has_opaque_slot = False
        child_by_path = {spec.source_pointer: spec for spec in descendants}
        child_layout_ids: list[str] = []
        for index, value in enumerate(node):
            if isinstance(value, str):
                original.append(value)
                continue
            value_path = (*path, index)
            if not isinstance(value, Mapping) or not recognized(value, value_path):
                continue
            number = len(slots) + 1
            value_representative = representative(value, value_path)
            if opaque(value, value_path):
                has_opaque_slot = True
                name = _slot_name(value_representative)
                if name == "Value":
                    target = value.get("buildingBlock")
                    name = _slot_name(str(target)) if target else "BuildingBlock"
            else:
                name = _contextual_slot_name(node, index, value)
            token = f"⟦{name}:{number:02d}⟧"
            slot_path = value_path
            source_pointer = _pointer_text(slot_path)
            slots.append(
                SlotSpec(
                    number=number,
                    name=name,
                    source_pointer=source_pointer,
                    runtime_path=source_pointer,
                    behavior=f"buildingBlock: {value.get('buildingBlock')}" if opaque(value, value_path) else _behavior(value),
                    nullable=nullable(value, value_path),
                    representative=value_representative,
                    source_expression=unabstracted(value, value_path),
                )
            )
            original.append(token)
            for nested_path in _nested_list_paths(value, slot_path):
                child = child_by_path.get(_pointer_text(nested_path))
                if child is not None:
                    child_layout_ids.append(child.layout_id)

        pointer = _pointer_text(path)
        structure = canonical_structure_fingerprint(node)
        fingerprint_input = f"adapter-v{adapter_version}:{structure}".encode("utf-8")
        source_slot_indices = tuple(
            index
            for index, value in enumerate(node)
            if recognized(value, (*path, index))
        )
        selector_only = singleton_selector(node)
        dynamic_only = (
            (len(source_slot_indices) >= 2 or selector_only)
            and all(_recognized_node(node[index]) for index in source_slot_indices)
            and not any(isinstance(item, str) and item != "" for item in node)
        )
        fixed_shape_eligible = (
            not has_opaque_slot
            and not selector_only
            and _fixed_shape_eligible(node, source_slot_indices)
        )
        source_only_fields = (
            {
                "evidence_scope": "source-only",
                "runtime_probe_evidence_bound": False,
                "runtime_publication_claim": False,
                "source_only": True,
                "publication": "review-only",
            }
            if review_only or has_opaque_slot or dynamic_only
            else {}
        )
        return TemplateSpec(
            relative_path=relative_path,
            key=_key_for(key_prefix, path),
            source_pointer=pointer,
            layout_id=_layout_for(layout_prefix, path),
            canonical_original="".join(original),
            source_fingerprint=hashlib.sha256(fingerprint_input).hexdigest(),
            slots=tuple(slots),
            child_layout_ids=tuple(child_layout_ids),
            source_child_count=len(node),
            source_slot_indices=source_slot_indices,
            fixed_shape_eligible=fixed_shape_eligible,
            execution_mode=(
                "nested-review-only"
                if review_only
                else "source-only-opaque"
                if has_opaque_slot
                else "dynamic-only"
                if dynamic_only
                else "fixed-shape-eligible"
                if fixed_shape_eligible
                else "late-binding"
            ),
            full_source_sentence=unabstracted(node, path),
            parent_layout_id=None,
            parent_slot_number=None,
            parent_slot_name=None,
            **source_only_fields,
        )

    def walk(value: object, path: tuple[str | int, ...]) -> list[TemplateSpec]:
        if isinstance(value, list):
            # A list with literals or AST objects is one render boundary.  If it
            # contains an unsupported node, it cannot itself become a template
            # or expose descendants through that node.  A sibling pure render
            # wrapper remains an independent, bounded render interval though:
            # discover its own nested lists without crossing the barrier.
            if not pure(value, path) and any(
                isinstance(item, str)
                or recognized(item, (*path, index))
                or (
                    isinstance(item, Mapping)
                    and _expression_condition_boundary(item)
                    and path
                    and path[0] == "buildingBlocks"
                )
                for index, item in enumerate(value)
            ):
                descendants: list[TemplateSpec] = []
                for index, item in enumerate(value):
                    item_path = (*path, index)
                    if isinstance(item, list) and pure(item, item_path):
                        descendants.extend(walk(item, (*path, index)))
                    elif recognized(item, item_path) and pure(item, item_path):
                        descendants.extend(walk(item, item_path))
                    elif isinstance(item, Mapping) and _expression_condition_boundary(item):
                        descendants.extend(expression_condition_branches(item, item_path))
                return descendants
            descendants: list[TemplateSpec] = []
            for index, item in enumerate(value):
                if isinstance(item, (list, Mapping)):
                    descendants.extend(walk(item, (*path, index)))
            if template_concat(value, path):
                return [make_spec(value, path, descendants), *descendants]
            return descendants
        if isinstance(value, Mapping):
            # A BuildingBlock invocation is opaque to generic discovery.  Its
            # ``params`` object contains evaluation data (and may itself hold
            # render-looking arrays), but those arrays are not independent
            # render windows.  Stop at the invocation even when explicit
            # source-only evidence marked this exact object as an opaque slot;
            # the evidence authorizes the invocation itself only, never a walk
            # through its parameters.
            if "buildingBlock" in value:
                return []
            if _expression_condition_boundary(value):
                return expression_condition_branches(value, path)
            if _condition_boundary(value) and not _recognized_node(value):
                # Expression predicates are executable data, not ordinary
                # render children.  Only the exact, read-only BuildingBlock
                # case above may expose its pure branch windows; malformed or
                # unsafe variants remain barriers.  Recognized string
                # conditions continue through the ordinary render-node path.
                return []
            if _is_control_node(value, path):
                return []
            if _recognized_node(value):
                if not pure(value, path):
                    return []
                result: list[TemplateSpec] = []
                for nested_path in _nested_list_paths(value, path):
                    key = nested_path[-1]
                    if isinstance(key, str):
                        child = value[key]
                    else:
                        child = value[next(iter(value))][key]
                    if child is not None:
                        result.extend(walk(child, nested_path))
                return result
            result = []
            for key, child in value.items():
                if isinstance(child, (list, Mapping)):
                    result.extend(walk(child, (*path, key)))
            return result
        return []

    ordinary_discovered = tuple(walk(source_document, ()))

    def nested_render(value: object) -> bool:
        """Return whether ``value`` is one supported render node."""
        return (
            isinstance(value, Mapping)
            and len(value) == 1
            and next(iter(value)) in _RENDER_NODES
            and isinstance(next(iter(value.values())), list)
        )

    def nested_pure(value: object) -> bool:
        """Prove a candidate contains only literal text and render nodes.

        Body condition objects intentionally do not satisfy this predicate:
        they are traversal controls, not direct slots in a sentence window.
        """
        if isinstance(value, str):
            return True
        if isinstance(value, list):
            return all(nested_pure(item) for item in value)
        if not nested_render(value):
            return False
        assert isinstance(value, Mapping)
        alternatives = next(iter(value.values()))
        assert isinstance(alternatives, list)
        return all(nested_pure(item) for item in alternatives)

    def nested_concat(value: object, path: tuple[str | int, ...]) -> bool:
        if not path or path[0] not in {"stitches", "buildingBlocks"}:
            return False
        # A BuildingBlock definition can contain pure render arrays inside a
        # cycle/sequence alternative.  Those alternatives are evaluated by
        # the definition itself and do not form an independently addressable
        # sentence window.  Condition branches remain legal nested windows,
        # which keeps the definition and stitch routes on the same boundary.
        if path[0] == "buildingBlocks" and any(
            part in {"cycle", "sequence"} for part in path
        ):
            return False
        if not isinstance(value, list) or not nested_pure(value):
            return False
        return sum(nested_render(item) for item in value) >= 2

    def nested_walk(value: object, path: tuple[str | int, ...]) -> list[TemplateSpec]:
        if isinstance(value, list):
            descendants: list[TemplateSpec] = []
            for index, item in enumerate(value):
                if isinstance(item, (list, Mapping)):
                    descendants.extend(nested_walk(item, (*path, index)))
            if nested_concat(value, path):
                return [make_spec(value, path, descendants, review_only=True), *descendants]
            return descendants
        if not isinstance(value, Mapping) or not value:
            return []
        # These are execution payloads, not independently rendered sentence
        # windows.  In particular, never inspect a BuildingBlock's params.
        if "buildingBlock" in value:
            return []
        if _condition_boundary(value):
            result: list[TemplateSpec] = []
            for branch in ("then", "otherwise"):
                if isinstance(value.get(branch), (list, Mapping)):
                    result.extend(nested_walk(value[branch], (*path, branch)))
            return result
        if _is_control_node(value, path) or (
            set(value) & _SIDE_EFFECT_NODES
            and (not path or path[-1] not in {"stitches", "buildingBlocks"})
        ):
            return []
        if nested_render(value):
            key = next(iter(value))
            alternatives = value[key]
            assert isinstance(alternatives, list)
            # An impure sequence is a render-boundary barrier.  Other render
            # alternatives can still contain independent exact windows; each
            # child is visited with its own controls checked above.
            if key == "sequence" and not nested_pure(value):
                return []
            result: list[TemplateSpec] = []
            for index, item in enumerate(alternatives):
                if isinstance(item, (list, Mapping)):
                    result.extend(nested_walk(item, (*path, key, index)))
            return result
        result = []
        for key, child in value.items():
            if isinstance(child, (list, Mapping)):
                result.extend(nested_walk(child, (*path, key)))
        return result

    if nested_review_only:
        ordinary_pointers = {spec.source_pointer for spec in ordinary_discovered}
        discovered = tuple(
            spec
            for spec in nested_walk(source_document, ())
            if spec.source_pointer not in ordinary_pointers
        )
    else:
        discovered = ordinary_discovered
    # Build the template tree from every discovered layout, rather than from
    # only the immediately nested lists that happened to become templates.
    # A pure condition/list wrapper may not be a useful template itself while
    # still placing a deeper template inside a direct slot of an ancestor.
    # In that case the ancestor is the child's nearest template parent.
    parent_links = _nearest_parent_links(tuple(discovered))
    by_layout = {spec.layout_id: spec for spec in discovered}

    children_by_parent: dict[str, list[TemplateSpec]] = {}
    for child_layout_id, (parent, _) in parent_links.items():
        children_by_parent.setdefault(parent.layout_id, []).append(by_layout[child_layout_id])

    finalized: list[TemplateSpec] = []
    for spec in discovered:
        root = spec
        while root.layout_id in parent_links:
            root = parent_links[root.layout_id][0]
        link = parent_links.get(spec.layout_id)
        direct_children = sorted(
            children_by_parent.get(spec.layout_id, ()),
            key=lambda child: _pointer_ast_order_key(child.source_pointer),
        )
        finalized.append(
            replace(
                spec,
                child_layout_ids=tuple(child.layout_id for child in direct_children),
                full_source_sentence=root.full_source_sentence,
                parent_layout_id=None if link is None else link[0].layout_id,
                parent_slot_number=None if link is None else link[1].number,
                parent_slot_name=None if link is None else link[1].name,
            )
        )
    return tuple(finalized)


def render_template_row(spec: TemplateSpec) -> TranslationRow:
    """Build the draft ParaTranz row and deterministic translator context."""
    token_to_slot = {f"⟦{slot.name}:{slot.number:02d}⟧": slot for slot in spec.slots}

    def example(nullable: bool) -> str:
        return _TOKEN.sub(
            lambda match: ""
            if nullable and token_to_slot[match.group(0)].nullable
            else token_to_slot[match.group(0)].representative,
            spec.canonical_original,
        )

    lines = [f"例句：{example(False)}"]
    if any(slot.nullable for slot in spec.slots):
        lines.append(f"空值例句：{example(True)}")
    lines.append(f"完整句子：{spec.full_source_sentence}")
    lines.append("包含叶子：")
    for slot in spec.slots:
        lines.append(
            f"⟦{slot.name}:{slot.number:02d}⟧ = "
            f"{slot.source_expression or slot.representative or '∅'}"
        )
    return TranslationRow(
        relative_path=spec.relative_path,
        key=spec.key,
        original=spec.canonical_original,
        translation="",
        stage=0,
        context="\n".join(lines),
    )


__all__ = (
    "SlotSpec",
    "TemplateSpec",
    "canonical_structure_fingerprint",
    "discover_templates",
    "render_template_row",
    "template_spec_allows_publication",
)


_GENERIC_NAMES = frozenset({"Condition", "ILl", "Or", "ReadableLeaf", "Value"})


def condition_token_name(
    then_text: object,
    otherwise_text: object = "",
    source_expression: str | None = None,
) -> str:
    """Name a condition from its first semantically readable visible branch.

    The authoritative ``then`` branch retains priority, but punctuation-only
    or reserved generic names defer to a readable ``otherwise`` branch.
    ``source_expression`` remains accepted for callers that pass it as
    evidence, but is intentionally excluded from translator-facing names.
    """
    del source_expression
    representatives = (_representative(then_text), _representative(otherwise_text))
    for representative in representatives:
        name = body_visible_slot_name(representative)
        if name not in _GENERIC_NAMES:
            return name
    for representative in representatives:
        name = body_visible_slot_name(representative)
        if _WORD.search(re.sub(r"<[^>]*>", " ", representative)):
            return f"{name}Text"
    return contextual_visible_token_name(
        then_text,
        following_visible=otherwise_text,
        punctuation_fallback=True,
    )


def disambiguate_condition_token_names(
    branches: Sequence[tuple[object, object]],
) -> tuple[str, ...]:
    """Add minimal tail context when four-word truncation hides a distinction.

    Repeated pronouns, titles, and otherwise identical primary branches retain
    their shared readable name; the slot number remains their discriminator.
    """
    names = [condition_token_name(then, otherwise) for then, otherwise in branches]
    grouped: dict[str, list[int]] = {}
    for index, name in enumerate(names):
        grouped.setdefault(name, []).append(index)

    primary_words = [
        tuple(
            word.replace("'", "").replace("’", "")
            for word in _VISIBLE_WORD.findall(
                re.sub(r"<[^>]*>", " ", _representative(then))
            )
        )
        for then, _ in branches
    ]
    for name, indices in grouped.items():
        if len(indices) < 2:
            continue
        words = [primary_words[index] for index in indices]
        if any(len(item) <= 4 for item in words):
            continue
        if len({tuple(word.casefold() for word in item) for item in words}) < 2:
            continue
        for width in range(1, max(len(item) for item in words) + 1):
            suffixes = [item[-width:] for item in words]
            folded = {tuple(word.casefold() for word in suffix) for suffix in suffixes}
            if len(folded) != len(indices):
                continue
            for index, suffix in zip(indices, suffixes):
                tail = "".join(word[:1].upper() + word[1:] for word in suffix)
                names[index] = f"{name}{tail}"
            break
    return tuple(names)


def contextual_visible_token_name(
    value: object,
    *,
    preceding_visible: object = "",
    following_visible: object = "",
    punctuation_fallback: bool = False,
) -> str:
    """Name a visible leaf, using adjacent prose for punctuation-only leaves.

    Punctuation is meaningful in a body template but cannot name itself.  The
    immediately preceding visible leaf supplies the semantic phrase, while a
    punctuation-specific suffix keeps the token distinct from that leaf.
    """
    representative = _representative(value)
    name = body_visible_slot_name(representative)
    if name not in _GENERIC_NAMES:
        return name
    if _WORD.search(representative):
        return name

    punctuation = "".join(ch for ch in representative if not ch.isspace())
    suffix = (
        "Period"
        if punctuation == "."
        else "Question"
        if punctuation and set(punctuation) <= {"?", "？"}
        else "Exclamation"
        if punctuation and set(punctuation) <= {"!", "！"}
        else "Punctuation"
    )
    for adjacent in (preceding_visible, following_visible):
        context_words = _WORD.findall(re.sub(r"<[^>]*>", " ", _representative(adjacent)))
        if context_words:
            semantic_words = context_words[-3:]
            return "".join(word[:1].upper() + word[1:] for word in (*semantic_words, suffix))
    return suffix if punctuation_fallback else name
