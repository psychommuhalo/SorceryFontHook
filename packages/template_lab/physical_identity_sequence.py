"""Deterministic physical identity ordering for a closed ownership graph.

This module deliberately owns one small transformation only.  Callers provide
the already validated occurrence identities, their complete parent-to-child
edge declarations, and a source ordinal for every occurrence.  The result is
the one physical identity tuple that can be written by a downstream consumer.

No source discovery, parent inference, legacy fallback, or text comparison is
performed here.  Ambiguous or incomplete input raises before any partial
sequence is returned.
"""

from __future__ import annotations

from collections.abc import Hashable, Iterable, Mapping, Sequence
from graphlib import CycleError, TopologicalSorter
from typing import TypeVar

from .body_boundary_templates import BodyWindowIdentity
from packages.packager.core import ImportValidationError


Identity = TypeVar("Identity", bound=Hashable)
Ordinal = tuple[int, ...]


class PhysicalIdentitySequenceError(ImportValidationError):
    """Raised when a closed identity graph cannot produce one safe sequence."""


def _materialize_identities(records: Iterable[Identity]) -> tuple[Hashable, ...]:
    """Materialize and validate the exact identity set from ``records``."""

    try:
        values = tuple(records)
    except TypeError as exc:
        raise PhysicalIdentitySequenceError("records must be iterable") from exc

    seen: set[Hashable] = set()
    result: list[Hashable] = []
    for identity in values:
        try:
            if identity in seen:
                raise PhysicalIdentitySequenceError(
                    f"duplicate-record: {identity!r}"
                )
            seen.add(identity)
        except TypeError as exc:
            raise PhysicalIdentitySequenceError(
                f"unhashable-identity: {identity!r}"
            ) from exc
        result.append(identity)
    return tuple(result)


def _identity_tie_key(identity: Hashable) -> tuple[object, ...]:
    """Return a deterministic identity tuple without comparing identities."""

    if isinstance(identity, BodyWindowIdentity):
        return (
            0,
            identity.document_id,
            identity.source_pointer,
            identity.window,
            identity.execution_path,
        )

    identity_type = type(identity)
    return (
        1,
        f"{identity_type.__module__}.{identity_type.__qualname__}",
        repr(identity),
    )


def _validate_ordinals(
    identities: tuple[Hashable, ...], ordinals: Mapping[Hashable, Sequence[int]]
) -> dict[Hashable, Ordinal]:
    if not isinstance(ordinals, Mapping):
        raise PhysicalIdentitySequenceError("unknown-anchor: ordinals must be a mapping")

    identity_set = set(identities)
    for identity in ordinals:
        if identity not in identity_set:
            raise PhysicalIdentitySequenceError(
                f"unknown-anchor: {identity!r} is not a record"
            )

    normalized: dict[Hashable, Ordinal] = {}
    for identity in identities:
        if identity not in ordinals or ordinals[identity] is None:
            raise PhysicalIdentitySequenceError(
                f"unknown-anchor: {identity!r} has no source ordinal"
            )
        value = ordinals[identity]
        if isinstance(value, (str, bytes, Mapping)):
            raise PhysicalIdentitySequenceError(
                f"invalid-ordinal: {identity!r} must be an integer sequence"
            )
        try:
            ordinal = tuple(value)
        except TypeError as exc:
            raise PhysicalIdentitySequenceError(
                f"invalid-ordinal: {identity!r} must be an integer sequence"
            ) from exc
        if any(
            isinstance(part, bool)
            or not isinstance(part, int)
            or part < 0
            for part in ordinal
        ):
            raise PhysicalIdentitySequenceError(
                f"invalid-ordinal: {identity!r} must contain non-negative integers"
            )
        normalized[identity] = ordinal
    return normalized


def _validate_edges(
    identities: tuple[Hashable, ...], edges: Mapping[Hashable, Iterable[Hashable]]
) -> tuple[
    dict[Hashable, tuple[Hashable, ...]],
    dict[Hashable, tuple[Hashable, ...]],
]:
    if not isinstance(edges, Mapping):
        raise PhysicalIdentitySequenceError("missing-edge: edges must be a mapping")

    identity_set = set(identities)
    for parent in edges:
        if parent not in identity_set:
            raise PhysicalIdentitySequenceError(
                f"unknown-edge: {parent!r} is not a record"
            )

    children: dict[Hashable, tuple[Hashable, ...]] = {}
    parents: dict[Hashable, list[Hashable]] = {
        identity: [] for identity in identities
    }
    for parent in identities:
        if parent not in edges:
            raise PhysicalIdentitySequenceError(
                f"missing-edge: {parent!r} has no edge declaration"
            )
        raw_children = edges[parent]
        if isinstance(raw_children, (str, bytes, Mapping)):
            raise PhysicalIdentitySequenceError(
                f"invalid-edge: {parent!r} children must be an iterable of identities"
            )
        try:
            child_tuple = tuple(raw_children)
        except TypeError as exc:
            raise PhysicalIdentitySequenceError(
                f"invalid-edge: {parent!r} children must be an iterable of identities"
            ) from exc

        local_seen: set[Hashable] = set()
        for child in child_tuple:
            try:
                if child in local_seen:
                    raise PhysicalIdentitySequenceError(
                        f"duplicate-edge: {parent!r} -> {child!r}"
                    )
                local_seen.add(child)
            except TypeError as exc:
                raise PhysicalIdentitySequenceError(
                    f"unhashable-identity: {child!r}"
                ) from exc
            if child not in identity_set:
                raise PhysicalIdentitySequenceError(
                    f"unknown-edge: {parent!r} -> {child!r}"
                )
            parents[child].append(parent)
        children[parent] = child_tuple

    normalized_parents = {
        identity: tuple(parent_list)
        for identity, parent_list in parents.items()
    }
    for child, owner_parents in normalized_parents.items():
        if len(owner_parents) > 1 and children[child]:
            raise PhysicalIdentitySequenceError(
                f"shared-non-leaf: {child!r} has multiple parents and children"
            )
    return children, normalized_parents


def _validate_acyclic(
    identities: tuple[Hashable, ...], children: Mapping[Hashable, Sequence[Hashable]]
) -> None:
    try:
        TopologicalSorter({identity: children[identity] for identity in identities}).prepare()
    except CycleError as exc:
        raise PhysicalIdentitySequenceError(f"cycle: {exc.args[1][0]!r}") from exc


def _connected_components(
    identities: tuple[Hashable, ...],
    children: Mapping[Hashable, Sequence[Hashable]],
    parents: Mapping[Hashable, Sequence[Hashable]],
) -> tuple[tuple[Hashable, ...], ...]:
    """Return undirected ownership components."""

    remaining = set(identities)
    components: list[tuple[Hashable, ...]] = []
    for seed in identities:
        if seed not in remaining:
            continue
        pending = [seed]
        component: set[Hashable] = set()
        while pending:
            identity = pending.pop()
            if identity in component:
                continue
            component.add(identity)
            remaining.discard(identity)
            pending.extend(children[identity])
            pending.extend(parents[identity])
        components.append(tuple(component))
    return tuple(components)


def project_physical_identity_sequence(
    records: Iterable[Identity],
    edges: Mapping[Identity, Iterable[Identity]],
    ordinals: Mapping[Identity, Sequence[int]],
) -> tuple[Identity, ...]:
    """Project a closed ownership graph to its unique physical identity tuple.

    ``records`` identifies the complete exact-identity set.  ``edges`` must
    contain one declaration for every record, including leaves with ``()``;
    edge targets must also be records.  ``ordinals`` must contain one finite
    integer tuple for every record.  The graph is required to be acyclic, and
    only a leaf may have multiple parents (a shared leaf alias).

    Each connected component is emitted as one ownership block.  Root blocks
    are ordered by their source ordinal.  Within a root, the traversal is
    parent, child, that child's complete subtree, then the next sibling.  A
    shared leaf is deferred until every root in its component has been
    emitted, then emitted once in ordinal order.
    """

    return tuple(
        identity
        for component in project_physical_identity_components(records, edges, ordinals)
        for identity in component
    )


def project_physical_identity_components(
    records: Iterable[Identity],
    edges: Mapping[Identity, Iterable[Identity]],
    ordinals: Mapping[Identity, Sequence[int]],
    *,
    precedence: Mapping[Identity, Sequence[Identity]] | None = None,
) -> tuple[tuple[Identity, ...], ...]:
    """Project ownership blocks with any additional row precedence constraints."""
    identities = _materialize_identities(records)
    if not identities:
        if edges or ordinals or precedence:
            raise PhysicalIdentitySequenceError(
                "unknown-anchor: empty records cannot have edges or ordinals"
            )
        return ()

    normalized_ordinals = _validate_ordinals(identities, ordinals)
    children, parents = _validate_edges(identities, edges)
    shared_leaves = {identity for identity in identities if len(parents[identity]) > 1}
    if precedence:
        order_parents = {identity: list(owners) for identity, owners in parents.items()}
        for owner, members in precedence.items():
            if owner not in children:
                raise PhysicalIdentitySequenceError(f"unknown-edge: {owner!r} is not a record")
            extra = tuple(dict.fromkeys(member for member in members if member not in children[owner]))
            for member in extra:
                if member not in order_parents:
                    raise PhysicalIdentitySequenceError(f"unknown-edge: {owner!r} -> {member!r}")
                order_parents[member].append(owner)
            children[owner] += extra
        parents = {identity: tuple(owners) for identity, owners in order_parents.items()}
    _validate_acyclic(identities, children)

    def order_key(identity: Hashable) -> tuple[Ordinal, tuple[object, ...]]:
        return normalized_ordinals[identity], _identity_tie_key(identity)

    components = _connected_components(identities, children, parents)
    def component_order_key(
        component: tuple[Hashable, ...],
    ) -> tuple[Ordinal, tuple[object, ...]]:
        return order_key(
            min(
                (identity for identity in component if not parents[identity]),
                key=order_key,
            )
        )

    components_in_order: list[tuple[Hashable, ...]] = []
    emitted: set[Hashable] = set()
    for component in sorted(components, key=component_order_key):
        component_set = set(component)
        result: list[Hashable] = []
        roots = tuple(
            sorted(
                (identity for identity in component if not parents[identity]),
                key=order_key,
            )
        )
        deferred: set[Hashable] = set()
        pending = list(reversed(roots))
        while pending:
            identity = pending.pop()
            if identity in emitted or any(owner not in emitted for owner in parents[identity]):
                continue
            if identity in shared_leaves and not children[identity]:
                deferred.add(identity)
                continue
            emitted.add(identity)
            result.append(identity)
            pending.extend(sorted(children[identity], key=order_key, reverse=True))
        for identity in sorted(deferred, key=order_key):
            if identity in emitted:
                raise PhysicalIdentitySequenceError(
                    f"duplicate-emission: {identity!r}"
                )
            emitted.add(identity)
            result.append(identity)

        if emitted.intersection(component_set) != component_set:
            missing = sorted(component_set - emitted, key=order_key)
            raise PhysicalIdentitySequenceError(
                f"unreachable-record: {missing!r}"
            )
        components_in_order.append(tuple(result))

    if len(emitted) != len(identities) or emitted != set(identities):
        raise PhysicalIdentitySequenceError("sequence-closure: output is not exact")
    return tuple(components_in_order)  # type: ignore[return-value]


__all__ = (
    "PhysicalIdentitySequenceError",
    "project_physical_identity_components",
    "project_physical_identity_sequence",
)

def _source_presentation_members(
    members: Mapping[tuple[str, str, str], Sequence[tuple[str, str, str]]],
    pointers: Mapping[tuple[str, str, str], str],
    windows: Mapping[tuple[str, str, str], tuple[int, int]],
    *,
    identities: Sequence[tuple[str, str, str]] = (),
    source_ordinals: Mapping[tuple[str, str, str], tuple[int, ...] | None] | None = None,
    include_ordinal_descendants: bool = False,
) -> dict[tuple[str, str, str], tuple[tuple[str, str, str], ...]]:
    """Project presentation edges without changing semantic slot ownership."""
    roots_by_pointer = {}
    owners = {}
    for parent, children in members.items():
        pointer = pointers.get(parent)
        if isinstance(pointer, str) and parent in windows:
            roots_by_pointer.setdefault((parent[0], pointer), []).append(parent)
        for child in children:
            owners.setdefault(child, []).append(parent)
    # A current-source nested root need not be a semantic slot member: body
    # carriers can share only its leaves. It still belongs to the enclosing
    # presentation window and must not become a later independent subtree.
    for root in members:
        owners.setdefault(root, [])
    # An empty/sparse semantic slot list is not the physical row universe.
    # Exact current pointers prove presentation descendants even when an
    # ordinary leaf is not a translation slot; never infer them from English.
    for identity in identities:
        owners.setdefault(identity, [])
    roots_by_ordinal = {}
    if include_ordinal_descendants and source_ordinals is not None:
        for parent, window in windows.items():
            ordinal = source_ordinals.get(parent)
            if ordinal and ordinal[-1] == window[0]:
                roots_by_ordinal.setdefault((parent[0], ordinal[:-1]), []).append(parent)
    projected = {parent: [] for parent in members}
    for child, semantic_owners in owners.items():
        pointer = pointers.get(child)
        candidates = []
        if isinstance(pointer, str):
            parts = pointer.split("/")
            for depth in range(1, len(parts) + 1):
                prefix = "/".join(parts[:depth])
                for parent in roots_by_pointer.get((child[0], prefix), ()):
                    if parent == child:
                        continue
                    start, end = windows[parent]
                    if depth < len(parts):
                        bound = parts[depth].isdecimal() and start <= int(parts[depth]) < end
                    else:
                        child_window = windows.get(child)
                        bound = (child_window is not None and start <= child_window[0]
                                 and child_window[1] <= end and child_window != (start, end))
                    if bound:
                        candidates.append(((depth, -(end - start)), parent))
        # A definition is published once at its canonical first render call.
        # Its occurrence ordinal retains the caller's exact AST prefix before
        # the definition-local tier. A physical window enclosing that call is
        # therefore its presentation parent even though JSON pointers live in
        # different definitions. This is not semantic slot ownership and must
        # never be written back to template members/owners metadata.
        if (not candidates and source_ordinals is not None and isinstance(pointer, str)
                and pointer.startswith("/buildingBlocks/")):
            child_ordinal = source_ordinals.get(child)
            definition_path = pointer.split("/")[2:]
            child_definition = definition_path[0]
            local_depth = len(definition_path) - 1 + (child in windows)
            marker = len(child_ordinal) - local_depth - 1 if child_ordinal is not None else -1
            if marker > 0 and child_ordinal[marker] == 2:
                call_ordinal = child_ordinal[:marker]
                for parent in members:
                    pp, ordinal = pointers.get(parent), source_ordinals.get(parent)
                    window = windows.get(parent)
                    if (parent == child or parent[0] != child[0] or not isinstance(pp, str)
                            or ordinal is None or window is None
                            or (pp.startswith("/buildingBlocks/") and pp.split("/")[2] == child_definition)):
                        continue
                    base = ordinal[:-1]
                    if (ordinal[-1:] == (window[0],) and len(call_ordinal) > len(base)
                            and call_ordinal[:len(base)] == base
                            and window[0] <= call_ordinal[len(base)] < window[1]):
                        candidates.append(((len(base), -(window[1] - window[0])), parent))
        if not candidates and not semantic_owners and child not in windows and roots_by_ordinal:
            ordinal = source_ordinals.get(child) or ()
            for depth, index in enumerate(ordinal):
                for parent in roots_by_ordinal.get((child[0], ordinal[:depth]), ()):
                    start, end = windows[parent]
                    if start <= index < end:
                        candidates.append(((depth, -(end - start)), parent))
        if candidates:
            best = max(rank for rank, _parent in candidates)
            nearest = [parent for rank, parent in candidates if rank == best]
            # Equal windows cannot identify one presentation owner. Genuine
            # shared aliases keep all their semantic edges, never a text tie.
            if len(nearest) == 1:
                semantic_owners = nearest
        for parent in semantic_owners:
            projected[parent].append(child)
    return {parent: tuple(children) for parent, children in projected.items()}
