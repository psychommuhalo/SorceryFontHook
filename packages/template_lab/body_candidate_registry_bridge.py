"""Authoritative bridge from source body candidates to registry routes.

This module is intentionally source/registry only.  It never trusts the
candidate's body text or relative path; routes are resolved through registry
JSON-pointer closure and reuse requires a complete, independently re-proved
source record.
"""
from __future__ import annotations

import re
from pathlib import PurePosixPath
from collections.abc import Mapping, Sequence
from copy import deepcopy
from dataclasses import dataclass

from .body_boundary_templates import BodyTemplateCandidate, BodyWindowIdentity, canonical_identity_record
from .body_candidate_graph import BodyCandidateGraph, BodyCandidateRecord
from packages.packager.core import TranslationRow
from packages.packager.primitives import _canonical_sha256 as _sha, _pointer_tokens, _sha_text, canonical_json, child_pointer, resolve_pointer
from packages.packager.structured_templates import canonical_structure_fingerprint

_HEX64 = re.compile(r"[0-9a-f]{64}\Z")


def _get(value: object, name: str, default: object = None) -> object:
    if isinstance(value, Mapping):
        return value.get(name, default)
    return getattr(value, name, default)


def _identity_key(identity: BodyWindowIdentity | tuple) -> tuple[str, str, tuple[int, int], str]:
    if isinstance(identity, BodyWindowIdentity):
        return identity.document_id, identity.source_pointer, tuple(identity.window), identity.execution_path
    if isinstance(identity, tuple) and len(identity) == 4:
        document, pointer, window, execution = identity
        if isinstance(window, list):
            window = tuple(window)
        if isinstance(document, str) and isinstance(pointer, str) and isinstance(window, tuple) and len(window) == 2 and isinstance(execution, str):
            return document, pointer, window, execution
    raise TypeError("identity must be BodyWindowIdentity or canonical identity tuple")


canonical_identity_key = _identity_key


class _IdentityMap(dict):
    """A dict keyed by canonical tuples while accepting identity objects."""

    def __getitem__(self, key: object) -> object:
        return super().__getitem__(_identity_key(key))

    def get(self, key: object, default: object = None) -> object:
        try:
            return super().get(_identity_key(key), default)
        except TypeError:
            return default


def _pointer_ancestor(ancestor: str, pointer: str) -> bool:
    return ancestor == pointer or (ancestor == "" and pointer.startswith("/")) or pointer.startswith(ancestor + "/")


def _route_name(value: str) -> str:
    """Return an already validated full, POSIX relative translation path."""
    if not isinstance(value, str) or not value or "\\" in value:
        raise ValueError("translation_file must be a POSIX relative path")
    path = PurePosixPath(value)
    if path.is_absolute() or "/" not in value or any(part in {"", ".", ".."} for part in value.split("/")):
        raise ValueError("translation_file must be a normalized relative path")
    if path.as_posix() != value:
        raise ValueError("translation_file is not canonical POSIX path")
    return value


def _review_only_route(candidate: BodyTemplateCandidate, registry: Mapping[str, object]) -> str | None:
    """Resolve the canonical route for a source-only review root.

    Review roots are intentionally absent from the runtime registry: they do
    not have a JSON-pointer target or a proven runtime layout.  They still
    need a ParaTranz file when the body review bundle is assembled.  The
    source document owner and the exact source namespace select that file
    using the same fixed route split as the UTF-8 regeneration path.  This is
    not a wording/key match; an ambiguous or missing route remains unresolved.
    """
    if not isinstance(candidate, BodyTemplateCandidate):
        return None
    if (
        candidate.publication != "review-only"
        or candidate.source_only is not True
        or candidate.runtime_runnable is not False
    ):
        return None
    pointer = candidate.identity.source_pointer
    if not pointer.startswith(("/buildingBlocks/", "/stitches/")):
        return None
    raw_paths = registry.get("translation_paths")
    if not isinstance(raw_paths, Sequence) or isinstance(raw_paths, (str, bytes, bytearray)):
        return None
    try:
        paths = tuple(_route_name(path) for path in raw_paths)
    except (TypeError, ValueError):
        return None
    owner_prefix = f"Sorcery{candidate.owner[-1]}/"
    owner_routes = tuple(
        path
        for path in paths
        if path.startswith(owner_prefix)
        and "/FightScenes/" not in path
        and "/inventory_" not in path
    )
    if pointer.startswith("/buildingBlocks/"):
        candidates = tuple(path for path in owner_routes if path.endswith("_trans.json.json"))
    else:
        candidates = tuple(path for path in owner_routes if path.endswith("_Localization.csv.json"))
    # Sorcery2 keeps both stitch and BuildingBlock content in its single
    # canonical story route (Sorcery2/Sorcery2.csv.json), whereas Sorcery1
    # has separate *_Localization and *_trans routes above.  Accept that
    # route only when the owner namespace itself proves it is unique.
    if not candidates and len(owner_routes) == 1:
        candidates = owner_routes
    return candidates[0] if len(candidates) == 1 else None


def _review_only_route_entry(candidate: BodyTemplateCandidate, registry: Mapping[str, object]) -> Mapping[str, object] | None:
    path = _review_only_route(candidate, registry)
    if path is None:
        return None
    return {
        "translation_file": path,
        "key": candidate.key,
        "json_pointer": candidate.identity.source_pointer,
        "original_sentinel": {"type": "string", "value": candidate.original},
        "_match": "review-only-route",
    }


def _owner_from_document(document: object) -> str | None:
    if not isinstance(document, str):
        return None
    if document == "s1" or document.startswith("s1-"):
        return "s1"
    if document == "s2" or document.startswith("s2-"):
        return "s2"
    if document == "common" or document.startswith("common-"):
        return "common"
    return None


def _owner_from_route(route: object) -> str | None:
    if not isinstance(route, str):
        return None
    if route.startswith("Sorcery1/"):
        return "s1"
    if route.startswith("Sorcery2/"):
        return "s2"
    if route.startswith("common/"):
        return "common"
    return None


def _document_fingerprints(registry: Mapping[str, object]) -> dict[str, str]:
    raw_documents = registry.get("documents", ())
    if isinstance(raw_documents, Mapping):
        raw_documents = tuple(raw_documents.values())
    if not isinstance(raw_documents, Sequence) or isinstance(raw_documents, (str, bytes, bytearray)):
        raise ValueError("registry documents are malformed")
    result: dict[str, str] = {}
    for document in raw_documents:
        if not isinstance(document, Mapping):
            raise ValueError("registry document is malformed")
        document_id = document.get("id")
        fingerprint = document.get("source_sha256")
        if document_id is None and fingerprint is None:
            continue
        if not isinstance(document_id, str) or not document_id:
            raise ValueError("registry document id is malformed")
        if not isinstance(fingerprint, str) or not _HEX64.fullmatch(fingerprint):
            raise ValueError("registry document source_sha256 is malformed")
        prior = result.get(document_id)
        if prior is not None and prior != fingerprint:
            raise ValueError("registry document fingerprint conflict")
        result[document_id] = fingerprint
    return result


def _validate_fingerprint_bindings(
    registry: Mapping[str, object],
    entries: Sequence[Mapping[str, object]],
    candidates: Sequence[BodyCandidateRecord],
    source_tree_sha256: str | None,
) -> None:
    """Validate metadata bindings before any route projection is emitted.

    The registry already carries the source document digest alongside each
    layout entry and in its document table.  Compare those declarations and
    route/document owners directly; do not inspect candidate wording, keys, or
    re-walk the source document to manufacture a second identity.
    """
    candidate_trees = {record.candidate.source_tree_sha256 for record in candidates}
    if any(not isinstance(value, str) or not _HEX64.fullmatch(value) or value == "0" * 64 for value in candidate_trees):
        raise ValueError("source tree fingerprint binding mismatch")
    if len(candidate_trees) > 1:
        raise ValueError("source tree fingerprint binding mismatch")
    candidate_tree = next(iter(candidate_trees), None)
    if source_tree_sha256 is not None and candidate_tree is not None and candidate_tree != source_tree_sha256:
        raise ValueError("source tree fingerprint binding mismatch")
    registry_tree = registry.get("source_tree_sha256")
    if registry_tree is not None:
        if not isinstance(registry_tree, str) or not _HEX64.fullmatch(registry_tree) or registry_tree == "0" * 64:
            raise ValueError("registry source tree fingerprint is malformed")
        expected_tree = source_tree_sha256 or candidate_tree
        if expected_tree is None or registry_tree != expected_tree:
            raise ValueError("source tree fingerprint binding mismatch")

    document_fingerprints = _document_fingerprints(registry)
    for entry in entries:
        route = _route_name(str(entry["translation_file"]))
        document = entry["document"]
        route_owner = _owner_from_route(route)
        document_owner = _owner_from_document(document)
        if route_owner is not None and document_owner is not None and route_owner != document_owner:
            raise ValueError("route/document owner mismatch")
        declared = entry.get("source_document_sha256")
        if declared is None:
            continue
        if not isinstance(declared, str) or not _HEX64.fullmatch(declared):
            raise ValueError("source document fingerprint is malformed")
        expected = document_fingerprints.get(str(document))
        if expected is None or expected != declared:
            raise ValueError("source document fingerprint mismatch")

    for record in candidates:
        candidate = record.candidate
        candidate_route_owner = _owner_from_route(candidate.relative_path)
        if candidate_route_owner is not None and candidate_route_owner != candidate.owner:
            raise ValueError("route/document owner mismatch")


def _entries(registry: object) -> tuple[Mapping[str, object], ...]:
    if not isinstance(registry, Mapping):
        raise ValueError("registry must be a mapping")
    raw_paths = registry.get("translation_paths")
    if not isinstance(raw_paths, Sequence) or isinstance(raw_paths, (str, bytes, bytearray)):
        raise ValueError("registry translation_paths is malformed")
    allowlist = tuple(_route_name(path) for path in raw_paths)
    if len(allowlist) != len(set(allowlist)):
        raise ValueError("registry translation_paths contain duplicates")
    result: list[Mapping[str, object]] = []
    for field in ("entries", "template_owned"):
        raw = registry.get(field, ())
        if isinstance(raw, Mapping):
            raw = tuple(raw.values())
        if not isinstance(raw, Sequence) or isinstance(raw, (str, bytes, bytearray)):
            raise ValueError(f"registry {field} is malformed")
        for item in raw:
            if not isinstance(item, Mapping):
                raise ValueError("registry entry is malformed")
            result.append(item)
    # Exact duplicate identities are harmless only when records are identical.
    by_exact: dict[tuple[str, str, str], Mapping[str, object]] = {}
    for item in result:
        path, key = item.get("translation_file"), item.get("key")
        sentinel = item.get("original_sentinel")
        original = sentinel.get("value") if isinstance(sentinel, Mapping) else None
        pointer, document = item.get("json_pointer"), item.get("document")
        if not all(isinstance(x, str) for x in (path, key, original, pointer, document)):
            raise ValueError("registry entry has incomplete authoritative identity")
        canonical_path = _route_name(path)
        if canonical_path not in allowlist:
            raise ValueError("registry entry translation_file is outside translation_paths")
        exact = (path, key, original)
        prior = by_exact.get(exact)
        if prior is not None and dict(prior) != dict(item):
            raise ValueError("ambiguous registry exact identity")
        by_exact[exact] = item
    return tuple(by_exact.values())


def _entry_indexes(entries: Sequence[Mapping[str, object]]) -> tuple[dict[tuple[object, str], tuple[Mapping[str, object], ...]], dict[tuple[object, str], tuple[Mapping[str, object], ...]]]:
    """Index exact pointers and descendant closures for linear-time lookups."""
    exact: dict[tuple[object, str], list[Mapping[str, object]]] = {}
    descendants: dict[tuple[object, str], list[Mapping[str, object]]] = {}
    for entry in entries:
        document, pointer = entry["document"], str(entry["json_pointer"])
        exact.setdefault((document, pointer), []).append(entry)
        prefixes = pointer.split("/")
        for index in range(1, len(prefixes)):
            prefix = "/" + "/".join(prefixes[1 : index + 1])
            descendants.setdefault((document, prefix), []).append(entry)
    return ({key: tuple(value) for key, value in exact.items()}, {key: tuple(value) for key, value in descendants.items()})


def _closure_entries(document: str, pointer: str, exact: Mapping[tuple[object, str], tuple[Mapping[str, object], ...]], descendants: Mapping[tuple[object, str], tuple[Mapping[str, object], ...]]) -> list[Mapping[str, object]]:
    result: list[Mapping[str, object]] = []
    seen: set[tuple[object, str, str]] = set()
    parts = pointer.split("/")
    for index in range(1, len(parts) + 1):
        prefix = "/".join(parts[:index])
        for entry in exact.get((document, prefix), ()):
            marker = (entry["translation_file"], entry["key"], str(entry["json_pointer"]))
            if marker not in seen:
                seen.add(marker)
                result.append(entry)
    for entry in descendants.get((document, pointer), ()):
        marker = (entry["translation_file"], entry["key"], str(entry["json_pointer"]))
        if marker not in seen:
            seen.add(marker)
            result.append(entry)
    return result


def _source_only_opaque_candidate(candidate: BodyTemplateCandidate) -> bool:
    """Return whether *candidate* is an explicitly reviewed opaque BB draft.

    Pure BuildingBlock definitions also enter the bridge through the
    ``building-block`` source stream.  Only the structured-template opaque
    form may borrow a route from the called definition, and it must retain the
    frozen source-only publication flags.  The slot behaviour is source AST
    metadata produced by ``discover_templates``; it is not parsed from a
    translated/final sentence.
    """
    if (
        candidate.boundary_kind != "building-block-definition"
        or candidate.category != "definition"
        or candidate.evidence_scope != "source-only"
        or candidate.source_only is not True
        or candidate.publication != "review-only"
        or candidate.runtime_probe_evidence_bound is not False
        or candidate.runtime_publication_claim is not False
        or candidate.runtime_runnable is not False
        or candidate.emitted is not False
    ):
        return False
    return any(
        isinstance(slot.behavior, str) and slot.behavior.startswith("buildingBlock:")
        for slot in candidate.slots
    )


def _opaque_target_entries(
    candidate: BodyTemplateCandidate,
    slot: object,
    joined_documents: Mapping[str, object],
    exact_index: Mapping[tuple[object, str], tuple[Mapping[str, object], ...]],
    descendant_index: Mapping[tuple[object, str], tuple[Mapping[str, object], ...]],
) -> list[Mapping[str, object]]:
    """Map an opaque invocation slot through its exact called definition.

    Legacy registries contain the leaves of ``CapNth`` (and similar
    definitions), but no registry row for a newly exposed opaque enclosing
    skeleton.  The invocation itself is nevertheless an exact source pointer
    and target.  Resolve that pointer in the authoritative source and use the
    called definition's existing route only as evidence for the review row.

    Returned entries are deliberately marked as bridge-only.  They cannot
    become template-owned rows or runtime layout targets because they do not
    carry concat-layout reproof metadata.
    """
    if not _source_only_opaque_candidate(candidate):
        return []
    target = _opaque_slot_target(candidate, slot, joined_documents)
    if target is None:
        return []
    identity = candidate.identity
    document = joined_documents[identity.document_id]
    pointer = getattr(slot, "absolute_pointer", None)
    if not isinstance(pointer, str):
        return []
    definition_pointer = child_pointer("/buildingBlocks", target)
    target_entries: list[Mapping[str, object]] = []
    for document_id in (identity.document_id, f"{identity.document_id}-reference"):
        target_entries.extend(
            _closure_entries(document_id, definition_pointer, exact_index, descendant_index)
        )
    if not target_entries:
        return []
    # An opaque invocation has no direct legacy row at its invocation pointer.
    # Preserve exact source pointer/target in the local evidence while using
    # the called definition's row identity solely to select its authoritative
    # translation path.
    result: list[Mapping[str, object]] = []
    for entry in target_entries:
        enriched = dict(entry)
        enriched["_match"] = "opaque-target-definition"
        enriched["_opaque_source_pointer"] = pointer
        enriched["_opaque_target"] = target
        result.append(enriched)
    return result


def _opaque_slot_target(
    candidate: BodyTemplateCandidate,
    slot: object,
    joined_documents: Mapping[str, object],
) -> str | None:
    """Return the source-proven target for one opaque invocation slot."""

    identity = candidate.identity
    document = joined_documents.get(identity.document_id)
    pointer = getattr(slot, "absolute_pointer", None)
    if not isinstance(document, Mapping) or not isinstance(pointer, str):
        return None
    try:
        invocation = resolve_pointer(document, pointer)
    except (TypeError, ValueError, KeyError, IndexError):
        return None
    if (
        not isinstance(invocation, Mapping)
        or set(invocation) not in ({"buildingBlock"}, {"buildingBlock", "params"})
        or not isinstance(invocation.get("buildingBlock"), str)
    ):
        return None
    target = invocation["buildingBlock"]
    blocks = document.get("buildingBlocks")
    if not isinstance(blocks, Mapping) or target not in blocks:
        return None
    expected_behaviour = f"buildingBlock: {target}"
    return target if getattr(slot, "behavior", None) == expected_behaviour else None


def _joined_source_list(joined_documents: Mapping[str, object], identity: BodyWindowIdentity) -> list[object]:
    if identity.document_id not in joined_documents:
        raise ValueError(f"missing authoritative document: {identity.document_id}")
    value: object = joined_documents[identity.document_id]
    for token in _pointer_tokens(identity.source_pointer):
        if isinstance(value, Mapping):
            if token not in value:
                raise ValueError("stale source pointer")
            value = value[token]
        elif isinstance(value, Sequence) and not isinstance(value, (str, bytes, bytearray)) and token.isdigit():
            index = int(token)
            if index >= len(value):
                raise ValueError("stale source pointer")
            value = value[index]
        else:
            raise ValueError("stale source pointer")
    if not isinstance(value, list):
        raise ValueError("source pointer must resolve to list")
    return value


def _joined_value(joined_documents: Mapping[str, object], identity: BodyWindowIdentity) -> tuple[object, ...]:
    value = _joined_source_list(joined_documents, identity)
    start, end = identity.window
    if end > len(value):
        raise ValueError("stale source window")
    return tuple(deepcopy(value[start:end]))


@dataclass(frozen=True)
class BodyRouteAttribution:
    identity: BodyWindowIdentity
    relative_path: str | None
    slots: tuple[Mapping[str, object], ...]
    status: str

    def to_record(self) -> dict[str, object]:
        return {
            "identity": canonical_identity_record(self.identity),
            "relative_path": self.relative_path,
            "slots": deepcopy([dict(slot) for slot in self.slots]),
            "status": self.status,
        }

    @property
    def slot_evidence(self) -> tuple[Mapping[str, object], ...]:
        return self.slots


@dataclass(frozen=True)
class BodyReuseDecision:
    identity: BodyWindowIdentity
    decision: str
    baseline_row: TranslationRow | None = None
    provenance: Mapping[str, object] = None  # type: ignore[assignment]

    def __post_init__(self) -> None:
        if self.decision not in {"append", "reuse", "unresolved"}:
            raise ValueError("decision must be append, reuse, or unresolved")
        if self.provenance is None:
            object.__setattr__(self, "provenance", {})

    def to_record(self) -> dict[str, object]:
        row = self.baseline_row
        return {
            "identity": canonical_identity_record(self.identity),
            "decision": self.decision,
            "baseline_row": (deepcopy({"relative_path": row.relative_path, "key": row.key, "original": row.original, "translation": row.translation, "stage": row.stage, "context": row.context}) if row is not None else None),
            "provenance": deepcopy(dict(self.provenance)),
        }


@dataclass(frozen=True)
class BodyCandidateRegistryBridge:
    route_by_identity: Mapping[tuple, BodyRouteAttribution]
    reuse_by_identity: Mapping[tuple, BodyReuseDecision]
    summary: Mapping[str, object]

    @property
    def summaries(self) -> Mapping[str, object]:
        return self.summary

    def to_report(self) -> dict[str, object]:
        routes = [self.route_by_identity[key].to_record() for key in sorted(self.route_by_identity)]
        reuse = [self.reuse_by_identity[key].to_record() for key in sorted(self.reuse_by_identity)]
        return {"schema_version": 1, "summary": deepcopy(dict(self.summary)), "routes": routes, "reuse": reuse}

    def to_json(self) -> str:
        """Serialize the report with stable UTF-8 JSON formatting.

        ``to_report`` is the structured API; this is the single text
        serialization API.  The old ``canonical_*`` aliases exposed several
        equivalent spellings and a report hash that had no bridge consumer.
        The bridge is not a publication artifact, so callers should retain
        the report itself when they need to inspect or write it.
        """
        return canonical_json(self.to_report())


def _baseline_rows(rows: object) -> tuple[TranslationRow, ...]:
    if rows is None:
        return ()
    if hasattr(rows, "rows"):
        rows = getattr(rows, "rows")
    if isinstance(rows, Mapping):
        rows = tuple(rows.values())
    if not isinstance(rows, Sequence) or isinstance(rows, (str, bytes, bytearray)):
        raise ValueError("baseline rows are malformed")
    result = []
    for row in rows:
        if not isinstance(row, TranslationRow):
            raise ValueError("baseline row must be TranslationRow")
        result.append(row)
    if len({row.exact_identity for row in result}) != len(result):
        raise ValueError("baseline rows contain duplicate exact identities")
    return tuple(result)


def _baseline_row_fields_valid(row: TranslationRow) -> bool:
    """Validate the immutable output row carried by a reuse decision.

    ``TranslationRow`` is a small protocol dataclass and intentionally does
    not enforce runtime types in its constructor.  Reuse therefore performs
    the strict check at the bridge boundary, while append rows are always
    synthesized with canonical stage zero by the renderer.
    """
    return (
        isinstance(row.relative_path, str)
        and bool(row.relative_path)
        and isinstance(row.key, str)
        and bool(row.key)
        and isinstance(row.original, str)
        and bool(row.original)
        and isinstance(row.translation, str)
        and type(row.stage) is int
        and row.stage >= 0
        and (row.context is None or isinstance(row.context, str))
    )


def build_body_candidate_registry_bridge(
    graph: BodyCandidateGraph,
    registry: Mapping[str, object],
    joined_documents: Mapping[str, object] | None = None,
    baseline_rows: object = (),
    *,
    source_tree_sha256: str | None = None,
) -> BodyCandidateRegistryBridge:
    """Resolve every graph candidate through authoritative registry pointers."""
    if not isinstance(graph, BodyCandidateGraph):
        raise ValueError("graph must be BodyCandidateGraph")
    entries = _entries(registry)
    _validate_fingerprint_bindings(registry, entries, graph.records, source_tree_sha256)
    exact_index, descendant_index = _entry_indexes(entries)
    rows = _baseline_rows(baseline_rows)
    row_by_exact = {row.exact_identity: row for row in rows}
    if joined_documents is None:
        joined_documents = {}
    if not isinstance(joined_documents, Mapping):
        raise ValueError("joined_documents must be a mapping")
    if source_tree_sha256 is not None and (not isinstance(source_tree_sha256, str) or not _HEX64.fullmatch(source_tree_sha256) or source_tree_sha256 == "0" * 64):
        raise ValueError("source_tree_sha256 must be a SHA-256 digest")
    routes = _IdentityMap()
    reuse = _IdentityMap()
    for record in graph.records:
        candidate = record.candidate
        identity = candidate.identity
        review_route_entry = _review_only_route_entry(candidate, registry)
        slot_records: list[dict[str, object]] = []
        route_entries: list[Mapping[str, object]] = []
        for slot in candidate.slots:
            matches = []
            for document_id in (identity.document_id, f"{identity.document_id}-reference"):
                matches.extend(_closure_entries(document_id, slot.absolute_pointer, exact_index, descendant_index))
            if not matches:
                # A source-only opaque skeleton owns an exact invocation slot,
                # while the legacy registry owns the called definition's
                # leaves.  Bridge that one slot through the exact source
                # invocation/target pair; ordinary runtime candidates remain
                # subject to the existing registry closure.
                matches.extend(
                    _opaque_target_entries(
                        candidate,
                        slot,
                        joined_documents,
                        exact_index,
                        descendant_index,
                    )
                )
            if (
                not matches
                and review_route_entry is not None
                and (
                    not slot.behavior.startswith("buildingBlock:")
                    or _opaque_slot_target(candidate, slot, joined_documents) is not None
                )
            ):
                # A review-only root has no runtime registry row.  Its route
                # is nevertheless deterministic from the source namespace;
                # after each BB invocation slot itself has been proven against
                # source, this remains valid even when the legacy definition
                # leaf was retired.  It can append to the review file without
                # making a runtime/reuse claim.
                # Ordinary cycle/condition slots in the same mixed skeleton
                # are not BB invocations and must not be rejected by a
                # candidate-wide opaque check.
                matches = [review_route_entry]
            if matches:
                exact = [entry for entry in matches if entry["json_pointer"] == slot.absolute_pointer]
                exact_authoritative = [entry for entry in exact if isinstance(entry.get("source_fingerprint"), str) or isinstance(entry.get("captures"), list)]
                authoritative = [entry for entry in matches if isinstance(entry.get("source_fingerprint"), str) or isinstance(entry.get("captures"), list)]
                if exact_authoritative:
                    matches = exact_authoritative
                elif authoritative:
                    matches = authoritative
                elif exact:
                    matches = exact
                else:
                    longest = max(len(str(entry["json_pointer"])) for entry in matches)
                    matches = [entry for entry in matches if len(str(entry["json_pointer"])) == longest]
            evidence = [{"translation_file": e["translation_file"], "key": e["key"], "json_pointer": e["json_pointer"], "match": e.get("_match") if e.get("_match") is not None else ("exact" if e["json_pointer"] == slot.absolute_pointer else ("descendant" if _pointer_ancestor(slot.absolute_pointer, str(e["json_pointer"])) else "ancestor")), **({"source_pointer": e["_opaque_source_pointer"], "target": e["_opaque_target"]} if e.get("_match") == "opaque-target-definition" else {})} for e in matches]
            match_routes = {_route_name(str(e["translation_file"])) for e in matches}
            slot_status = "mapped" if matches and len(match_routes) == 1 else ("ambiguous" if matches else "unresolved")
            slot_records.append({"number": slot.number, "pointer": slot.absolute_pointer, "matches": evidence, "status": slot_status})
            if slot_status != "mapped":
                continue
            route_entries.extend(matches)
        paths = {_route_name(str(entry["translation_file"])) for entry in route_entries}
        status = "mapped" if len(slot_records) == len(candidate.slots) and all(s["status"] == "mapped" for s in slot_records) and len(paths) == 1 else ("ambiguous" if any(s["status"] == "ambiguous" for s in slot_records) or len(paths) > 1 else "unresolved")
        route = next(iter(paths)) if status == "mapped" else None
        attribution = BodyRouteAttribution(identity, route, tuple(slot_records), status)
        routes[_identity_key(identity)] = attribution
        decision = "unresolved"
        baseline: TranslationRow | None = None
        provenance: dict[str, object] = {"route_status": status}
        if status == "mapped":
            anchor = route_entries[0]
            unique_entries = []
            seen_entries = set()
            for entry in route_entries:
                key = (entry["translation_file"], entry["key"], entry["original_sentinel"]["value"], entry["json_pointer"])
                if key not in seen_entries:
                    unique_entries.append(entry)
                    seen_entries.add(key)
            proof_entries = _template_reproof_entries(record, candidate, unique_entries)
            has_reproof_metadata = bool(proof_entries)
            if has_reproof_metadata:
                unique_entries = proof_entries
                anchor = proof_entries[0]
            if has_reproof_metadata:
                exact = (str(anchor["translation_file"]), str(anchor["key"]), str(anchor["original_sentinel"]["value"]))
                baseline = row_by_exact.get(exact)
                provenance["baseline_exact_identity"] = list(exact)
                provenance["legacy_row_exact_triple"] = list(exact)
            baseline_exact_ok = baseline is not None and tuple(provenance.get("baseline_exact_identity", ())) == baseline.exact_identity
            baseline_fields_ok = baseline is not None and _baseline_row_fields_valid(baseline)
            if baseline_exact_ok and baseline_fields_ok and _can_reuse(record, candidate, unique_entries, joined_documents, source_tree_sha256, provenance):
                provenance["baseline_exact_row"] = {
                    "relative_path": baseline.relative_path,
                    "key": baseline.key,
                    "original": baseline.original,
                    "translation": baseline.translation,
                    "stage": baseline.stage,
                    "context": baseline.context,
                }
                decision = "reuse"
            elif baseline is None:
                decision = "append"
                provenance["reason"] = "baseline-exact-row-missing" if has_reproof_metadata else "no-authoritative-reproof-entry"
            else:
                decision = "unresolved"
                provenance["reason"] = "baseline-row-invalid" if not baseline_fields_ok else "reproof-not-qualified"
        reuse[_identity_key(identity)] = BodyReuseDecision(identity, decision, baseline, provenance)
    summary = {
        "candidates": len(routes),
        "registry_entries": len(entries),
        "registry_completeness_verified": all(item.status == "mapped" for item in routes.values()),
        "route_mapped": sum(item.status == "mapped" for item in routes.values()),
        "route_unresolved": sum(item.status != "mapped" for item in routes.values()),
        "reuse": sum(item.decision == "reuse" for item in reuse.values()),
        "append": sum(item.decision == "append" for item in reuse.values()),
        "unresolved": sum(item.decision == "unresolved" for item in reuse.values()),
        "route_distribution": {path: sum(item.relative_path == path for item in routes.values()) for path in sorted({item.relative_path for item in routes.values() if item.relative_path is not None})},
    }
    # Route and reuse evidence are occurrence-local.  An unrelated barrier
    # remains reported as unresolved, but it must not invalidate a separate
    # source-only review root that has its own canonical route proof.
    return BodyCandidateRegistryBridge(routes, reuse, summary)


def _template_reproof_entries(record: BodyCandidateRecord, candidate: BodyTemplateCandidate, entries: Sequence[Mapping[str, object]]) -> list[Mapping[str, object]]:
    """Return only registry rows that own a reusable body template.

    Legacy leaf rows may carry captures or fingerprints for routing purposes,
    but they are not template anchors.  A reusable anchor must advertise one
    of the layout target kinds and point at this candidate's exact source
    window (branch rows also freeze the exact window bounds).
    """
    if record.source_kind not in {"static", "conditional", "building-block", "branch"}:
        return []
    result: list[Mapping[str, object]] = []
    for entry in entries:
        target_kind = entry.get("target_kind")
        if target_kind not in {"concat-layout", "branch-flush-layout"}:
            continue
        if target_kind == "branch-flush-layout":
            if entry.get("source_pointer") != candidate.identity.source_pointer:
                continue
            raw_window = entry.get("window")
            if not isinstance(raw_window, (tuple, list)) or tuple(raw_window) != candidate.identity.window:
                continue
        elif entry.get("json_pointer") != candidate.identity.source_pointer:
            continue
        if not isinstance(entry.get("source_fingerprint"), str) or not isinstance(entry.get("captures"), list):
            continue
        result.append(entry)
    return result


def _can_reuse(record: BodyCandidateRecord, candidate: BodyTemplateCandidate, route_entries: Sequence[Mapping[str, object]], joined: Mapping[str, object], source_tree_sha256: str | None, provenance: dict[str, object]) -> bool:
    if record.source_kind not in {"static", "conditional", "building-block", "branch"}:
        return False
    if source_tree_sha256 is None:
        return False
    expected_tree = source_tree_sha256
    if candidate.source_tree_sha256 != expected_tree:
        return False
    provenance["source_tree_sha256"] = expected_tree
    if not joined:
        return False
    try:
        source_list = _joined_source_list(joined, candidate.identity)
        window = _joined_value(joined, candidate.identity)
    except ValueError:
        return False
    from .static_body_coverage import _execution_path

    source_document = joined.get(candidate.identity.document_id)
    if source_document is None:
        source_document = joined.get(f"{candidate.identity.document_id}-reference")
    try:
        source_execution = _execution_path(source_document, candidate.identity.source_pointer)
    except (ValueError, TypeError):
        return False
    if candidate.identity.execution_path != source_execution:
        return False
    provenance["source_execution_path"] = source_execution
    # Generalized conditional discovery can be the richer view of the same
    # ordinary full-list layout.  Reuse depends on the exact current source
    # window/fingerprint/captures, not on which classifier named it first.
    if record.source_kind in {"static", "conditional", "building-block"} and (
        candidate.identity.window[0] != 0
        or candidate.identity.window[1] != len(source_list)
    ):
        return False
    window_sha = _sha(list(window))
    structure = canonical_structure_fingerprint(list(window))
    if window_sha != candidate.window_sha256 or candidate.source_fingerprint != structure:
        return False
    provenance["window_sha256"] = window_sha
    provenance["window_structure_fingerprint"] = structure
    adapter_values = [entry.get("source_fingerprint") for entry in route_entries]
    if not adapter_values or any(not isinstance(value, str) for value in adapter_values):
        return False
    adapter_fp = _sha_text(f"adapter-v2:{structure}")
    if all(value == adapter_fp for value in adapter_values):
        provenance["adapter_v2_fingerprint"] = adapter_fp
    elif all(value == structure for value in adapter_values) and all(entry.get("target_kind") == "branch-flush-layout" for entry in route_entries):
        # Branch-flush registry rows predate the adapter-v2 wrapper but carry
        # the same canonical structure digest; retain an explicit proof.
        provenance["adapter_v2_fingerprint"] = adapter_fp
        provenance["registry_fingerprint"] = structure
        provenance["registry_fingerprint_algorithm"] = "plain-branch-structure"
    else:
        return False
    captures = []
    for entry in route_entries:
        raw = entry.get("captures")
        if isinstance(raw, list):
            captures.extend(raw)
    if captures:
        if any(not isinstance(item, Mapping) for item in captures):
            return False
        for item in captures:
            raw_slot = item.get("slot")
            if raw_slot is not None and (type(raw_slot) is not int or raw_slot <= 0):
                # Literal captures may omit a slot; every other slot must be strict.
                if item.get("kind") != "literal":
                    return False
        ordered = sorted(captures, key=lambda item: item.get("slot", 0) if type(item.get("slot")) is int else 0)
        expected = [slot.number for slot in candidate.slots]
        slot_items = [item for item in ordered if type(item.get("slot")) is int]
        actual = [int(item.get("slot", 0)) for item in slot_items]
        if actual != expected:
            return False
        expected_paths = [slot.absolute_pointer for slot in candidate.slots]
        actual_paths = []
        for item in slot_items:
            path = item.get("runtime_path", item.get("path"))
            if not isinstance(path, str):
                return False
            for prefix in (f"{candidate.identity.document_id}-reference", candidate.identity.document_id):
                if path.startswith(prefix):
                    path = path[len(prefix):]
                    break
            if not path.startswith("/"):
                path = "/" + path
            actual_paths.append(path)
        if actual_paths != expected_paths:
            return False
        normalized_captures: list[dict[str, object]] = []
        for item in ordered:
            normalized = deepcopy(dict(item))
            path = normalized.get("runtime_path", normalized.get("path"))
            if isinstance(path, str):
                for prefix in (f"{candidate.identity.document_id}-reference/", f"{candidate.identity.document_id}/"):
                    if path.startswith(prefix):
                        normalized["runtime_path"] = f"{candidate.identity.document_id}/{path[len(prefix):]}"
                        break
            normalized_captures.append(normalized)
        provenance["captures"] = normalized_captures
    else:
        return False
    provenance["slot_order"] = [slot.number for slot in candidate.slots]
    provenance["registry_entries"] = [{"translation_file": e["translation_file"], "key": e["key"], "json_pointer": e["json_pointer"]} for e in route_entries]
    return True


__all__ = ("BodyRouteAttribution", "BodyReuseDecision", "BodyCandidateRegistryBridge", "build_body_candidate_registry_bridge", "canonical_identity_key")
