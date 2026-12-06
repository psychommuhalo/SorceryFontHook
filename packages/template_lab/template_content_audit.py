"""Audit every physical row in a localization candidate before publication.

The audit is deliberately consumer-side: semantic template membership comes only
from ``reports/template-groups.json`` and fixed-literal retirement comes only from
producer records already marked ``absorbed``. Source-backed physical ordering
also includes every exact row in the current AST windows, even when semantic
membership is incomplete. It never infers identity from text or proximity.
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from collections.abc import Mapping, Sequence
import json
from pathlib import Path, PurePosixPath, PureWindowsPath
import re
from typing import Any

from packages.packager.core import TranslationRow, _document_for, _resolve_catalog, canonical_pointer, canonical_render_document_id, resolve_pointer
from packages.packager.primitives import exact_identity
from .review_context import translator_context
from .review_index_schema import ReviewIndexError, load_review_index
from packages.packager.structured_templates import discover_templates
from .context_sanitize import CONTEXT_MACHINE_HEADERS, CONTEXT_WARNING_FIELDS


SCHEMA = "sorcery-template-content-audit/v1"
TEMPLATE_GROUPS_SCHEMA = "sorcery-template-groups/v1"
MAX_EXAMPLES = 3
Identity = tuple[str, str, str]
_TEMPLATE_SUFFIXES = (
    ".__template__",
    ".__body_template__",
    ".__postpositive_template__",
)

CHECKS = (
    "absorbed-fixed-literal-residue",
    "audit-input",
    "context-machine-header",
    "duplicate-manifest-route",
    "duplicate-physical-exact-identity",
    "duplicate-physical-key",
    "duplicate-template-group-member",
    "duplicate-template-group-root",
    "exclusive-dfs-contiguity",
    "physical-context-type",
    "physical-row-raw-dynamic-braces",
    "physical-row-type",
    "physical-row-unbalanced-braces",
    "physical-row-route-mismatch",
    "review-index-member-closure",
    "review-index-owner-closure",
    "review-index-physical-closure",
    "review-index-required-identity",
    "shared-component-contiguity",
    "source-scope-dfs-order",
    "template-member-physical-closure",
    "template-member-route-closure",
    "template-br-boundary",
    "template-root-first",
    "template-root-physical-closure",
    "template-root-raw-dynamic-braces",
)

# Typed/source proof stays machine-only.  Translator-facing occurrence
# navigation is a separate role, not an exception for arbitrary header payloads.
_MACHINE_HEADER = re.compile(
    r"^\s*(?:" + "|".join(re.escape(label) for label in (
        *CONTEXT_MACHINE_HEADERS, "Parent template", "Parent slot", "Slots", "BuildingBlocks", "所属槽位",
    )) + r")\s*[:：]",
    re.IGNORECASE,
)
_SLOT_NAVIGATION = re.compile(r"^\s*所属槽位\s*[:：]\s*⟦[^⟦⟧\r\n]+⟧\s*$")
_SLOT_NAVIGATION_HEADER = re.compile(r"^\s*所属槽位\s*[:：]")
_NAVIGATION_DISPLAY_BOUNDARY = re.compile(
    r"^\s*(?:例句|空值例句|完整句子|完整句段|完整句|上文|下文|包含叶子|包含槽位|所属模板|"
    + "|".join(re.escape(label) for label in CONTEXT_WARNING_FIELDS) + r")\s*[:：]",
    re.IGNORECASE,
)
_NAVIGATION_JSON_PROOF = re.compile(
    r'^\s*[\{\[,]*\s*"(?:source_(?:owner|pointer|window|fingerprint|node|slots|literal|ordinal)'
    r'|slot_sources|template_(?:members|owners|slot_sources)|execution_path)"\s*:'
    r'|^\s*\{.*"schema"\s*:\s*"sorcery-review-index/',
    re.IGNORECASE,
)


def _machine_header_lines(context: str) -> list[str]:
    """Allow only a complete visible slot token, never proof in its tail.

    A wrapped JSON source contract after navigation is still internal proof;
    entering a real display section terminates that navigation continuation.
    """
    headers = []
    in_navigation = False
    for line in context.splitlines():
        if _SLOT_NAVIGATION_HEADER.match(line):
            in_navigation = True
            if not _SLOT_NAVIGATION.fullmatch(line):
                headers.append(line)
        elif _MACHINE_HEADER.match(line):
            in_navigation = False
            headers.append(line)
        elif _NAVIGATION_DISPLAY_BOUNDARY.match(line):
            in_navigation = False
        elif in_navigation and _NAVIGATION_JSON_PROOF.match(line):
            headers.append(line)
    return headers


def _brace_contract(text: str) -> tuple[bool, bool]:
    """Return ``(has_raw_braces, is_unbalanced)`` for runtime text.

    Only unescaped ASCII braces are structural.  Any balanced pair is raw
    runtime syntax, including an unknown shape without a choice separator.
    Full-width punctuation and escaped literals remain ordinary text.
    """

    depth = 0
    has_dynamic = False
    unbalanced = False

    def escaped(index: int) -> bool:
        backslashes = 0
        index -= 1
        while index >= 0 and text[index] == "\\":
            backslashes += 1
            index -= 1
        return backslashes % 2 == 1

    for index, character in enumerate(text):
        if escaped(index):
            continue
        if character == "{":
            depth += 1
        elif character == "}":
            if depth == 0:
                unbalanced = True
                continue
            has_dynamic = True
            depth -= 1
    if depth:
        unbalanced = True
    return has_dynamic, unbalanced


def _read_json(path: Path) -> Any:
    try:
        return json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise ValueError(f"cannot read JSON {path}: {error}") from error


def _safe_route(value: object, *, location: str) -> str:
    if not isinstance(value, str) or not value:
        raise ValueError(f"{location} must be a nonempty string")
    windows = PureWindowsPath(value)
    parts = value.replace("\\", "/").split("/")
    if (windows.drive or windows.root or PurePosixPath(value).is_absolute()
            or ".." in parts or "\x00" in value):
        raise ValueError(f"{location} must be a safe relative route")
    return value


def _identity(value: object, *, location: str, route: str | None = None) -> Identity:
    if not isinstance(value, Mapping):
        raise ValueError(f"{location} must be an object")
    normalized = dict(value)
    if "relative_path" in normalized:
        normalized.pop("translation_file", None)
    elif "translation_file" not in normalized and route is not None:
        normalized["relative_path"] = route
    try:
        relative, key, original = exact_identity(normalized)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"{location} exact identity is invalid: {exc}") from exc
    relative = _safe_route(relative, location=f"{location}.relative_path")
    if not key:
        raise ValueError(f"{location}.key must be a nonempty string")
    return relative, key, original


def _record(identity: Identity) -> dict[str, str]:
    return dict(zip(("relative_path", "key", "original"), identity))


class _Findings:
    def __init__(self) -> None:
        self.counts: Counter[str] = Counter()
        self.examples: dict[str, list[dict[str, Any]]] = defaultdict(list)

    def add(self, check: str, **details: Any) -> None:
        self.counts[check] += 1
        if len(self.examples[check]) < MAX_EXAMPLES:
            self.examples[check].append(details)

    def report(self) -> dict[str, dict[str, Any]]:
        return {
            check: {"violations": self.counts.get(check, 0), "examples": self.examples.get(check, [])}
            for check in CHECKS
        }

    def first_errors(self) -> list[dict[str, Any]]:
        result: list[dict[str, Any]] = []
        for check in sorted(self.examples):
            result.extend({"check": check, **item} for item in self.examples[check])
        return result[:10]


def _load_physical(candidate: Path, manifest: Any, findings: _Findings) -> tuple[
    tuple[str, ...], dict[Identity, Mapping[str, Any]], dict[str, list[Identity]],
]:
    if not isinstance(manifest, Mapping) or not isinstance(manifest.get("translation_paths"), list):
        raise ValueError("manifest.translation_paths must be an array")
    routes = tuple(
        _safe_route(route, location=f"manifest.translation_paths[{index}]")
        for index, route in enumerate(manifest["translation_paths"])
    )
    for route, count in Counter(routes).items():
        if count > 1:
            findings.add("duplicate-manifest-route", relative_path=route, occurrences=count)

    rows: dict[Identity, Mapping[str, Any]] = {}
    ordered: dict[str, list[Identity]] = {}
    for route in routes:
        payload = _read_json(candidate.joinpath(*PurePosixPath(route).parts))
        if not isinstance(payload, list):
            raise ValueError(f"physical route must be an array: {route}")
        identities: list[Identity] = []
        keys: dict[str, Identity] = {}
        for index, row in enumerate(payload):
            location = f"{route}[{index}]"
            exact = _identity(row, location=location, route=route)
            if not isinstance(row.get("translation"), str):
                findings.add(
                    "physical-row-type",
                    route=route,
                    index=index,
                    identity=_record(exact),
                    field="translation",
                    actual_type=type(row.get("translation")).__name__,
                    message=f"{location}.translation must be a string",
                )
            if exact[0] != route:
                findings.add(
                    "physical-row-route-mismatch", route=route,
                    identity=_record(exact), index=index,
                )
            if exact in rows:
                findings.add(
                    "duplicate-physical-exact-identity",
                    identity=_record(exact), index=index,
                )
            previous = keys.get(exact[1])
            if previous is not None:
                findings.add(
                    "duplicate-physical-key", route=route, key=exact[1],
                    first=_record(previous), duplicate=_record(exact),
                )
            else:
                keys[exact[1]] = exact
            rows.setdefault(exact, row)
            identities.append(exact)
        ordered[route] = identities
    return routes, rows, ordered


def _load_groups(path: Path) -> list[tuple[Identity, tuple[Identity, ...]]]:
    payload = _read_json(path)
    if (not isinstance(payload, Mapping)
            or payload.get("schema") != TEMPLATE_GROUPS_SCHEMA
            or not isinstance(payload.get("groups"), list)):
        raise ValueError(
            f"template groups must use {TEMPLATE_GROUPS_SCHEMA!r} with a groups array"
        )
    result: list[tuple[Identity, tuple[Identity, ...]]] = []
    for index, group in enumerate(payload["groups"]):
        location = f"template groups.groups[{index}]"
        if not isinstance(group, Mapping) or not isinstance(group.get("members"), list):
            raise ValueError(f"{location} must contain root and members")
        root = _identity(group.get("root"), location=f"{location}.root")
        members = tuple(
            _identity(member, location=f"{location}.members[{offset}]")
            for offset, member in enumerate(group["members"])
        )
        result.append((root, members))
    return result


def _reference_identity(reference: object, owner: Identity, location: str) -> Identity:
    return _identity(reference, location=location, route=owner[0])


def _component_nodes(
    roots: Mapping[Identity, tuple[Identity, ...]],
) -> list[set[Identity]]:
    neighbours: dict[Identity, set[Identity]] = defaultdict(set)
    for root, members in roots.items():
        neighbours.setdefault(root, set())
        for member in members:
            neighbours[root].add(member)
            neighbours[member].add(root)
    remaining = set(neighbours)
    result: list[set[Identity]] = []
    while remaining:
        seed = next(iter(remaining))
        component, pending = set(), [seed]
        while pending:
            current = pending.pop()
            if current in component:
                continue
            component.add(current)
            pending.extend(neighbours[current] - component)
        remaining -= component
        result.append(component)
    return result


def _dfs_order(
    root: Identity,
    groups: Mapping[Identity, tuple[Identity, ...]],
    visiting: frozenset[Identity] = frozenset(),
) -> list[Identity]:
    if root in visiting:
        raise ValueError("cyclic template group ownership")
    result = [root]
    for member in groups.get(root, ()):
        if member in groups:
            result.extend(_dfs_order(member, groups, visiting | {root}))
        else:
            result.append(member)
    return result


def _audit_structure(
    groups: Sequence[tuple[Identity, tuple[Identity, ...]]],
    rows: Mapping[Identity, Mapping[str, Any]],
    ordered: Mapping[str, list[Identity]],
    index_rows: Mapping[Identity, Mapping[str, Any]],
    findings: _Findings,
    *,
    source_documents: Mapping[str, object] | None = None,
    coverage: dict[str, int] | None = None,
) -> tuple[int, int]:
    group_map: dict[Identity, tuple[Identity, ...]] = {}
    expected_edges: set[tuple[Identity, Identity]] = set()
    for root, members in groups:
        if root in group_map:
            findings.add("duplicate-template-group-root", root=_record(root))
            continue
        group_map[root] = members
        if root not in rows:
            findings.add("template-root-physical-closure", root=_record(root))
        seen_members: set[Identity] = set()
        for member in members:
            if member == root or member in seen_members:
                findings.add(
                    "duplicate-template-group-member",
                    root=_record(root), member=_record(member),
                )
            seen_members.add(member)
            if member[0] != root[0]:
                findings.add(
                    "template-member-route-closure",
                    root=_record(root), member=_record(member),
                )
            if member not in rows:
                findings.add(
                    "template-member-physical-closure",
                    root=_record(root), member=_record(member),
                )
            expected_edges.add((root, member))

    group_identities = set(group_map)
    group_identities.update(member for members in group_map.values() for member in members)
    for identity in sorted(group_identities - index_rows.keys()):
        findings.add("review-index-required-identity", identity=_record(identity))

    positions = {
        route: {identity: offset for offset, identity in enumerate(route_rows)}
        for route, route_rows in ordered.items()
    }
    for root, members in group_map.items():
        route_positions = positions.get(root[0], {})
        root_index = route_positions.get(root)
        if root_index is None:
            continue
        before = [member for member in members
                  if member in route_positions and route_positions[member] <= root_index]
        if before:
            findings.add(
                "template-root-first", root=_record(root), root_index=root_index,
                members_before_root=[_record(member) for member in before],
            )

    presentation_map = group_map
    source_ordinals = {}
    if source_documents is not None:
        from packages.packager.source_order import source_occurrence_ordinal, source_window_ordinal
        from packages.template_lab.template_export import _source_presentation_preorder
        from packages.template_lab.physical_identity_sequence import _source_presentation_members

        pointers, windows = {}, {}
        # Complete-source mode may not silently drop a physical occurrence
        # because a sparse review index omitted it. Static inventory transport
        # is the one explicit non-occurrence role: its existing catalog adapter
        # proves the exact key/field sentinel, and the source must have no
        # templates. It does not manufacture semantic template ownership.
        index_rows = dict(index_rows)
        catalog_nodes = set()
        native_specs = {}
        static_catalog_routes = set()
        for route in ordered:
            try:
                native_specs[route] = _document_for(route)
            except ValueError:
                continue
            spec = native_specs[route]
            document = source_documents.get(spec.id)
            if (spec.adapter == "keyed-catalog" and spec.relative_path == "inventory.json"
                    and isinstance(document, dict) and not discover_templates(route, spec.id, document)):
                static_catalog_routes.add(route)
        for node in rows.keys() - index_rows.keys():
            spec = native_specs.get(node[0])
            document = source_documents.get(spec.id) if spec is not None else None
            if node[0] in static_catalog_routes and not node[1].endswith(_TEMPLATE_SUFFIXES):
                path = _resolve_catalog(document, TranslationRow(*node, "", 0), spec)
                pointer = canonical_pointer(path)
                if resolve_pointer(document, pointer) != node[2]:
                    raise ValueError("static catalog source sentinel mismatch: " + repr(node))
                index_rows[node] = {"source_owner": spec.id, "source_pointer": pointer}
                catalog_nodes.add(node)
            else:
                findings.add("review-index-required-identity", identity=_record(node))
        missing = rows.keys() - index_rows.keys()
        if missing:
            raise ValueError("complete source proof missing for physical identities: " + repr(sorted(missing)[:3]))
        semantic_owners: dict[Identity, list[Identity]] = defaultdict(list)
        for parent, members in group_map.items():
            for member in members:
                semantic_owners[member].append(parent)
        resolved_owners, canonical_owners = {}, {}
        resolving_owners = set()
        route_owners: dict[str, set[str]] = defaultdict(set)
        for node, item in index_rows.items():
            if item.get("source_owner") in source_documents:
                route_owners[node[0]].add(item["source_owner"])

        def source_owner(node):
            if node in resolved_owners:
                return resolved_owners[node]
            if node in resolving_owners:
                raise ValueError("cyclic source document inheritance: " + repr(node))
            resolving_owners.add(node)
            owner = index_rows.get(node, {}).get("source_owner")
            if owner is None:
                inherited = {source_owner(parent) for parent in semantic_owners.get(node, ())}
                canonical = {canonical_render_document_id(parent_owner) for parent_owner in inherited}
                if not inherited:
                    spec = native_specs.get(node[0])
                    native = spec.id if spec is not None else None
                    if native in source_documents:
                        inherited = {native}
                    else:
                        inherited = route_owners[node[0]]
                    canonical = {canonical_render_document_id(parent_owner) for parent_owner in inherited}
                if len(canonical) != 1:
                    raise ValueError("source document inheritance is missing or ambiguous: " + repr(node))
                owner = next(iter(canonical))
                if owner not in source_documents:
                    owner = min(inherited)
            if not isinstance(owner, str) or owner not in source_documents:
                raise ValueError("source presentation document proof missing: " + repr(node))
            canonical_owners[node] = canonical_render_document_id(owner)
            resolved_owners[node] = owner
            resolving_owners.remove(node)
            return owner

        # Declared semantic members are not the source-order denominator. An
        # ordinary BB leaf omitted from a slot audit still physically exists.
        # The index supplies its exact pointer/document; current AST windows
        # decide presentation containment independently of that member list.
        presentation_roots = dict(group_map)
        for node, item in index_rows.items():
            if (node in rows and isinstance(item.get("source_pointer"), str)
                    and item.get("source_window") is not None):
                presentation_roots.setdefault(node, ())
        source_nodes = set(rows)
        for node in source_nodes:
            item = index_rows.get(node, {})
            pointer = item.get("source_pointer")
            owner = source_owner(node)
            if not isinstance(pointer, str) or owner not in source_documents:
                raise ValueError("source presentation pointer/document proof missing: " + repr(node))
            document = source_documents[owner]
            pointers[node] = pointer
            if node in presentation_roots:
                window = item.get("source_window")
                source_ordinals[node] = source_window_ordinal(document, pointer, window)
                value = resolve_pointer(document, pointer)
                if not isinstance(value, list) or window[1] > len(value):
                    raise ValueError("source presentation window exceeds actual AST: " + repr(node))
                windows[node] = tuple(window)
            else:
                source_ordinals[node] = source_occurrence_ordinal(document, pointer)
                literal = resolve_pointer(document, pointer)
                # Dynamic expression/call rows are admitted through their
                # source window and existing root/slot proof above. Without
                # that render identity, a container is not a string sentinel
                # merely because its pointer resolves (notably an empty {}).
                if not isinstance(literal, str):
                    raise ValueError("physical nonliteral source lacks a render window proof: " + repr(node))
                spec = native_specs.get(node[0])
                # The existing spirits _name adapter publishes the source
                # mapping key, not the description stored at that pointer.
                named_spirit = (spec is not None and spec.relative_path == "spirits.json"
                                and node[1] == node[2] + "_name"
                                and pointer == canonical_pointer(("spirits", node[2])))
                if (isinstance(literal, str) and node[2] != literal and not named_spirit
                        and not (literal == "" and node[2] == "∅")):
                    raise ValueError("physical source literal sentinel mismatch: " + repr(node))
        # Semantic ownership is still the closure authority. Validate its
        # original edges before projecting a separate presentation graph.
        for parent, members in group_map.items():
            pp, window = pointers[parent], windows[parent]
            for member in members:
                if canonical_owners[parent] != canonical_owners[member]:
                    raise ValueError("source presentation member crosses source documents: " + repr((parent, member)))
                cp = pointers[member]
                prefix = pp.rstrip("/") + "/"
                if cp == pp:
                    child_window = windows.get(member)
                    bound = (child_window is not None and window[0] <= child_window[0]
                             and child_window[1] <= window[1] and child_window != window)
                else:
                    head = cp[len(prefix):].split("/", 1)[0] if cp.startswith(prefix) else ""
                    bound = head.isdecimal() and window[0] <= int(head) < window[1]
                if not bound:
                    raise ValueError("source presentation member outside owner window/branch: " + repr((parent, member)))
        presentation_map = {}
        for owner in set(canonical_owners.values()):
            scoped = {root: members for root, members in presentation_roots.items()
                      if canonical_owners[root] == owner}
            presentation_map.update(_source_presentation_members(
                scoped, pointers, windows,
                identities=tuple(node for node in source_nodes if canonical_owners[node] == owner),
                source_ordinals=source_ordinals,
            ))

        # A definition can have alternatives/branches without any published
        # template root. Give that actual AST scope an order constraint too.
        # Compare its physical subsequence, not a whole-file pointer sort:
        # definitions in other building blocks have independent source scopes.
        bb_scopes: dict[tuple[str, str, str], set[Identity]] = defaultdict(set)
        for node, pointer in pointers.items():
            parts = pointer.split("/")
            if len(parts) >= 3 and parts[1] == "buildingBlocks":
                bb_scopes[(node[0], canonical_owners[node], "/".join(parts[:3]))].add(node)
        checked_nodes = {node for component in _component_nodes(presentation_map) for node in component}
        for (route, _owner, pointer), nodes in bb_scopes.items():
            expected = _source_presentation_preorder(
                nodes, presentation_map, lambda node: (source_ordinals[node], node),
            )
            actual = tuple(node for node in ordered[route] if node in nodes)
            checked_nodes.update(nodes)
            if actual != expected:
                findings.add("source-scope-dfs-order", route=route, source_pointer=pointer,
                             expected=[_record(node) for node in expected[:8]],
                             actual=[_record(node) for node in actual[:8]])
        if coverage is not None:
            coverage.update(source_proven_rows=len(source_nodes), source_catalog_rows=len(catalog_nodes),
                            source_order_checked_rows=len(checked_nodes), source_bb_scopes=len(bb_scopes),
                            source_static_rows=len(source_nodes - checked_nodes - catalog_nodes))

    incoming: Counter[Identity] = Counter(
        member for members in presentation_map.values() for member in members
    )
    shared_components = exclusive_components = 0
    for component in _component_nodes(presentation_map):
        if not component or len({item[0] for item in component}) != 1:
            continue
        route = next(iter(component))[0]
        route_positions = positions.get(route, {})
        if any(item not in route_positions for item in component):
            continue
        actual_positions = sorted(route_positions[item] for item in component)
        contiguous = actual_positions == list(range(actual_positions[0], actual_positions[-1] + 1))
        shared = any(incoming[item] > 1 for item in component)
        if source_documents is not None:
            shared_components += int(shared)
            exclusive_components += int(not shared)
            check = "shared-component-contiguity" if shared else "exclusive-dfs-contiguity"
            expected = _source_presentation_preorder(
                component, presentation_map, lambda node: (source_ordinals[node], node),
            )
            start = route_positions[expected[0]]
            actual = ordered[route][start:start + len(expected)]
            if actual != list(expected):
                mismatch = next((offset for offset, pair in enumerate(zip(actual, expected))
                                 if pair[0] != pair[1]), min(len(actual), len(expected)))
                findings.add(check, route=route, root=_record(expected[0]),
                             first_index=start, mismatch_offset=mismatch,
                             expected=[_record(item) for item in expected[:8]],
                             actual=[_record(item) for item in actual[:8]])
            continue
        if shared:
            shared_components += 1
            if not contiguous:
                findings.add(
                    "shared-component-contiguity", route=route,
                    first_index=actual_positions[0], last_index=actual_positions[-1],
                    member_count=len(component),
                )
            # Without source proof, genuine shared ownership still requires
            # every exact owner before its leaf, not every unrelated template.
            # Every declared ownership edge still has to point forward.  The
            # check is repeated here because a shared component has no single
            # recursive root from which to derive one DFS sequence.
            for owner, members in group_map.items():
                if owner not in component:
                    continue
                owner_index = route_positions.get(owner)
                if owner_index is None:
                    continue
                for member in members:
                    member_index = route_positions.get(member)
                    if member_index is not None and owner_index >= member_index:
                        findings.add(
                            "shared-component-contiguity", route=route,
                            reason="owner-after-member", owner=_record(owner),
                            member=_record(member), owner_index=owner_index,
                            member_index=member_index,
                        )
            continue

        exclusive_components += 1
        top_roots = [root for root in component
                     if root in group_map and incoming[root] == 0]
        if len(top_roots) != 1:
            findings.add(
                "exclusive-dfs-contiguity", route=route,
                reason="component-top-root-count", roots=[_record(root) for root in top_roots],
            )
            continue
        try:
            recursive = _dfs_order(top_roots[0], group_map)
            # Publication follows the source tree recursively: parent, then
            # each child subtree (child template followed by its leaves), then
            # the next sibling.  Fixed prose carriers are already absorbed
            # into their owning root and therefore never appear as siblings.
            expected = recursive
        except ValueError as error:
            findings.add(
                "exclusive-dfs-contiguity", route=route, reason=str(error),
                root=_record(top_roots[0]),
            )
            continue
        start = route_positions[top_roots[0]]
        actual = ordered[route][start:start + len(expected)]
        # The report's member order is the source-tree order.  Checking only
        # a topological relationship (or a set of identities) lets a sibling
        # subtree move across another sibling while still looking contiguous.
        # Compare the complete recursive sequence instead.
        valid_shape = actual == expected
        if not valid_shape:
            mismatch = next(
                (offset for offset, (left, right) in enumerate(zip(actual, expected)) if left != right),
                min(len(actual), len(expected)),
            )
            findings.add(
                "exclusive-dfs-contiguity", route=route, root=_record(top_roots[0]),
                first_index=start, mismatch_offset=mismatch,
                expected=[_record(item) for item in expected[:8]],
                actual=[_record(item) for item in actual[:8]],
            )

    # The group report is authoritative.  The review sidecar must reproduce
    # every exact edge in both directions and must not retain stale edges.
    actual_edges: set[tuple[Identity, Identity]] = set()
    owner_edges: set[tuple[Identity, Identity]] = set()
    for identity, item in index_rows.items():
        for offset, reference in enumerate(item.get("members", ())):
            member = _reference_identity(reference, identity, f"review index members[{offset}]")
            actual_edges.add((identity, member))
        for offset, reference in enumerate(item.get("owners", ())):
            owner = _reference_identity(reference, identity, f"review index owners[{offset}]")
            owner_edges.add((owner, identity))
    for root, member in sorted(expected_edges - actual_edges):
        findings.add(
            "review-index-member-closure", disposition="missing",
            root=_record(root), member=_record(member),
        )
    for root, member in sorted(actual_edges - expected_edges):
        findings.add(
            "review-index-member-closure", disposition="stale",
            root=_record(root), member=_record(member),
        )
    for root, member in sorted(expected_edges - owner_edges):
        findings.add(
            "review-index-owner-closure", disposition="missing",
            root=_record(root), member=_record(member),
        )
    for root, member in sorted(owner_edges - expected_edges):
        findings.add(
            "review-index-owner-closure", disposition="stale",
            root=_record(root), member=_record(member),
        )
    return shared_components, exclusive_components


def _absorbed_claims(
    path: Path,
) -> tuple[tuple[Identity | None, tuple[Identity, ...]], ...]:
    payload = _read_json(path)
    if not isinstance(payload, Mapping) or not isinstance(payload.get("claims"), list):
        raise ValueError("fixed-literal ownership report must contain a claims array")
    result: list[tuple[Identity | None, tuple[Identity, ...]]] = []
    for index, claim in enumerate(payload["claims"]):
        if not isinstance(claim, Mapping):
            raise ValueError(f"fixed-literal ownership claims[{index}] must be an object")
        if claim.get("disposition") != "absorbed":
            continue
        raw_template = claim.get("template")
        template = (
            _identity(
                raw_template,
                location=f"fixed-literal ownership claims[{index}].template",
            )
            if raw_template is not None else None
        )
        segments = claim.get("segments")
        if not isinstance(segments, list):
            raise ValueError(f"absorbed claim {index} must contain a segments array")
        identities: list[Identity] = []
        for offset, segment in enumerate(segments):
            if not isinstance(segment, Mapping):
                raise ValueError(f"absorbed claim {index} segment {offset} must be an object")
            identities.append(_identity(
                segment.get("identity"),
                location=f"fixed-literal ownership claims[{index}].segments[{offset}].identity",
            ))
        result.append((template, tuple(identities)))
    return tuple(result)


def audit_candidate(
    candidate: Path | str, *, source_documents: Mapping[str, object] | None = None,
) -> dict[str, Any]:
    candidate = Path(candidate).resolve()
    findings = _Findings()
    counts: dict[str, int] = {
        "routes": 0, "physical_rows": 0, "review_index_rows": 0,
        "template_groups": 0, "absorbed_identities": 0,
        "shared_components": 0, "exclusive_components": 0,
    }
    try:
        manifest = _read_json(candidate / "manifest.json")
        routes, rows, ordered = _load_physical(candidate, manifest, findings)
        counts["routes"] = len(routes)
        counts["physical_rows"] = sum(len(items) for items in ordered.values())

        source_qualified = manifest.get("raw_contract") == "source-qualified-raw/v1"
        index = load_review_index(candidate / "reports/review-index.json")
        index_rows = {
            _identity(item, location=f"review index.rows[{offset}]"): item
            for offset, item in enumerate(index["rows"])
        }
        counts["review_index_rows"] = len(index_rows)
        for identity in sorted(index_rows.keys() - rows.keys()):
            findings.add("review-index-physical-closure", identity=_record(identity))

        groups = _load_groups(candidate / "reports/template-groups.json")
        counts["template_groups"] = len(groups)

        # The groups report is the root authority.  A suffix alone cannot
        # promote a physical row into this audit's ownership graph.
        roots = {root for root, _ in groups}
        for root in sorted(roots):
            if not root[1].endswith(_TEMPLATE_SUFFIXES):
                continue
            original = root[2]
            if _brace_contract(original)[0]:
                findings.add(
                    "template-root-raw-dynamic-braces",
                    root=_record(root), original=original,
                )

        # Runtime rows are the source of truth for publishable content. Scan
        # every row, including non-roots and rows outside any declared group;
        # translator-facing context is deliberately ignored.
        for identity, row in rows.items():
            for field in ("original", "translation"):
                value = row.get(field)
                if not isinstance(value, str):
                    continue
                dynamic, unbalanced = _brace_contract(value)
                if dynamic:
                    findings.add(
                        "physical-row-raw-dynamic-braces",
                        identity=_record(identity), field=field, value=value,
                    )
                if unbalanced:
                    findings.add(
                        "physical-row-unbalanced-braces",
                        identity=_record(identity), field=field, value=value,
                    )

        shared, exclusive = _audit_structure(
            groups, rows, ordered, index_rows, findings, source_documents=source_documents, coverage=counts,
        )
        counts["shared_components"] = shared
        counts["exclusive_components"] = exclusive

        absorbed_claims = _absorbed_claims(
            candidate / "reports/fixed-literal-ownership.json"
        )
        absorbed = {
            identity
            for _template, segments in absorbed_claims
            for identity in segments
        }
        counts["absorbed_identities"] = len(absorbed)
        for identity in sorted(absorbed & rows.keys()):
            findings.add("absorbed-fixed-literal-residue", identity=_record(identity))
        # ``<br><br>`` is ordinary fixed skeleton text.  If an ownership
        # claim retires a break segment, the exact root must still carry that
        # contiguous marker; otherwise the exporter has split a paragraph
        # boundary out of the template.  This uses only explicit ownership
        # metadata and never guesses from neighbouring physical rows.
        for template, segments in absorbed_claims:
            if template is None or template not in rows:
                continue
            for segment in segments:
                if "<br><br>" in segment[2] and "<br><br>" not in template[2]:
                    findings.add(
                        "template-br-boundary",
                        template=_record(template), segment=_record(segment),
                    )

        for identity, row in rows.items():
            context = row.get("context")
            if context is None:
                continue
            if not isinstance(context, str):
                findings.add("physical-context-type", identity=_record(identity))
                continue
            if source_qualified:
                context = translator_context(row, contract=index_rows.get(identity))
            headers = _machine_header_lines(context)
            if headers:
                findings.add(
                    "context-machine-header", identity=_record(identity),
                    headers=headers[:5],
                )
    except (ValueError, ReviewIndexError, KeyError, TypeError) as error:
        findings.add("audit-input", message=str(error))

    check_report = findings.report()
    counts["violations"] = sum(findings.counts.values())
    counts["failed_checks"] = sum(value > 0 for value in findings.counts.values())
    return {
        "schema": SCHEMA,
        "candidate": str(candidate),
        "status": "pass" if not findings.counts else "fail",
        "scope": (
            "candidate physical content, exact template membership, ordering, "
            "absorbed residue, and translator context; runtime not tested"
        ),
        "counts": counts,
        "checks": check_report,
        "first_errors": findings.first_errors(),
    }


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", required=True, type=Path)
    parser.add_argument(
        "--output", type=Path,
        help="JSON report path (default: CANDIDATE/reports/template-content-audit.json)",
    )
    args = parser.parse_args(argv)
    candidate = args.candidate.resolve()
    report = audit_candidate(candidate)
    output = (args.output.resolve() if args.output is not None
              else candidate / "reports/template-content-audit.json")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(
        json.dumps(report, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8", newline="\n",
    )
    print(json.dumps({
        "report": str(output), "status": report["status"],
        "counts": report["counts"], "first_errors": report["first_errors"],
    }, ensure_ascii=False))
    return 0 if report["status"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())


__all__ = (
    "CHECKS",
    "SCHEMA",
    "TEMPLATE_GROUPS_SCHEMA",
    "audit_candidate",
    "main",
)
