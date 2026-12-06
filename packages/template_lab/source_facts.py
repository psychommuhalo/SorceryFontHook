"""The single source-only observer for structured render facts.

``SourceFacts`` is deliberately a small boundary.  It observes the current
joined source document once and records pointers, windows, literals, dynamic
nodes, branch paths, and barriers.  It does not read translations or legacy
rows and it does not decide whether anything is publishable.

The downstream exporters have historically each implemented a slightly
different walk.  That made an expression condition look like a slot in one
view and like a branch in another view.  This module keeps the distinction at
the source boundary: ordinary strings belong to the containing window's fixed
skeleton, a compact condition is a direct slot, and an expression condition
is a wrapper whose predicate is a control barrier and whose safe branches are
separate windows.
"""

from __future__ import annotations

import json
from dataclasses import dataclass
from collections.abc import Mapping


from .body_boundary_templates import BodyWindowIdentity
from packages.packager.ast_schema import (
    RENDER_KEYS,
    is_condition_node as _is_condition,
    is_read_only_condition as _read_only_condition_predicate,
    is_render_node as _is_render_node,
)
from packages.packager.primitives import ImportValidationError, _sha_text, canonical_pointer as _pointer
from .source_facts_identity import (
    SourceOccurrenceIdentity,
    normalize_execution_path,
    normalize_source_pointer,
)
from .source_facts_types import SourceOccurrence, SourceWindowFact
from packages.packager.source_order import source_occurrence_ordinal, source_window_ordinal
from packages.packager.structured_templates import _is_control_node as _structured_is_control_node


_BRANCH_KEYS = ("then", "otherwise")


class SourceFactsConflict(ImportValidationError):
    """A source pointer/window was observed with incompatible facts.

    Source observation is the first authoritative boundary in the export
    chain.  Silently choosing one of two observations here would make every
    later ownership, ordering, and audit result unverifiable, so only a
    byte-for-byte equivalent repeat is idempotent.
    """


def _stable_unique(values: list[str], *, label: str) -> tuple[str, ...]:
    """Keep exact repeated pointers once without hiding alternate values."""

    result: list[str] = []
    seen: set[str] = set()
    for value in values:
        if not isinstance(value, str) or not value:
            raise SourceFactsConflict(f"{label} contains an invalid pointer: {value!r}")
        if value in seen:
            continue
        seen.add(value)
        result.append(value)
    return tuple(result)


def _canonical_json(value: object) -> str:
    # Object order determines source ordinals, so preserve it in the fingerprint.
    try:
        return json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
    except (TypeError, ValueError, RecursionError) as exc:
        raise SourceFactsConflict(f"source value is not valid JSON: {exc}") from exc


def source_document_fingerprint(document: object) -> str:
    return _sha_text(_canonical_json(document))


def _append_path(path: str, token: str | int) -> str:
    return f"{path}/{token}" if path else str(token)


def _child_execution_path(path: str, token: str | int) -> str:
    candidate = _append_path(path, token)
    # A generic source container is not an execution path segment.  Render
    # alternatives and condition branches are the only places that extend the
    # path.  The caller only supplies those stable segments.
    return normalize_execution_path(candidate)


def _safe_structured_call(label: str, callback, *args) -> object:
    """Convert hostile Mapping hooks in shared structured helpers."""

    try:
        return callback(*args)
    except SourceFactsConflict:
        raise
    except Exception as exc:
        raise SourceFactsConflict(f"source mapping inspection failed: {label}") from exc


def _is_control_node(value: object, path: tuple[str | int, ...]) -> bool:
    return bool(_safe_structured_call("control-node", _structured_is_control_node, value, path))


def _safe_list_length(value: list[object], *, context: str) -> int:
    """Read a list boundary length while converting hostile ``__len__`` hooks."""

    try:
        return len(value)
    except SourceFactsConflict:
        raise
    except Exception as exc:
        raise SourceFactsConflict(f"source list inspection failed: {context}") from exc


def _safe_list_items(value: list[object], *, context: str) -> tuple[object, ...]:
    """Materialize a list boundary while converting hostile iteration errors."""

    try:
        return tuple(item for item in value)
    except SourceFactsConflict:
        raise
    except Exception as exc:
        raise SourceFactsConflict(f"source list inspection failed: {context}") from exc


def _is_building_block(value: object) -> bool:
    if not isinstance(value, Mapping):
        return False
    try:
        return "buildingBlock" in value
    except SourceFactsConflict:
        raise
    except Exception as exc:
        raise SourceFactsConflict(
            "source mapping inspection failed: building-block"
        ) from exc


def _has_direct_dynamic(value: object) -> bool:
    if not isinstance(value, list):
        return False
    for item in _safe_list_items(value, context="direct-dynamic"):
        if isinstance(item, Mapping) and (
            _is_render_node(item) or _is_condition(item) or _is_building_block(item)
        ):
            return True
    return False


def _has_literal(value: object) -> bool:
    return isinstance(value, list) and any(
        isinstance(item, str) and item != ""
        for item in _safe_list_items(value, context="literal")
    )


def _is_nested_window_candidate(value: object) -> bool:
    """Apply the existing template boundary rule to render alternatives.

    A single dynamic alternative without fixed text is a leaf, not a child
    sentence.  A multi-slot or literal-plus-slot alternative is an addressable
    child window.  This mirrors the source-only shape rule without creating a
    second template parser.
    """

    if not isinstance(value, list) or not _has_direct_dynamic(value):
        return False
    dynamic_count = sum(
        isinstance(item, Mapping)
        and (_is_render_node(item) is not None or _is_condition(item) or _is_building_block(item))
        for item in _safe_list_items(value, context="nested-window")
    )
    return _has_literal(value) or dynamic_count >= 2


@dataclass(frozen=True, slots=True)
class SourceFact:
    """One exact source node fact, backed by the shared occurrence type."""

    occurrence: SourceOccurrence
    text: str | None = None
    barrier: bool = False
    barrier_reason: str | None = None
    window_pointer: str | None = None
    source_expression: str = ""

    @property
    def source_pointer(self) -> str:
        return self.occurrence.pointer

    @property
    def pointer(self) -> str:
        return self.source_pointer

    @property
    def kind(self) -> str:
        return self.occurrence.kind

    @property
    def execution_path(self) -> str:
        return self.occurrence.execution_path

    @property
    def source_ordinal(self) -> tuple[int, ...]:
        return self.occurrence.ordinal

    @property
    def ordinal(self) -> tuple[int, ...]:
        return self.source_ordinal

    @property
    def identity(self) -> SourceOccurrenceIdentity:
        return self.occurrence.identity

    @property
    def source_text(self) -> str | None:
        return self.text

    @property
    def literal_text(self) -> str | None:
        return self.text

    @property
    def window(self) -> str | None:
        return self.window_pointer

    @property
    def is_leaf(self) -> bool:
        return self.kind in {"direct-slot", "branch-leaf"} and not self.barrier


@dataclass(frozen=True, slots=True)
class SourceWindow:
    """A source list window and the direct facts observed in it."""

    fact: SourceWindowFact
    fixed_skeleton: tuple[str, ...]
    direct_dynamic_pointers: tuple[str, ...]
    child_window_pointers: tuple[str, ...]

    @property
    def source_pointer(self) -> str:
        return self.fact.pointer

    @property
    def pointer(self) -> str:
        return self.source_pointer

    @property
    def kind(self) -> str:
        return self.fact.kind

    @property
    def execution_path(self) -> str:
        return self.fact.execution_path

    @property
    def window(self) -> tuple[int, int]:
        return self.fact.window

    @property
    def source_ordinal(self) -> tuple[int, ...]:
        return self.fact.ordinal

    @property
    def ordinal(self) -> tuple[int, ...]:
        return self.source_ordinal

    @property
    def identity(self) -> SourceOccurrenceIdentity:
        return self.fact.identity

    @property
    def fixed_skeleton_text(self) -> str:
        return "".join(self.fixed_skeleton)

    @property
    def skeleton(self) -> tuple[str, ...]:
        return self.fixed_skeleton

    @property
    def child_pointers(self) -> tuple[str, ...]:
        return self.child_window_pointers


@dataclass(frozen=True, slots=True)
class SourceFacts:
    """Immutable result of the one-pass source observer."""

    document_id: str
    relative_path: str
    source_fingerprint: str
    _fact_values: tuple[SourceFact, ...]
    _window_values: tuple[SourceWindow, ...]

    @property
    def facts(self) -> tuple[SourceFact, ...]:
        return self._fact_values

    @property
    def windows(self) -> tuple[SourceWindow, ...]:
        return self._window_values

    @property
    def leaves(self) -> tuple[SourceFact, ...]:
        return tuple(item for item in self._fact_values if item.is_leaf)

    @property
    def leaf_pointers(self) -> tuple[str, ...]:
        return tuple(item.source_pointer for item in self.leaves)

    @property
    def leaf_texts(self) -> tuple[str, ...]:
        return tuple(
            item.text
            for item in self.leaves
            if isinstance(item.text, str) and item.text
        )

    @property
    def window_pointers(self) -> tuple[str, ...]:
        return tuple(item.source_pointer for item in self._window_values)

    def fact(self, source_pointer: str) -> SourceFact:
        pointer = normalize_source_pointer(source_pointer)
        for item in self._fact_values:
            if item.source_pointer == pointer:
                return item
        raise KeyError(pointer)

    def window(self, source_pointer: str) -> SourceWindow | None:
        pointer = normalize_source_pointer(source_pointer)
        for item in self._window_values:
            if item.source_pointer == pointer:
                return item
        return None

    def window_fact(self, source_pointer: str) -> SourceWindow | None:
        return self.window(source_pointer)

    def child_window_pointers(self, source_pointer: str) -> tuple[str, ...]:
        window = self.window(source_pointer)
        return () if window is None else window.child_window_pointers

    def direct_dynamic_pointers(self, source_pointer: str) -> tuple[str, ...]:
        window = self.window(source_pointer)
        return () if window is None else window.direct_dynamic_pointers

    def fixed_skeleton(self, source_pointer: str) -> tuple[str, ...]:
        window = self.window(source_pointer)
        return () if window is None else window.fixed_skeleton


class _WindowBuilder:
    __slots__ = (
        "pointer",
        "kind",
        "execution_path",
        "window",
        "ordinal",
        "payload_signature",
        "fixed_skeleton",
        "direct_dynamic_pointers",
        "children",
    )

    def __init__(
        self,
        pointer: str,
        kind: str,
        execution_path: str,
        window: tuple[int, int],
        ordinal: tuple[int, ...],
        payload_signature: str,
    ) -> None:
        self.pointer = pointer
        self.kind = kind
        self.execution_path = execution_path
        self.window = window
        self.ordinal = ordinal
        self.payload_signature = payload_signature
        self.fixed_skeleton: list[str] = []
        self.direct_dynamic_pointers: list[str] = []
        self.children: list[str] = []


def _fact_identity(
    document_id: str,
    pointer: str,
    window_pointer: str,
    window: tuple[int, int],
    execution_path: str,
) -> SourceOccurrenceIdentity:
    return BodyWindowIdentity(document_id, pointer, window, execution_path)


def _make_fact(
    *,
    document_id: str,
    document: object,
    pointer: str,
    kind: str,
    execution_path: str,
    window_pointer: str,
    window: tuple[int, int],
    text: str | None = None,
    barrier: bool = False,
    barrier_reason: str | None = None,
    source_expression: str = "",
) -> SourceFact:
    identity = _fact_identity(
        document_id, pointer, window_pointer, window, execution_path
    )
    occurrence = SourceOccurrence(
        pointer,
        kind,
        execution_path,
        source_occurrence_ordinal(document, pointer),
        identity,
    )
    return SourceFact(
        occurrence,
        text,
        barrier,
        barrier_reason,
        window_pointer,
        source_expression,
    )


def _make_window(
    document_id: str,
    document: object,
    builder: _WindowBuilder,
) -> SourceWindow:
    identity = BodyWindowIdentity(
        document_id,
        builder.pointer,
        builder.window,
        builder.execution_path,
    )
    fact = SourceWindowFact(
        builder.pointer,
        builder.kind,
        builder.execution_path,
        builder.window,
        builder.ordinal,
        identity,
    )
    return SourceWindow(
        fact,
        tuple(builder.fixed_skeleton),
        _stable_unique(builder.direct_dynamic_pointers, label="direct dynamic pointers"),
        _stable_unique(builder.children, label="child windows"),
    )


def analyze_source_facts(
    source_document: object,
    *,
    document_id: str,
    relative_path: str,
) -> SourceFacts:
    """Observe one current source document exactly once.

    The walk is source-only.  Lists under condition branches become child
    windows, while lists that merely hold alternatives for a direct render
    node are inspected only for nested addressable windows.  Control nodes and
    BuildingBlock parameters are recorded as barriers and never searched for
    translation leaves.
    """

    if not isinstance(document_id, str) or not document_id:
        raise ValueError("document_id must be a non-empty string")
    if not isinstance(relative_path, str) or not relative_path:
        raise ValueError("relative_path must be a non-empty string")
    if not isinstance(source_document, (Mapping, list)):
        raise TypeError("source_document must be a JSON mapping or list")
    fingerprint = source_document_fingerprint(source_document)

    blocks = (
        _safe_structured_call(
            "building-blocks",
            source_document.get,
            "buildingBlocks",
            {},
        )
        if isinstance(source_document, Mapping)
        else {}
    )
    if not isinstance(blocks, Mapping):
        blocks = {}

    facts: list[SourceFact] = []
    facts_by_pointer: dict[str, SourceFact] = {}
    builders: dict[str, _WindowBuilder] = {}
    builder_order: list[str] = []

    def add_fact(item: SourceFact) -> None:
        existing = facts_by_pointer.get(item.source_pointer)
        if existing is not None:
            if existing != item:
                raise SourceFactsConflict(
                    "fact conflict at "
                    f"{item.source_pointer}: existing="
                    f"{existing.kind}/{existing.execution_path}/"
                    f"{existing.identity.canonical_record!r}, incoming="
                    f"{item.kind}/{item.execution_path}/"
                    f"{item.identity.canonical_record!r}"
                )
            return
        facts_by_pointer[item.source_pointer] = item
        facts.append(item)

    def register_window(
        value: list[object],
        path: tuple[str | int, ...],
        execution_path: str,
        *,
        parent: _WindowBuilder | None,
        kind: str,
    ) -> tuple[_WindowBuilder, bool]:
        pointer = _pointer(path)
        payload_signature = _canonical_json(value)
        value_length = _safe_list_length(value, context=f"window {pointer}")
        existing = builders.get(pointer)
        if existing is not None:
            expected_identity = BodyWindowIdentity(
                document_id,
                pointer,
                existing.window,
                existing.execution_path,
            )
            actual_identity = BodyWindowIdentity(
                document_id,
                pointer,
                (0, value_length),
                execution_path,
            )
            conflicts: list[str] = []
            if existing.kind != kind:
                conflicts.append("kind")
            if existing.execution_path != execution_path:
                conflicts.append("execution_path")
            if existing.window != (0, value_length):
                conflicts.append("window")
            if existing.ordinal != source_window_ordinal(
                source_document, pointer, (0, value_length)
            ):
                conflicts.append("ordinal")
            if expected_identity != actual_identity:
                conflicts.append("identity")
            if existing.payload_signature != payload_signature:
                conflicts.append("source_payload")
            if conflicts:
                raise SourceFactsConflict(
                    "window conflict at "
                    f"{pointer}: {', '.join(conflicts)}"
                )
            return existing, False
        ordinal = source_window_ordinal(source_document, pointer, (0, value_length))
        builder = _WindowBuilder(
            pointer,
            kind,
            execution_path,
            (0, value_length),
            ordinal,
            payload_signature,
        )
        builders[pointer] = builder
        builder_order.append(pointer)
        if parent is not None and pointer not in parent.children:
            parent.children.append(pointer)
        return builder, True

    def add_literal(
        value: str,
        path: tuple[str | int, ...],
        execution_path: str,
        current: _WindowBuilder,
    ) -> None:
        pointer = _pointer(path)
        current.fixed_skeleton.append(value)
        add_fact(
            _make_fact(
                document_id=document_id,
                document=source_document,
                pointer=pointer,
                kind="literal",
                execution_path=execution_path,
                window_pointer=current.pointer,
                window=current.window,
                text=value,
            )
        )

    def add_barrier(
        value: object,
        path: tuple[str | int, ...],
        execution_path: str,
        current: _WindowBuilder | None,
        *,
        kind: str = "barrier",
        reason: str,
    ) -> None:
        if current is None:
            # A valid source list is normally registered before its children;
            # this fallback is only for a malformed document-root node.
            window_pointer = _pointer(path)
            window = (0, 1)
        else:
            window_pointer = current.pointer
            window = current.window
        pointer = _pointer(path)
        add_fact(
            _make_fact(
                document_id=document_id,
                document=source_document,
                pointer=pointer,
                kind=kind,
                execution_path=execution_path,
                window_pointer=window_pointer,
                window=window,
                barrier=True,
                barrier_reason=reason,
                source_expression=_canonical_json(value),
            )
        )

    def inspect_nested_payload(
        value: object,
        path: tuple[str | int, ...],
        execution_path: str,
        current: _WindowBuilder | None,
    ) -> None:
        """Inspect render alternatives without treating their strings as root literals."""

        if isinstance(value, list):
            for index, item in enumerate(
                _safe_list_items(value, context="nested-payload")
            ):
                child_path = (*path, index)
                child_execution_path = execution_path
                if path and path[-1] in RENDER_KEYS:
                    child_execution_path = _child_execution_path(
                        _child_execution_path(execution_path, path[-1]), index
                    )
                if isinstance(item, list):
                    if _is_nested_window_candidate(item):
                        visit(
                            item,
                            child_path,
                            child_execution_path,
                            current,
                            list_role="nested",
                        )
                    else:
                        inspect_nested_payload(item, child_path, child_execution_path, current)
                elif isinstance(item, Mapping):
                    inspect_nested_payload(item, child_path, child_execution_path, current)
                else:
                    inspect_nested_payload(item, child_path, child_execution_path, current)
            return
        if isinstance(value, str):
            return
        if not isinstance(value, Mapping):
            add_barrier(
                value,
                path,
                execution_path,
                current,
                kind="barrier",
                reason="unknown-scalar",
            )
            return
        if _is_building_block(value):
            # Nested opaque invocations are source facts too.  Recording the
            # invocation boundary preserves the exact point at which the
            # source observer stopped; walking its params would expose data
            # that is not a renderable occurrence.
            add_barrier(
                value,
                path,
                execution_path,
                current,
                kind="barrier",
                reason="building-block-invocation",
            )
            return
        if _is_control_node(value, path):
            add_barrier(
                value,
                path,
                execution_path,
                current,
                kind="control",
                reason="control-node",
            )
            return
        if _is_condition(value):
            # Conditions share one source boundary regardless of whether the
            # wrapper is direct in a window or nested in a render alternative.
            # Reuse ``process_mapping`` so expression predicates retain their
            # control barrier and unsafe predicates fail closed before any
            # branch payload can become a leaf.
            process_mapping(value, path, execution_path, current, direct=True)
            return
        if _is_render_node(value):
            key = next(iter(value))
            inspect_nested_payload(value[key], (*path, key), execution_path, current)
            return
        # An unsupported mapping is a source boundary even when it appears
        # inside a render alternative.  Keep the node itself as a barrier so
        # downstream layers can fail closed without silently losing evidence.
        add_barrier(
            value,
            path,
            execution_path,
            current,
            kind="barrier",
            reason="unknown-ast-node",
        )

    def process_mapping(
        value: Mapping[object, object],
        path: tuple[str | int, ...],
        execution_path: str,
        current: _WindowBuilder | None,
        *,
        direct: bool,
    ) -> None:
        pointer = _pointer(path)
        if _is_building_block(value):
            add_barrier(
                value,
                path,
                execution_path,
                current,
                kind="barrier",
                reason="building-block-invocation",
            )
            if "params" in value:
                add_barrier(
                    value["params"],
                    (*path, "params"),
                    execution_path,
                    current,
                    kind="barrier",
                    reason="building-block-params",
                )
            return

        if _is_condition(value):
            predicate = value.get("condition")
            if isinstance(predicate, str):
                if current is not None:
                    fact = _make_fact(
                        document_id=document_id,
                        document=source_document,
                        pointer=pointer,
                        kind="direct-slot" if execution_path == "root" else "branch-leaf",
                        execution_path=execution_path,
                        window_pointer=current.pointer,
                        window=current.window,
                        source_expression=_canonical_json(value),
                    )
                    add_fact(fact)
                    current.direct_dynamic_pointers.append(pointer)
                # Compact conditions are alternatives of one slot.  Only
                # nested multi-slot lists below a branch get a child window.
                for branch in _BRANCH_KEYS:
                    payload = value.get(branch)
                    if isinstance(payload, list):
                        branch_path = (*path, branch)
                        branch_execution = _child_execution_path(
                            execution_path, branch
                        )
                        if _is_nested_window_candidate(payload):
                            visit(
                                payload,
                                branch_path,
                                branch_execution,
                                current,
                                list_role="branch",
                            )
                        else:
                            inspect_nested_payload(
                                payload,
                                branch_path,
                                branch_execution,
                                current,
                            )
                return

            # Expression predicates are executable control data.  The wrapper
            # itself is observed but never enters direct_dynamic_pointers.
            if current is not None:
                add_fact(
                    _make_fact(
                        document_id=document_id,
                        document=source_document,
                        pointer=pointer,
                        kind="condition-wrapper",
                        execution_path=execution_path,
                        window_pointer=current.pointer,
                        window=current.window,
                        source_expression=_canonical_json(value),
                    )
                )
            add_barrier(
                predicate,
                (*path, "condition"),
                execution_path,
                current,
                kind="control",
                reason="expression-predicate",
            )
            if not _read_only_condition_predicate(predicate, blocks):
                if current is not None:
                    wrapper = next(
                        item for item in facts if item.source_pointer == pointer
                    )
                    if not wrapper.barrier:
                        replacement = SourceFact(
                            wrapper.occurrence,
                            wrapper.text,
                            True,
                            "unsafe-expression-predicate",
                            wrapper.window_pointer,
                            wrapper.source_expression,
                        )
                        facts[facts.index(wrapper)] = replacement
                        facts_by_pointer[pointer] = replacement
                return
            for branch in _BRANCH_KEYS:
                payload = value.get(branch)
                if isinstance(payload, list):
                    branch_path = (*path, branch)
                    branch_execution = _child_execution_path(execution_path, branch)
                    visit(
                        payload,
                        branch_path,
                        branch_execution,
                        current,
                        list_role="branch",
                    )
            return

        if _is_render_node(value):
            key = next(iter(value))
            if current is not None:
                kind = "branch-leaf" if execution_path != "root" else "direct-slot"
                add_fact(
                    _make_fact(
                        document_id=document_id,
                        document=source_document,
                        pointer=pointer,
                        kind=kind,
                        execution_path=execution_path,
                        window_pointer=current.pointer,
                        window=current.window,
                        source_expression=_canonical_json(value),
                    )
                )
                current.direct_dynamic_pointers.append(pointer)
            inspect_nested_payload(
                value[key],
                (*path, key),
                execution_path,
                current,
            )
            return

        if _is_control_node(value, path):
            add_barrier(
                value,
                path,
                execution_path,
                current,
                kind="control",
                reason="control-node",
            )
            return

        if direct:
            add_barrier(
                value,
                path,
                execution_path,
                current,
                kind="barrier",
                reason="unknown-ast-node",
            )
            return

        # Named source containers are the only mappings traversed as generic
        # containers.  ``params`` is never traversed because it is reachable
        # only through the BuildingBlock branch above.
        for key, child in value.items():
            if key == "params":
                continue
            child_path = (*path, str(key))
            visit(child, child_path, execution_path, current, list_role="generic")

    def visit(
        value: object,
        path: tuple[str | int, ...],
        execution_path: str,
        parent: _WindowBuilder | None,
        *,
        list_role: str,
    ) -> None:
        if isinstance(value, (Mapping, list)):
            identity = id(value)
            if identity in active_containers:
                raise SourceFactsConflict(
                    f"cyclic source value at {_pointer(path)}"
                )
            active_containers.add(identity)
            try:
                _visit(value, path, execution_path, parent, list_role=list_role)
            finally:
                active_containers.remove(identity)
            return
        _visit(value, path, execution_path, parent, list_role=list_role)

    active_containers: set[int] = set()

    def _visit(
        value: object,
        path: tuple[str | int, ...],
        execution_path: str,
        parent: _WindowBuilder | None,
        *,
        list_role: str,
    ) -> None:
        if isinstance(value, str):
            return
        if not isinstance(value, (Mapping, list)):
            add_barrier(
                value,
                path,
                execution_path,
                parent,
                kind="barrier",
                reason="unknown-scalar",
            )
            return
        if isinstance(value, list):
            pointer = _pointer(path)
            if list_role == "alternative-container":
                inspect_nested_payload(value, path, execution_path, parent)
                return
            if list_role == "nested" and not _is_nested_window_candidate(value):
                inspect_nested_payload(value, path, execution_path, parent)
                return
            # Generic JSON arrays are containers until their direct items
            # prove a render window.  Registering every data array would make
            # unrelated source payloads look like translator windows.
            if list_role == "generic" and not _has_direct_dynamic(value):
                for index, item in enumerate(
                    _safe_list_items(value, context="generic-source")
                ):
                    item_path = (*path, index)
                    if isinstance(item, Mapping):
                        # A mapping directly inside an AST list is a node,
                        # even when the list has no render slot of its own.
                        # This records control/unknown barriers without
                        # promoting the surrounding data array to a window.
                        process_mapping(
                            item, item_path, execution_path, parent, direct=True
                        )
                    else:
                        visit(
                            item,
                            item_path,
                            execution_path,
                            parent,
                            list_role="generic",
                        )
                return
            if _safe_list_length(value, context=f"window {_pointer(path)}") == 0:
                return
            kind = "branch-window" if list_role == "branch" else "render-window"
            current, created = register_window(
                value,
                path,
                execution_path,
                parent=parent,
                kind=kind,
            )
            if not created:
                return
            for index, item in enumerate(
                _safe_list_items(value, context="render-window")
            ):
                child_path = (*path, index)
                if isinstance(item, str):
                    add_literal(item, child_path, execution_path, current)
                elif isinstance(item, Mapping):
                    process_mapping(item, child_path, execution_path, current, direct=True)
                elif isinstance(item, list):
                    # A bare nested list is a source boundary only when it is
                    # itself a proven multi-slot window.
                    if _is_nested_window_candidate(item):
                        visit(item, child_path, execution_path, current, list_role="nested")
                    else:
                        inspect_nested_payload(item, child_path, execution_path, current)
                else:
                    inspect_nested_payload(item, child_path, execution_path, current)
            return
        if isinstance(value, Mapping):
            if _is_building_block(value) or _is_control_node(value, path):
                process_mapping(value, path, execution_path, parent, direct=False)
                return
            if _is_condition(value) or _is_render_node(value):
                process_mapping(value, path, execution_path, parent, direct=False)
                return
            for key, child in value.items():
                if key == "params":
                    continue
                visit(child, (*path, str(key)), execution_path, parent, list_role="generic")

    visit(source_document, (), "root", None, list_role="generic")

    # A source document can contain the same list only once.  Materialize
    # windows after the walk so child links and fixed skeletons are complete.
    windows = tuple(
        _make_window(document_id, source_document, builders[pointer])
        for pointer in builder_order
    )
    return SourceFacts(
        document_id,
        relative_path,
        fingerprint,
        tuple(facts),
        windows,
    )


__all__ = (
    "SourceFact",
    "SourceFactsConflict",
    "SourceFacts",
    "SourceWindow",
    "analyze_source_facts",
)
