"""Separate exact reconstruction contracts from translator-facing context."""
from __future__ import annotations

import hashlib
import json
import re
from collections.abc import Mapping, Sequence
from dataclasses import replace
from pathlib import Path

from packages.packager.primitives import ExactIdentity, child_pointer, exact_identity
from packages.packager.registry_v3 import registry_branch_flush_windows
from .review_context import RowProvenance, _parse, nearest_template_owners, translator_context
from .review_index_schema import REVIEW_INDEX_SCHEMA as SCHEMA, validate_review_index
from .context_sanitize import (
    CONTEXT_CONTRACT_FIELDS, CONTEXT_CONTRACT_HEADER_RE, CONTEXT_MACHINE_HEADERS, _remove_cjk_payload,
)

INDEX_PATH = "reports/review-index.json"
_HEADER = CONTEXT_CONTRACT_HEADER_RE
_FIELDS = CONTEXT_CONTRACT_FIELDS
_TOKEN = re.compile(r"⟦[^⟦⟧]+⟧")
_BRANCH_KEY = re.compile(r"^__branch_flush_v1__\.([0-9a-f]{64})\.__template__$")
_BODY_SUFFIX = ".__body_template__"
_RAW_METADATA = re.compile(
    r"^[ \t]*(?:" + "|".join(re.escape(label) for label in CONTEXT_MACHINE_HEADERS
                              if label not in _FIELDS and label not in ("Parent template", "Parent slot"))
    + r")[ \t]*[:：]",
    re.IGNORECASE,
)


def _formal_row_owners(
    physical: Mapping[str, Sequence[Mapping]],
    contracts: Mapping[ExactIdentity, Mapping],
    formal_roots: set[ExactIdentity],
    source_pointers: Mapping | None = None,
    *,
    provenance_by_identity: Mapping[ExactIdentity, RowProvenance] | None = None,
) -> dict[ExactIdentity, list[RowProvenance]]:
    """Resolve current typed ownership, with sidecar support for older callers."""

    positions = {
        _identity(row, route): position
        for route, rows in physical.items()
        for position, row in enumerate(rows)
    }
    members_by_root: dict[ExactIdentity, tuple[ExactIdentity, ...]] = {}
    edge_provenance: dict[tuple[ExactIdentity, ExactIdentity], RowProvenance] = {}
    provenance_by_identity = provenance_by_identity or {}

    def pointer_contains(ancestor: object, descendant: object) -> bool:
        return (
            isinstance(ancestor, str)
            and isinstance(descendant, str)
            and (
                ancestor == descendant
                or descendant.startswith(ancestor.rstrip("/") + "/")
            )
        )

    def slot_token(
        member: ExactIdentity,
        member_ref: Mapping,
        item: Mapping,
        slots: Sequence[tuple[str, str | None]],
        *,
        legacy_slots: bool,
    ) -> str | None:
        proof = provenance_by_identity.get(member)
        pointer = proof.source_pointer if proof is not None else None
        if pointer is None:
            pointer = item.get("source_pointer", member_ref.get("source_pointer"))
        if pointer is None:
            pointer = (source_pointers or {}).get(member)
        window = proof.window if proof is not None and proof.window is not None else item.get("source_window")
        if isinstance(pointer, str) and window:
            start, stop = window
            first = child_pointer(pointer, start)
            last = child_pointer(pointer, stop - 1)
            matches = {token for token, source in slots
                       if pointer_contains(source, first) and pointer_contains(source, last)}
        else:
            matches = {token for token, source in slots
                       if pointer_contains(source, pointer) or (legacy_slots and pointer_contains(pointer, source))}
        if len(matches) == 1:
            return next(iter(matches))
        # Legacy sidecars can lack a member pointer for their only slot.
        if legacy_slots and len(slots) == 1 and pointer is None:
            return slots[0][0]
        return None

    for owner in sorted(formal_roots, key=lambda identity: (identity[0], positions.get(identity, -1))):
        item = contracts.get(owner, {})
        records = item.get("members")
        member_refs = [(_identity(ref, ref.get("relative_path", owner[0])), ref)
                       for ref in records] if isinstance(records, list) else []
        provenance = provenance_by_identity.get(owner)
        if provenance is None or provenance.owner_key != owner[1]:
            window = item.get("source_window")
            provenance = RowProvenance(
                source_pointer=item.get("source_pointer"),
                window=tuple(window) if window is not None else None,
                owner_key=owner[1],
                members=tuple(member for member, _ in member_refs),
            )
        if len(provenance.members) != len(set(provenance.members)):
            raise ValueError(f"duplicate formal ownership edge: {owner!r}")
        members_by_root[owner] = provenance.members
        records = item.get("slot_sources")
        if not isinstance(records, list):
            records = item.get("slots", ())
        slots = provenance.slot_sources or tuple(
            (record["token"], record.get("source_pointer"))
            for record in records
            if isinstance(record, Mapping) and isinstance(record.get("token"), str)
            and _TOKEN.fullmatch(record["token"])
        )
        refs_by_member = dict(member_refs)
        for member in provenance.members:
            if owner not in positions or member not in positions:
                raise ValueError("formal ownership edge has no current physical row")
            if owner[0] != member[0] or positions[owner] >= positions[member]:
                raise ValueError(f"owner must precede member in the same route: {owner!r} -> {member!r}")
            slot = slot_token(
                member, refs_by_member.get(member, {}), contracts.get(member, {}), slots,
                legacy_slots=not provenance.slot_sources,
            )
            edge_provenance[owner, member] = replace(provenance, slot_names=(slot,) if slot else ())

    return {
        member: [edge_provenance[owner, member] for owner in owners]
        for member, owners in nearest_template_owners(members_by_root).items()
    }


def _read(path: Path):
    return json.loads(path.read_text(encoding="utf-8"))


def _write(path: Path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")


def _identity(row: Mapping, route: str | None = None):
    return exact_identity((route or row.get("relative_path", row.get("translation_file")), row["key"], row["original"]))


def context_contract(row: Mapping, route: str) -> dict:
    """Read the internal exporter projection before removing display metadata."""
    result = dict(zip(("relative_path", "key", "original"), _identity(row, route)))
    context = str(row.get("context") or "")
    for line in context.splitlines():
        header = _HEADER.match(line)
        if header:
            name, value = header.groups()
            field = _FIELDS[name]
            if field in ("members", "owners", "slot_sources", "source_window", "source_ordinal", "source_slots", "source_literal",
                         "source_statement_effects", "source_frame"):
                result[field] = json.loads(value)
            else:
                result[field] = value
    if "source_expression" in result or "⟦" in context:
        fields, slots, _, _ = _parse(context)
        if "source_expression" in result:
            result["source_expression"] = fields.get("expression", result["source_expression"])
        if slots:
            result["slots"] = [{"token": token, "expression": value} for token, value in slots.items()]
    return result


def _restore_source_slots(item: dict, row: Mapping, documents: Mapping, slot_names: tuple[str, ...]) -> None:
    """Restore definitions only when the source window reproduces the exact skeleton."""
    from packages.packager.core import ImportValidationError, TranslationRow, _document_for, resolve_pointer
    from packages.packager.template_contracts import _body_root_source_window
    from .body_boundary_templates import body_dynamic_leaf_indices
    from .body_candidate_graph import _source_visible_expression

    pointer, window = item.get("source_pointer"), item.get("source_window")
    tokens = _TOKEN.findall(item["original"])
    if not tokens or len(set(tokens)) != len(tokens) or (slot_names and tuple(tokens) != slot_names):
        return
    owner = item.get("source_owner")
    execution = item.get("execution_path")
    if pointer is None or window is None:
        legacy = _body_root_source_window(TranslationRow(
            item["relative_path"], item["key"], item["original"], "", 0, row.get("context"),
        ))
        if legacy is None:
            return
        legacy_owner, legacy_pointer, legacy_window, legacy_execution = legacy
        if (pointer is not None and pointer != legacy_pointer) or (window is not None and tuple(window) != legacy_window):
            return
        owner, pointer, window, execution = owner or legacy_owner, legacy_pointer, legacy_window, execution or legacy_execution
    try:
        if not owner:
            owner = _document_for(item["relative_path"]).id
        document = documents.get(owner, documents.get({"s1-reference": "s1", "s2-reference": "s2"}.get(owner)))
        source = resolve_pointer(document, pointer)
        if isinstance(source, Mapping) and isinstance(source.get("content"), list):
            pointer = pointer.rstrip("/") + "/content"
            source = source["content"]
        start, stop = window
        if not isinstance(source, list) or not 0 <= start < stop <= len(source):
            return
        nodes = source[start:stop]
        positions = body_dynamic_leaf_indices(nodes)
        if len(positions) != len(tokens):
            return
        by_position = dict(zip(positions, tokens))
        if "".join(by_position.get(i, node if isinstance(node, str) else "")
                   for i, node in enumerate(nodes)) != item["original"]:
            return
        definitions = [_source_visible_expression(nodes[i]) for i in positions]
        expression = _source_visible_expression(nodes)
    except (ImportValidationError, KeyError, ValueError, IndexError, TypeError):
        return
    bindings = [
        {"token": token, "source_pointer": pointer.rstrip("/") + f"/{start + i}"}
        for i, token in by_position.items()
    ]
    if item.get("slot_sources") and item["slot_sources"] != bindings:
        return
    item.setdefault("source_owner", owner)
    item["source_pointer"] = pointer
    item["source_window"] = list(window)
    if execution is not None:
        item["execution_path"] = execution
    item["source_expression"] = expression
    item["slots"] = [{"token": token, "expression": value or "∅"} for token, value in zip(tokens, definitions)]
    item["slot_sources"] = bindings


def _branch_digest(owner: str, pointer: str, window: list[int]) -> str:
    payload = [owner, pointer, window]
    return hashlib.sha256(
        json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    ).hexdigest()


def _branch_registry_contracts(
    candidate: Path,
    row_map: Mapping[tuple[str, str, str], Mapping],
) -> dict[tuple[str, str, str], dict]:
    """Validate formal branch roots before projecting their review metadata."""

    registry_path = candidate / "paratranz-registry.json"
    if not registry_path.is_file():
        return {}
    registry = _read(registry_path)
    records = registry_branch_flush_windows(registry)
    inventory_digest = registry.get("source_inventory_sha256")
    if records and (
        not isinstance(inventory_digest, str)
        or not re.fullmatch(r"[0-9a-f]{64}", inventory_digest)
    ):
        raise ValueError("registry formal source inventory digest is missing")
    result: dict[tuple[str, str, str], dict] = {}
    for record in records:
        if record.get("target_kind") != "branch-flush-layout":
            raise ValueError("registry branch root target kind is invalid")
        root = record.get("root")
        if not isinstance(root, Mapping):
            raise ValueError("registry branch root exact identity is missing")
        identity = _identity(root)
        if identity not in row_map or identity in result:
            raise ValueError("registry branch root does not close against physical rows")
        owner = record.get("source_owner")
        pointer = record.get("source_pointer")
        window = record.get("source_window")
        execution_path = record.get("execution_path")
        ordinal = record.get("source_ordinal")
        source_digest = record.get("source_inventory_sha256")
        if (
            not isinstance(owner, str)
            or not owner
            or not isinstance(pointer, str)
            or not pointer.startswith("/")
            or not isinstance(window, list)
            or len(window) != 2
            or any(type(value) is not int or value < 0 for value in window)
            or window[1] <= window[0]
            or not isinstance(execution_path, str)
            or not execution_path
            or not isinstance(ordinal, list)
            or not ordinal
            or any(type(value) is not int or value < 0 for value in ordinal)
            or source_digest != inventory_digest
        ):
            raise ValueError("registry branch root source provenance is invalid")
        digest = _branch_digest(owner, pointer, window)
        key_match = _BRANCH_KEY.fullmatch(identity[1])
        expected_layout = f"branch-flush-v1:{owner}:{digest}"
        if (
            key_match is None
            or key_match.group(1) != digest
            or record.get("layout_id") != expected_layout
            or record.get("publication_group") != expected_layout
        ):
            raise ValueError("registry branch root digest identity is invalid")
        members = record.get("members")
        slots = record.get("slots")
        if not isinstance(members, list) or not isinstance(slots, list) or not slots:
            raise ValueError("registry branch root slot/member closure is missing")
        member_identities = [_identity(member) for member in members]
        if (
            len(member_identities) != len(set(member_identities))
            or any(member not in row_map or member[0] != identity[0] for member in member_identities)
        ):
            raise ValueError("registry branch members do not close against physical rows")
        slot_members: list[tuple[str, str, str]] = []
        tokens: list[str] = []
        slot_sources: list[dict[str, str]] = []
        review_slots: list[dict[str, str]] = []
        for number, slot in enumerate(slots, 1):
            if not isinstance(slot, Mapping) or slot.get("slot") != number:
                raise ValueError("registry branch slots are not contiguous")
            token = slot.get("token")
            source_pointer = slot.get("source_pointer")
            member = slot.get("member")
            if (
                not isinstance(token, str)
                or not _TOKEN.fullmatch(token)
                or not isinstance(source_pointer, str)
                or not source_pointer.startswith("/")
                or not isinstance(member, Mapping)
            ):
                raise ValueError("registry branch slot evidence is invalid")
            member_identity = _identity(member)
            slot_members.append(member_identity)
            tokens.append(token)
            slot_sources.append({"token": token, "source_pointer": source_pointer})
            review_slots.append({"token": token, "expression": member_identity[2]})
        if slot_members != member_identities or _TOKEN.findall(identity[2]) != tokens:
            raise ValueError("registry branch token/member closure is invalid")
        result[identity] = {
            "source_owner": owner,
            "source_pointer": pointer,
            "source_window": list(window),
            "execution_path": execution_path,
            "source_ordinal": list(ordinal),
            "source_inventory_sha256": source_digest,
            "members": [dict(member) for member in members],
            "slots": review_slots,
            "slot_sources": slot_sources,
        }
    return result


def _source_provenance(
    group: Mapping,
    root: tuple[str, str, str],
    row: Mapping | None = None,
    authoritative: Mapping | None = None,
) -> tuple[str, str, str, tuple[int, int], str] | None:
    """Read one exact root occurrence from explicit metadata.

    A body group is allowed to participate in formal ownership only when its
    route, owner, pointer, window, and execution path are all explicit.  The
    physical row context is a compatibility source for groups produced before
    these fields were copied to the report; it is still an exact metadata
    record, rather than a key/original heuristic.
    """

    fields = _resolved_source_metadata(group, root, row, authoritative)
    owner = fields.get("source_owner")
    pointer = fields.get("source_pointer")
    window = fields.get("source_window")
    execution = fields.get("execution_path")
    if (
        not isinstance(owner, str) or not owner
        or not isinstance(pointer, str) or not pointer.startswith("/")
        or not isinstance(window, (list, tuple)) or len(window) != 2
        or any(type(value) is not int or value < 0 for value in window)
        or window[1] <= window[0]
        or not isinstance(execution, str) or not execution
    ):
        return None
    return root[0], owner, pointer, (int(window[0]), int(window[1])), execution


def _valid_source_ordinal(value: object) -> bool:
    return (
        isinstance(value, list)
        and bool(value)
        and all(type(item) is int and item >= 0 for item in value)
    )


_OCCURRENCE_FIELDS = (
    "source_owner", "source_pointer", "source_window", "execution_path",
    "source_ordinal",
)


def _metadata_value(record: object, field: str) -> object:
    """Read occurrence fields from the small set of supported projections.

    Registry/index rows use the ``source_*`` names.  A few in-memory producers
    expose the same record under ``source_occurrence`` or use the shorter
    ``owner/pointer/window/ordinal`` spellings; accepting those aliases keeps
    this boundary compatible without deriving identity from key or text.
    """

    if isinstance(record, Mapping):
        nested = record.get("source_occurrence")
        if isinstance(nested, Mapping) and field not in record:
            value = nested.get(field)
            if value is not None:
                return value
        value = record.get(field)
        if value is not None:
            return value
        aliases = {
            "source_owner": ("owner", "document", "document_id"),
            "source_pointer": ("pointer", "json_pointer"),
            "source_window": ("window",),
            "execution_path": ("execution",),
            "source_ordinal": ("ordinal", "source_order"),
        }
        for alias in aliases[field]:
            value = record.get(alias)
            if value is not None:
                return value
        return None
    nested = getattr(record, "source_occurrence", None)
    if nested is not None:
        value = _metadata_value(nested, field)
        if value is not None:
            return value
    value = getattr(record, field, None)
    if value is not None:
        return value
    aliases = {
        "source_owner": ("owner", "document", "document_id"),
        "source_pointer": ("pointer", "json_pointer"),
        "source_window": ("window",),
        "execution_path": ("execution",),
        "source_ordinal": ("ordinal", "source_order"),
    }
    return next((getattr(record, alias, None) for alias in aliases[field]
                 if getattr(record, alias, None) is not None), None)


def _metadata_fields(record: object) -> dict[str, object]:
    if isinstance(record, str):
        return {"source_pointer": record}
    return {
        field: value
        for field in _OCCURRENCE_FIELDS
        if (value := _metadata_value(record, field)) is not None
    }


def _canonical_metadata_value(field: str, value: object) -> object:
    if field in ("source_window", "source_ordinal"):
        if isinstance(value, tuple):
            return list(value)
        return value
    return value


def _merge_source_metadata(
    target: dict[str, object], source: object, *, conflict: str = "conflicting source occurrence metadata"
) -> None:
    for field, value in _metadata_fields(source).items():
        value = _canonical_metadata_value(field, value)
        previous = target.get(field)
        if previous is not None and _canonical_metadata_value(field, previous) != value:
            raise ValueError(conflict)
        target[field] = value


def _resolved_source_metadata(
    group: Mapping,
    root: tuple[str, str, str],
    row: Mapping | None,
    authoritative: Mapping | None,
) -> dict[str, object]:
    """Combine only exact occurrence records, rejecting contradictory values."""

    result: dict[str, object] = {}
    # The group is the current report.  Context and the producer-supplied
    # metadata are compatibility records for fields omitted by that report.
    _merge_source_metadata(result, group)
    if row is not None:
        # Some callers use an empty row-map value as an explicit "no physical
        # row metadata" marker.  Do not ask context_contract to manufacture an
        # identity from that placeholder.
        if isinstance(row, Mapping) and "key" in row and "original" in row:
            _merge_source_metadata(result, context_contract(row, root[0]))
        _merge_source_metadata(result, row)
    if authoritative is not None:
        _merge_source_metadata(result, authoritative)
    return result


def _normalize_template_groups(
    current_groups: Sequence[Mapping],
    row_map: Mapping[tuple[str, str, str], Mapping],
    branch_contracts: Mapping[tuple[str, str, str], Mapping],
    source_occurrences: Mapping[tuple[str, str, str], Mapping | object] | None = None,
) -> tuple[list[dict], set[tuple[str, str, str]]]:
    """Close duplicate body/branch roots by exact source occurrence.

    Body roots are review-only projections.  They must not compete with a
    formal branch root for the same occurrence.  Every synthetic root must
    carry a complete current occurrence record before it can be compared or
    retained; an incomplete record is an input error, never a reason to drop
    the root.  Distinct occurrences with the same source text remain distinct
    because provenance is the only grouping key used here.
    """

    branch_by_provenance: dict[tuple, tuple[str, str, str]] = {}
    branch_ordinals: dict[tuple[str, str, str], tuple[int, ...]] = {}
    group_by_identity = {
        _identity(item["root"]): item
        for item in current_groups
        if isinstance(item, Mapping) and isinstance(item.get("root"), Mapping)
    }
    for identity, branch in branch_contracts.items():
        branch_metadata = _resolved_source_metadata(
            branch, identity, row_map.get(identity),
            (source_occurrences or {}).get(identity),
        )
        provenance = (
            identity[0], branch_metadata["source_owner"],
            branch_metadata["source_pointer"],
            tuple(branch_metadata["source_window"]),
            branch_metadata["execution_path"],
        )
        ordinal = branch_metadata.get("source_ordinal")
        if not _valid_source_ordinal(ordinal):
            # Older registry projections omitted the ordinal from the branch
            # contract while the current template group still carries it.
            ordinal = _metadata_value(group_by_identity.get(identity), "source_ordinal")
        if not _valid_source_ordinal(ordinal):
            raise ValueError("branch source occurrence ordinal is missing")
        branch_ordinals[identity] = tuple(ordinal)
        previous = branch_by_provenance.get(provenance)
        if previous is not None and previous != identity:
            raise ValueError("duplicate branch roots for exact source occurrence")
        branch_by_provenance[provenance] = identity

    body_by_provenance: dict[tuple, list[tuple[str, str, str]]] = {}
    kept: list[dict] = []
    discarded: set[tuple[str, str, str]] = set()
    for raw in current_groups:
        group = dict(raw)
        root = _identity(group["root"])
        is_synthetic = root[1].endswith((".__template__", _BODY_SUFFIX))
        if not is_synthetic:
            kept.append(group)
            continue
        row = row_map.get(root)
        metadata = (source_occurrences or {}).get(root)
        # A freshly computed occurrence ordinal is stronger than a stale
        # ordinal copied into the current report.  Drop only that one field
        # before merging; contradictory owner/pointer/window/path metadata
        # remains a hard error.
        group_for_resolution = group
        current_ordinal = _metadata_value(metadata, "source_ordinal")
        if _valid_source_ordinal(current_ordinal):
            group_for_resolution = {
                key: value for key, value in group.items()
                if key != "source_ordinal"
            }
        resolved = _resolved_source_metadata(group_for_resolution, root, row, metadata)
        provenance = _source_provenance(resolved, root)
        ordinal = resolved.get("source_ordinal")
        if provenance is None or not _valid_source_ordinal(ordinal):
            # Legacy ordinary template groups can remain as sparse review
            # projections.  Body roots are formal occurrence claims and are
            # excluded when they have no current ordinal proof.
            if root[1].endswith(_BODY_SUFFIX):
                discarded.add(root)
            else:
                kept.append(group)
            continue
        # Persist the repaired occurrence fields in the group consumed by the
        # downstream index.  Empty legacy fields are replaced, while an
        # existing contradictory value has already failed closed above.
        for field in _OCCURRENCE_FIELDS:
            if field in resolved:
                group[field] = list(resolved[field]) if field in (
                    "source_window", "source_ordinal"
                ) else resolved[field]
        branch_root = branch_by_provenance.get(provenance)
        if branch_root is not None:
            # Branch ownership is formal and its members/captures are the
            # only safe runtime projection for this AST occurrence.
            if tuple(ordinal) != branch_ordinals[branch_root]:
                raise ValueError("branch/body source occurrence ordinal disagrees")
            if root == branch_root:
                kept.append(group)
                continue
            discarded.add(root)
            continue
        body_by_provenance.setdefault(provenance, []).append(root)
        kept.append(group)

    # Two body roots claiming one exact occurrence are equally unproven.  Do
    # not select by key, original, or physical position; exclude the whole
    # ambiguous ownership claim.
    ambiguous = {
        identity
        for identities in body_by_provenance.values()
        if len(identities) > 1
        for identity in identities
    }
    if ambiguous:
        raise ValueError("multiple body roots claim one exact source occurrence")
    return kept, discarded


def project_review_artifacts(
    candidate: Path,
    routes: Sequence[str],
    *,
    baseline_root: Path | None = None,
    prior_review_root: Path | None = None,
    prior_template_groups: Path | None = None,
    index_payload: Mapping | None = None,
    source_pointers: Mapping | None = None,
    provenance_by_identity: Mapping[ExactIdentity, RowProvenance] | None = None,
    template_specs: Sequence = (),
    source_documents: Mapping[str, object] | None = None,
    source_qualified_primary: bool = False,
) -> dict:
    """Materialize the sidecar and readable route rows in one producer step.

    Internal AST projection remains available throughout export/migration.
    Incremental publication calls the same boundary with the current sidecar;
    it never relies on undocumented ParaTranz custom JSON fields.
    """
    candidate = Path(candidate)
    routes = tuple(routes)
    physical = {route: _read(candidate / route) for route in routes}
    row_map = {_identity(row, route): row for route, rows in physical.items() for row in rows}
    if sum(map(len, physical.values())) != len(row_map):
        raise ValueError("review presentation requires unique exact physical identities")
    branch_contracts = _branch_registry_contracts(candidate, row_map)
    supplied = {}
    if index_payload is not None:
        validated = validate_review_index(index_payload)
        supplied.update((_identity(item), item) for item in validated["rows"])
    old_index_path = candidate / INDEX_PATH
    if old_index_path.is_file():
        for item in validate_review_index(_read(old_index_path))["rows"]:
            supplied.setdefault(_identity(item), item)
    contracts = {}
    provenance_by_identity = provenance_by_identity or {}
    for identity, row in row_map.items():
        internal = context_contract(row, identity[0])
        if identity in supplied:
            internal.update(supplied[identity])
        provenance = provenance_by_identity.get(identity)
        pointer = (source_pointers or {}).get(identity)
        if pointer and "source_pointer" not in internal:
            internal["source_pointer"] = pointer
        if provenance:
            if provenance.source_pointer is not None:
                internal["source_pointer"] = provenance.source_pointer
            if provenance.window is not None:
                internal["source_window"] = list(provenance.window)
            if provenance.slot_sources:
                internal["slot_sources"] = [
                    {"token": token, "source_pointer": slot_pointer}
                    for token, slot_pointer in provenance.slot_sources
                ]
        if len(internal) > 3:
            contracts[identity] = internal
    for spec in template_specs:
        identity = (spec.relative_path, spec.key, spec.canonical_original)
        if identity not in row_map:
            continue
        item = contracts.setdefault(identity, dict(zip(("relative_path", "key", "original"), identity)))
        item["source_pointer"] = spec.source_pointer
        item["source_expression"] = spec.full_source_sentence
        item["slots"] = [
            {"token": f"⟦{slot.name}:{slot.number:02}⟧",
             "expression": slot.source_expression or slot.representative or "∅"}
            for slot in spec.slots
        ]
        item["slot_sources"] = [
            {"token": f"⟦{slot.name}:{slot.number:02}⟧", "source_pointer": slot.source_pointer}
            for slot in spec.slots
        ]
    for identity, branch in branch_contracts.items():
        item = contracts.setdefault(
            identity,
            dict(zip(("relative_path", "key", "original"), identity)),
        )
        for field in (
            "source_owner", "source_pointer", "source_window", "execution_path",
            "slots", "slot_sources",
        ):
            item[field] = branch[field]
        # Review-index references are route-local by schema; the root row's
        # relative_path supplies the physical file while key+original retain
        # exact occurrence identity inside that file.
        item["members"] = [
            {"key": member["key"], "original": member["original"]}
            for member in branch["members"]
        ]
        for member, slot in zip(branch["members"], branch["slot_sources"]):
            member_identity = _identity(member, identity[0])
            child = contracts.setdefault(member_identity, dict(zip(("relative_path", "key", "original"), member_identity)))
            child.setdefault("source_pointer", slot["source_pointer"])
    groups_path = candidate / "reports/template-groups.json"
    groups_to_write = None
    discarded_group_roots: set[tuple[str, str, str]] = set()
    formal_projection_roots: set[tuple[str, str, str]] = set(branch_contracts)
    if groups_path.is_file():
        groups_payload = _read(groups_path)
        current_groups = groups_payload.get("groups", [])
        if not isinstance(current_groups, list):
            raise ValueError("template groups must be an array")
        original_groups = current_groups

        # Keep one occurrence map at this boundary.  It is assembled from
        # current sidecar/registry metadata first; the group report only fills
        # fields that are absent.  This prevents a stale report ordinal from
        # overriding an ordinal computed by the current exporter.
        source_occurrences: dict[tuple[str, str, str], dict[str, object]] = {}

        # A prior candidate is a pair of reports.  The template-groups report
        # carries ordinal continuity, while its review index carries the
        # occurrence provenance needed to validate that continuity.  Keep
        # these records separate from ``contracts`` so old members/owners do
        # not leak into the current projection; only exact identities and
        # occurrence fields are reused.
        prior_review_occurrences: dict[tuple[str, str, str], dict[str, object]] = {}
        prior_review_rows: dict[tuple[str, str, str], Mapping] = {}
        if prior_review_root is not None:
            prior_root = Path(prior_review_root)
            prior_index_path = (
                prior_root
                if prior_root.name == "review-index.json"
                else prior_root / INDEX_PATH
            )
            if not prior_index_path.is_file():
                raise ValueError(f"prior review index is missing: {prior_index_path}")
            prior_index = validate_review_index(_read(prior_index_path))
            for item in prior_index["rows"]:
                identity = _identity(item)
                if identity not in row_map:
                    continue
                prior_review_rows[identity] = item
                fields = {
                    field: item[field]
                    for field in _OCCURRENCE_FIELDS
                    if field in item
                }
                if fields:
                    prior_review_occurrences[identity] = fields

        def add_occurrence(identity: tuple[str, str, str], record: object, *, fill_only: bool = False) -> None:
            fields = _metadata_fields(record)
            if not fields:
                return
            target = source_occurrences.setdefault(identity, {})
            if fill_only:
                for field, value in fields.items():
                    target.setdefault(field, _canonical_metadata_value(field, value))
            else:
                _merge_source_metadata(target, record)

        for identity, item in prior_review_occurrences.items():
            add_occurrence(identity, item)
        for identity, item in contracts.items():
            add_occurrence(identity, item)
        for identity, item in branch_contracts.items():
            add_occurrence(identity, item)
        for identity, pointer in (source_pointers or {}).items():
            if identity in row_map:
                add_occurrence(identity, pointer)
        for spec in template_specs:
            identity = (spec.relative_path, spec.key, spec.canonical_original)
            if identity in row_map:
                add_occurrence(identity, {"source_pointer": spec.source_pointer})
        for group in current_groups:
            if not isinstance(group, Mapping) or not isinstance(group.get("root"), Mapping):
                raise ValueError("template group root identity is invalid")
            add_occurrence(_identity(group["root"]), group, fill_only=True)

        # A baseline ordinal is usable only for the same exact root and a
        # complete, matching current occurrence record.  A current ordinal is
        # already sufficient and therefore has precedence over baseline data.
        baseline_groups: dict[tuple[str, str, str], Mapping] = {}
        # ``baseline_root`` is the physical route baseline used for readable
        # neighbour context.  It is intentionally never treated as a review
        # artifact source: callers must pass the prior candidate/report
        # explicitly when ordinal continuity is required.
        baseline_groups_path = None
        if prior_template_groups is not None:
            baseline_groups_path = Path(prior_template_groups)
        elif prior_review_root is not None:
            candidate_or_report = Path(prior_review_root)
            baseline_groups_path = (
                candidate_or_report
                if candidate_or_report.name == "template-groups.json"
                else candidate_or_report / "reports/template-groups.json"
            )
        if baseline_groups_path is not None:
            if not baseline_groups_path.is_file():
                raise ValueError(f"prior template groups report is missing: {baseline_groups_path}")
            baseline_payload = _read(baseline_groups_path)
            records = baseline_payload.get("groups", [])
            if not isinstance(records, list):
                raise ValueError("baseline template groups must be an array")
            for record in records:
                if not isinstance(record, Mapping) or not isinstance(record.get("root"), Mapping):
                    raise ValueError("baseline template group root identity is invalid")
                identity = _identity(record["root"])
                if identity in baseline_groups:
                    raise ValueError("duplicate baseline template group root identity")
                baseline_groups[identity] = record
        # Older template-groups reports may contain only the ordinal.  Merge
        # exact prior-index provenance into those baseline records so the
        # continuity check below can still require a complete occurrence.
        for identity, occurrence in prior_review_occurrences.items():
            baseline = baseline_groups.get(identity)
            if baseline is None:
                continue
            merged = dict(baseline)
            for field, value in _metadata_fields(occurrence).items():
                previous = _metadata_value(merged, field)
                if previous is None or (
                    field == "source_ordinal"
                    and not _valid_source_ordinal(previous)
                ):
                    merged[field] = _canonical_metadata_value(field, value)
                elif _canonical_metadata_value(field, previous) != _canonical_metadata_value(field, value):
                    raise ValueError("baseline template group source occurrence metadata disagrees")
            baseline_groups[identity] = merged
        occurrence_fields = ("source_owner", "source_pointer", "source_window", "execution_path")
        for identity, current in tuple(source_occurrences.items()):
            baseline = baseline_groups.get(identity)
            if baseline is None:
                continue
            current_ordinal = current.get("source_ordinal")
            if _valid_source_ordinal(current_ordinal):
                continue
            baseline_ordinal = _metadata_value(baseline, "source_ordinal")
            if not _valid_source_ordinal(baseline_ordinal):
                raise ValueError("baseline template group source ordinal is missing")
            baseline_fields = _metadata_fields(baseline)
            if any(field not in current or field not in baseline_fields for field in occurrence_fields):
                raise ValueError("baseline template group source occurrence metadata is incomplete")
            for field in occurrence_fields:
                left = _canonical_metadata_value(field, current[field])
                right = _canonical_metadata_value(field, baseline_fields[field])
                if left != right:
                    raise ValueError("baseline template group source occurrence metadata disagrees")
            current["source_ordinal"] = list(baseline_ordinal)
        # A branch-flush root can formally own the same source occurrence as
        # an older body root.  The body root is intentionally removed from
        # review ownership by ``_normalize_template_groups``; the split
        # consumer still needs an exact group proof for that physical row.
        # Restore only prior groups whose exact root, current occurrence
        # provenance, and member source pointers all agree.  These records are
        # sidecar proof, never ownership input.
        proof_only_groups: list[dict] = []
        formal_input_groups: list[Mapping] = []
        existing_proof_groups: list[dict] = []
        proof_only_roots: set[tuple[str, str, str]] = set()
        current_group_roots = {
            _identity(group["root"])
            for group in current_groups
            if isinstance(group, Mapping) and isinstance(group.get("root"), Mapping)
        }
        occurrence_fields = (
            "source_owner", "source_pointer", "source_window", "execution_path",
        )
        branch_provenance_roots: dict[tuple[object, ...], tuple[str, str, str]] = {}
        for branch_identity, branch in branch_contracts.items():
            branch_fields = _resolved_source_metadata(
                branch,
                branch_identity,
                row_map.get(branch_identity),
                source_occurrences.get(branch_identity),
            )
            if all(field in branch_fields for field in occurrence_fields):
                provenance = (
                    branch_identity[0],
                    branch_fields["source_owner"],
                    branch_fields["source_pointer"],
                    tuple(branch_fields["source_window"]),
                    branch_fields["execution_path"],
                )
                branch_provenance_roots[provenance] = branch_identity

        for group in current_groups:
            if not isinstance(group, Mapping) or not isinstance(group.get("root"), Mapping):
                raise ValueError("template group root identity is invalid")
            if not group.get("proof_only"):
                formal_input_groups.append(group)
                continue
            identity = _identity(group["root"])
            if identity in proof_only_roots:
                raise ValueError("duplicate proof-only template group root")
            proof_only_roots.add(identity)
            if identity not in row_map:
                raise ValueError("proof-only template group has no current physical root")
            if group.get("members") != []:
                raise ValueError("proof-only template group must not own members")
            proof_of = group.get("proof_of")
            if not isinstance(proof_of, Mapping):
                raise ValueError("proof-only template group owner proof is missing")
            owner_identity = _identity(proof_of)
            if owner_identity not in branch_contracts:
                raise ValueError("proof-only template group owner is not a current branch root")
            if not _valid_source_ordinal(_metadata_value(group, "source_ordinal")):
                raise ValueError("proof-only template group source ordinal is missing")
            current_fields = _metadata_fields(contracts.get(identity))
            if any(field not in current_fields for field in occurrence_fields):
                raise ValueError("proof-only current source occurrence is incomplete")
            proof_provenance = (
                identity[0],
                current_fields["source_owner"],
                current_fields["source_pointer"],
                tuple(current_fields["source_window"]),
                current_fields["execution_path"],
            )
            if branch_provenance_roots.get(proof_provenance) != owner_identity:
                raise ValueError("proof-only template group owner provenance disagrees")
            proof_members = group.get("proof_members")
            if not isinstance(proof_members, list):
                raise ValueError("proof-only template group members are missing")
            member_ids = [_identity(member) for member in proof_members]
            if len(member_ids) != len(set(member_ids)) or any(member not in row_map for member in member_ids):
                raise ValueError("proof-only template group member has no current physical row")
            existing_proof_groups.append(dict(group))
        existing_proof_roots = {
            _identity(group["root"]) for group in existing_proof_groups
        }

        def exact_group_members(group: Mapping) -> list[tuple[str, str, str]]:
            members = group.get("members")
            if not isinstance(members, list):
                raise ValueError("prior template group members are invalid")
            identities = [_identity(member) for member in members]
            if len(identities) != len(set(identities)):
                raise ValueError("prior template group contains duplicate members")
            if any(identity not in row_map for identity in identities):
                raise ValueError("prior template group member has no current physical row")
            return identities

        for identity, baseline in baseline_groups.items():
            if (
                prior_review_root is None
                or identity in current_group_roots
                or identity in existing_proof_roots
                or identity not in row_map
                or not identity[1].endswith(_BODY_SUFFIX)
            ):
                continue
            prior_occurrence = prior_review_occurrences.get(identity)
            prior_index_row = prior_review_rows.get(identity)
            if (
                prior_index_row is None
                or _source_provenance(prior_occurrence or {}, identity) is None
                or not _valid_source_ordinal(_metadata_value(baseline, "source_ordinal"))
            ):
                continue
            current_contract = contracts.get(identity)
            current_fields = _metadata_fields(current_contract)
            if any(field not in current_fields for field in occurrence_fields):
                raise ValueError("prior body proof current source occurrence is incomplete")
            provenance = (
                identity[0],
                current_fields["source_owner"],
                current_fields["source_pointer"],
                tuple(current_fields["source_window"]),
                current_fields["execution_path"],
            )
            branch_root = branch_provenance_roots.get(provenance)
            if branch_root is None:
                continue
            for field in occurrence_fields:
                if _canonical_metadata_value(field, current_fields[field]) != _canonical_metadata_value(
                    field, prior_occurrence[field]
                ):
                    raise ValueError("prior body proof source occurrence metadata disagrees")

            ordinal = _metadata_value(baseline, "source_ordinal")
            if not _valid_source_ordinal(ordinal):
                raise ValueError("prior body proof source ordinal is missing")
            member_ids = exact_group_members(baseline)
            indexed_members = prior_index_row.get("members", [])
            if not isinstance(indexed_members, list):
                raise ValueError("prior body proof review members are invalid")
            indexed_by_identity = {
                (identity[0], member["key"], member["original"]): member
                for member in indexed_members
                if isinstance(member, Mapping)
                and isinstance(member.get("key"), str)
                and isinstance(member.get("original"), str)
            }
            if set(indexed_by_identity) != set(member_ids):
                raise ValueError("prior body proof members disagree with review index")
            for member_identity in member_ids:
                prior_member = indexed_by_identity[member_identity]
                prior_pointer = prior_member.get("source_pointer")
                current_member = contracts.get(member_identity)
                current_pointer = _metadata_value(current_member, "source_pointer")
                if (
                    not isinstance(prior_pointer, str)
                    or not isinstance(current_pointer, str)
                    or prior_pointer != current_pointer
                ):
                    raise ValueError("prior body proof member source pointer disagrees")

            proof = dict(baseline)
            proof["root"] = {
                "relative_path": identity[0],
                "key": identity[1],
                "original": identity[2],
            }
            proof_members = [
                {
                    "relative_path": member_identity[0],
                    "key": member_identity[1],
                    "original": member_identity[2],
                }
                for member_identity in member_ids
            ]
            # ``members`` remains empty so this proof-only record cannot tie
            # a review-only tail row to early active leaves and make the whole
            # route one unsplittable atomic block.  Keep the complete exact
            # prior membership and formal owner in explicit proof fields.
            proof["members"] = []
            proof["proof_members"] = proof_members
            proof["proof_of"] = {
                "relative_path": branch_root[0],
                "key": branch_root[1],
                "original": branch_root[2],
            }
            for field in occurrence_fields:
                value = current_fields[field]
                proof[field] = list(value) if field == "source_window" else value
            proof["source_ordinal"] = list(ordinal)
            proof["proof_only"] = True
            proof_only_groups.append(proof)

        formal_groups, discarded_group_roots = _normalize_template_groups(
            formal_input_groups, row_map, branch_contracts, source_occurrences
        )
        current_groups = [*formal_groups, *existing_proof_groups, *proof_only_groups]
        formal_projection_roots.update(
            _identity(group["root"])
            for group in formal_groups
        )
        groups_payload["groups"] = current_groups
        seen_branch_roots: set[tuple[str, str, str]] = set()
        for group in formal_groups:
            root = _identity(group["root"])
            branch = branch_contracts.get(root)
            if branch is None:
                proof = provenance_by_identity.get(root)
                if proof is not None and proof.owner_key == root[1]:
                    group["members"] = [dict(zip(("relative_path", "key", "original"), member))
                                        for member in proof.members]
                continue
            seen_branch_roots.add(root)
            group["members"] = [dict(member) for member in branch["members"]]
            for field in (
                "source_owner", "source_pointer", "source_window", "execution_path",
                "source_ordinal", "source_inventory_sha256",
            ):
                group[field] = branch[field]
        if seen_branch_roots != set(branch_contracts):
            raise ValueError("formal branch root has no current template group")
        if branch_contracts or current_groups != original_groups:
            groups_to_write = groups_payload
        current_roots = {_identity(group["root"]) for group in formal_groups}
        # Current groups replace the relations for their roots, including a
        # sparse unresolved group. Stale sidecar ownership cannot survive it.
        for identity, contract in contracts.items():
            if "owners" in contract:
                had_owners = bool(contract["owners"])
                contract["owners"] = [ref for ref in contract["owners"]
                                      if _identity(ref, identity[0]) not in current_roots
                                      and _identity(ref, identity[0]) not in discarded_group_roots]
                # Explicit empty differs from missing in the typed protocol.
                # Preserve it on re-entry, but still remove a nonempty stale
                # ownership claim that the current groups have revoked.
                if had_owners and not contract["owners"]:
                    contract.pop("owners")
            if identity in discarded_group_roots:
                contract.pop("members", None)
        for group in formal_groups:
            root = _identity(group["root"])
            if root not in row_map:
                raise ValueError("review group has no exact physical root")
            item = contracts.setdefault(root, dict(zip(("relative_path", "key", "original"), root)))
            members = [_identity(ref) for ref in group["members"] if _identity(ref) != root]
            if not members:
                # A group without resolved members must not create an empty
                # ownership contract that disables legacy leaf reconstruction.
                item.pop("members", None)
                continue
            current_members = {_identity(ref, root[0]): ref for ref in item.get("members", [])}
            item["members"] = []
            for member in members:
                if member not in row_map or member[0] != root[0]:
                    raise ValueError("review group member is missing or crosses routes")
                ref = current_members.get(member, {"key": member[1], "original": member[2]})
                item["members"].append(ref)
                child = contracts.setdefault(member, dict(zip(("relative_path", "key", "original"), member)))
                owners = child.setdefault("owners", [])
                if not any(_identity(owner, member[0]) == root for owner in owners):
                    owners.append({"key": root[1], "original": root[2]})
    provenance_roots = {
        root: provenance for root, provenance in provenance_by_identity.items()
        if root in row_map and root not in discarded_group_roots and root not in formal_projection_roots
        and provenance.owner_key == root[1]
    }
    formal_projection_roots.update(provenance_roots)
    for child_identity, child in contracts.items():
        if "owners" in child:
            child["owners"] = [ref for ref in child["owners"] if _identity(ref, child_identity[0]) not in provenance_roots]
    for root, provenance in provenance_roots.items():
        item = contracts.setdefault(root, dict(zip(("relative_path", "key", "original"), root)))
        item.pop("members", None)
        for member in provenance.members:
            if member not in row_map or member[0] != root[0]:
                raise ValueError("review provenance member has no current physical row in the same route")
            item.setdefault("members", []).append({"key": member[1], "original": member[2]})
            child = contracts.setdefault(member, dict(zip(("relative_path", "key", "original"), member)))
            child.setdefault("owners", []).append({"key": root[1], "original": root[2]})
    # Relations use the actual surviving occurrence universe. Old reports may
    # include carriers retired by this run; they cannot remain visible members.
    for identity, item in contracts.items():
        for field in ("members", "owners"):
            if field in item:
                item[field] = [ref for ref in item[field] if _identity(ref, identity[0]) in row_map]
    strict_projection_routes = {
        identity[0] for identity in formal_projection_roots
    }
    if source_documents is not None:
        for identity, item in contracts.items():
            token_names = provenance_by_identity.get(identity, RowProvenance()).slot_names
            definitions = {slot["token"]: slot["expression"] for slot in item.get("slots", ())}
            tokens = token_names or _TOKEN.findall(identity[2])
            if tokens and (not item.get("slot_sources") or any(
                not (value := definitions.get(token)) or _remove_cjk_payload(value) != value
                for token in tokens
            )):
                _restore_source_slots(item, row_map[identity], source_documents, token_names)
    formal_owners = _formal_row_owners(
        physical, contracts, formal_projection_roots, source_pointers,
        provenance_by_identity=provenance_by_identity,
    )
    if source_documents is not None:
        # SourceFacts captures actual AST positions independently of members and owners.
        from packages.packager.core import ImportValidationError, _document_for, resolve_pointer
        from .source_facts import analyze_source_facts
        facts = {owner: analyze_source_facts(document, document_id=owner, relative_path=owner)
                 for owner, document in source_documents.items()}
        # The publication registry omits native document bindings. Use the
        # current source registry, then close its virtual document hash against
        # the loaded AST; an owner alias is never inferred from its spelling.
        registry_path = Path(__file__).resolve().parents[2] / "config/paratranz-registry.json"
        registry = _read(registry_path) if registry_path.is_file() else {}
        registry_entries = {}
        for entry in registry.get("entries", []):
            if not isinstance(entry, Mapping) or not isinstance(entry.get("original_sentinel"), Mapping):
                continue
            identity = (entry.get("translation_file"), entry.get("key"), entry["original_sentinel"].get("value"))
            if all(isinstance(value, str) for value in identity):
                registry_entries.setdefault(identity, []).append(entry)
        document_hashes = {owner: hashlib.sha256(json.dumps(document, ensure_ascii=False,
            separators=(",", ":"), allow_nan=False).encode("utf-8")).hexdigest()
            for owner, document in source_documents.items()}
        for identity, pointer in (source_pointers or {}).items():
            if identity not in row_map or not isinstance(pointer, str):
                continue
            item = contracts.get(identity, {})
            previous_literal = item.get("source_literal", {})
            proved_owners = {owner for owner in (item.get("source_owner"),
                                                previous_literal.get("source_owner")) if owner}
            if previous_literal.get("source_owner") in source_documents:
                item.pop("source_literal", None)
            matches = []
            for owner, document in source_documents.items():
                if proved_owners and proved_owners != {owner}:
                    continue
                try:
                    value = resolve_pointer(document, pointer)
                except (KeyError, ValueError, IndexError, TypeError):
                    continue
                if isinstance(value, str) and value == identity[2]:
                    matches.append((owner, value))
            entries = registry_entries.get(identity, [])
            if entries:
                matches = []
                if len(entries) != 1:
                    continue
                entry = entries[0]
                documents = [doc for doc in registry.get("documents", []) if isinstance(doc, Mapping)
                             and doc.get("id") == entry.get("document")]
                if len(documents) != 1 or entry.get("json_pointer") != pointer:
                    continue
                document = documents[0]
                try:
                    native = _document_for(identity[0])
                except ImportValidationError:
                    continue
                if (entry.get("document") != native.id or document.get("container") != native.container
                        or document.get("relative_path") != native.relative_path
                        or document.get("adapter") != native.adapter
                        or document.get("derived_main") != native.derived_main
                        or document.get("derived_inkcontent") != native.derived_inkcontent
                        or entry["original_sentinel"].get("type") != "string"
                        or entry["original_sentinel"].get("utf8_sha256") != hashlib.sha256(identity[2].encode("utf-8")).hexdigest()):
                    continue
                owners = [owner for owner, digest in document_hashes.items()
                          if digest == document.get("source_sha256")]
                if native.id in owners:
                    owners = [native.id]
                if len(owners) != 1:
                    continue
                owner = owners[0]
                if any(proved_owner not in (owner, native.id) for proved_owner in proved_owners):
                    continue
                try:
                    value = resolve_pointer(source_documents[owner], pointer)
                except (KeyError, ValueError, IndexError, TypeError):
                    continue
                if isinstance(value, str) and value == identity[2]:
                    matches = [(owner, value)]
            if len(matches) == 1:
                owner, value = matches[0]
                item = contracts.setdefault(identity, dict(zip(("relative_path", "key", "original"), identity)))
                item["source_owner"] = owner
                item["source_pointer"] = pointer
                item["source_literal"] = {"source_owner": owner, "source_pointer": pointer,
                    "source_fingerprint": facts[owner].source_fingerprint, "source_node": value}
        for item in contracts.values():
            owner = item.get("source_owner")
            owner = {"s1-reference": "s1", "s2-reference": "s2"}.get(owner, owner)
            if owner not in source_documents:
                # Partial re-entry keeps existing source-only evidence, not fresh admission.
                continue
            item.pop("source_slots", None)
            evidence = []
            parent, window = item.get("source_pointer", ""), item.get("source_window")
            for slot in item.get("slot_sources", []):
                pointer = slot["source_pointer"]
                if not parent or not pointer.startswith(parent.rstrip("/") + "/"):
                    continue
                relative = pointer[len(parent.rstrip("/")) + 1:].split("/", 1)[0]
                if window and (not relative.isdigit() or not window[0] <= int(relative) < window[1]):
                    continue
                try:
                    # Editorial AST evidence does not admit an unsafe ancestor into runtime facts.
                    node = resolve_pointer(source_documents[owner], pointer)
                except (KeyError, ValueError, IndexError, TypeError):
                    continue
                proof = {"token": slot["token"], "source_pointer": pointer,
                         "source_owner": owner, "source_fingerprint": facts[owner].source_fingerprint,
                         "source_node": node}
                declarations = [declaration for declaration in item.get("source_statement_effects", [])
                                if declaration.get("token") == slot["token"]
                                and declaration.get("source_pointer") == pointer]
                if declarations:
                    if len(declarations) != 1:
                        raise ValueError("source statement slot requires one exact declaration")
                    declaration = declarations[0]
                    # Preserve original statement provenance; fresh native admission stays with the writer.
                    proof.update({field: declaration[field] for field in
                                  ("invocation_kind", "wrapper_pointer", "source_node_sha256")})
                evidence.append(proof)
            if evidence:
                item["source_slots"] = evidence
    index = validate_review_index({"schema": SCHEMA, "rows": [
        contracts[identity] for identity in row_map if identity in contracts
    ]})
    report = {"schema": "sorcery-review-presentation/v1", "index": INDEX_PATH,
              "indexed_rows": len(index["rows"]), "physical_rows": len(row_map),
              "changed_context_rows": 0, "routes": len(routes)}
    if source_qualified_primary:
        from packages.packager.core import TranslationRow, _snapshot_digest

        for route, rows in physical.items():
            qualified = []
            for row in rows:
                identity = _identity(row, route)
                item = contracts.get(identity, {})
                owners = formal_owners.get(identity, ()) if route in strict_projection_routes else None
                lines = [translator_context(row, contract=item, owners=owners, include_slots=False)]
                lines.extend(line for line in (row.get("context") or "").splitlines() if _RAW_METADATA.match(line))
                for header, field in _FIELDS.items():
                    if field == "source_ordinal" or field not in item:
                        continue
                    if field in ("members", "owners") and (
                        identity in formal_projection_roots or identity in formal_owners
                    ):
                        continue
                    value = item[field]
                    lines.append(header + ": " + (json.dumps(value, ensure_ascii=False) if not isinstance(value, str) else value))
                if "slots" in item:
                    lines.append("Slots:")
                    lines.extend(slot["token"] + " = " + slot["expression"] for slot in item["slots"])
                context = "\n".join(lines)
                report["changed_context_rows"] += row.get("context") != context
                qualified.append({**row, "context": context})
            _write(candidate / route, qualified)
        if groups_to_write is not None:
            _write(groups_path, groups_to_write)
        _write(candidate / INDEX_PATH, index)
        primary_rows = [TranslationRow(route, row["key"], row["original"], row.get("translation", ""),
                                      row.get("stage", 0), row.get("context"))
                        for route in routes for row in _read(candidate / route)]
        report.update(primary_contract="source-qualified-raw/v1",
                      primary_canonical_sha256=_snapshot_digest(primary_rows, tuple(sorted(routes))),
                      primary_route_sha256={route: hashlib.sha256((candidate / route).read_bytes()).hexdigest() for route in routes})
        return report

    fallback = {}
    if baseline_root is not None:
        for route in routes:
            path = Path(baseline_root) / route
            if path.is_file():
                fallback.update((_identity(row, route), row.get("context") or "") for row in _read(path))
    changed_rows = 0
    changed_routes = []
    for route, rows in physical.items():
        changed = False
        for row in rows:
            identity = _identity(row, route)
            old = fallback.get(identity, "")
            item = contracts.get(identity, {})
            if not any(line.startswith(("上文：", "上文:")) for line in old.splitlines()):
                member_contexts = [fallback.get(_identity(ref, route), "") for ref in item.get("members", [])]
                before = next((line for ctx in member_contexts for line in ctx.splitlines()
                               if line.startswith(("上文：", "上文:"))), "上文：")
                after = next((line for ctx in reversed(member_contexts) for line in ctx.splitlines()
                               if line.startswith(("下文：", "下文:"))), "下文：")
                old = old + "\n" + before + "\n" + after
            owners = formal_owners.get(identity, ()) if route in strict_projection_routes else None
            context = translator_context(row, fallback_context=old, contract=item, owners=owners)
            if row.get("context") != context:
                row["context"] = context
                changed_rows += 1
                changed = True
        if changed:
            changed_routes.append(route)
    if groups_to_write is not None:
        _write(groups_path, groups_to_write)
    for route in changed_routes:
        _write(candidate / route, physical[route])
    _write(candidate / INDEX_PATH, index)
    report["changed_context_rows"] = changed_rows
    return report
