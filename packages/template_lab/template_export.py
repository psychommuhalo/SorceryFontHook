"""Strict translation snapshots and non-mutating structured-template export."""

from __future__ import annotations

from packages.packager.source_order import (
    _ResolvedRow,
    _resolve_rows,
    _classify_targets,
)
from packages.packager.template_contracts import (
    _BODY_TOKEN,
    _body_parse_tokens,
    _body_canonical_pointer,
    _body_root_source_window,
)

import hashlib
import json
import re
from bisect import bisect_left
from collections import Counter
from dataclasses import asdict, dataclass, field, replace
from functools import lru_cache
from pathlib import Path
from types import MappingProxyType, SimpleNamespace
from typing import Any, Callable, Mapping, Sequence

from .body_boundary_templates import BodyTemplateCandidate, BodyWindowIdentity, canonical_identity_record, source_member_pointers
from .body_candidate_graph import BodyCandidateGraph, build_body_candidate_graph
from .building_block_body_coverage import BuildingBlockBodyCoverage
from .conditional_body_coverage import ConditionalBodyCoverage
from .review_context import RowProvenance
from .static_body_coverage import BodyTemplateDiscovery
from packages.packager.branch_bindings import (
    BranchFlushLeafBinding,
    _BRANCH_FLUSH_FILES,
    _is_branch_flush_literal,
    _is_branch_flush_template_key,
    _terminal_branch_paths,
    branch_flush_layout_id,
    branch_flush_leaf_bindings,
    branch_flush_template_key,
    branch_flush_template_original,
)

from .physical_identity_sequence import _source_presentation_members, project_physical_identity_components

from packages.packager.story_routes import AUTHORITATIVE_TRANSLATION_PATHS, _body_review_route_for_candidate

from packages.packager.core import (
    ImportValidationError,
    TranslationRow,
    TranslationSnapshot,
    _is_synthetic_template_key,
    _document_for,
    _indexed_stitch_names,
    _l_number,
    _read_source_document,
    _read_json,
    _resolve_row,
    _snapshot_digest,
    _translation_snapshot,
    canonical_pointer,
    effective_text_stage,
    load_translation_snapshot,
    resolve_pointer,
)
from packages.packager.structured_templates import (
    SlotSpec,
    TemplateSpec,
    close_source_template_parent_selection,
    discover_templates,
    render_template_row,
    template_spec_allows_publication,
)
from packages.packager.branch_flush import (
    BranchFlushAudit,
    BranchFlushWindow,
    audit_branch_flush,
    branch_flush_template,
    load_story_documents,
    reprove_branch_flush_window,
)
from packages.packager.structured_templates import contextual_visible_token_name
from .context_sanitize import sanitize_context
from packages.packager.render_inventory import (
    LayoutPublication,
    RenderInventory,
    RenderInventoryInputs,
    RenderRoute,
    build_final_render_inventory,
    backend_evidence_for_layout,
)
from packages.packager.review_only import review_only_entry_for_row
from .fixed_literal_ownership import (
    FixedLiteralClaim,
    FixedLiteralOwnershipPlan,
    FixedLiteralSegment,
    captured_source_token_witness,
    plan_from_assignments,
)
from packages.packager.template_contracts import validate_no_template_fixed_literal_rows
from packages.packager.source_order import (
    _pointer_sort_key,
    source_occurrence_ordinal,
    source_pointer_ordinal,
    source_window_ordinal,
)
from packages.packager.primitives import SourceDocumentDigestCache, _canonical_sha256, _pointer_tokens, child_pointer


_PRIORITY_REASON = "english-determiner-or-possession-with-multiple-dynamics"
_TEMPLATE_TOKEN = re.compile(r"⟦[^⟦⟧]*⟧")
_SOURCE_POINTER_CONTEXT = re.compile(
    r"^\s*Source pointer\s*[:：]\s*(?P<pointer>[^\r\n]+?)\s*$",
    re.IGNORECASE | re.MULTILINE,
)
_COMPLETE_SENTENCE_CONTEXT = re.compile(
    r"^完整句子：(?P<sentence>.*?)(?=\r?\n[ \t]*"
    r"(?:上文|下文|包含叶子|Slots|"
    r"Source(?:[ \t]+[^\r\n:：]*)?|"
    r"Template[ \t]+(?:members|owners|slot[ \t]+sources)|"
    r"Parent[ \t]+template|所属模板|所属槽位)\s*[:：]|\Z)",
    re.IGNORECASE | re.MULTILINE | re.DOTALL,
)


def _template_markers_are_well_formed(text: str) -> bool:
    """Return whether every reserved template delimiter belongs to one token.

    The token counter used by publication closure intentionally ignores text
    it cannot recognize.  A trailing ``⟦`` (or an unmatched ``⟧``) could
    therefore leave the counter unchanged while still producing malformed
    runtime text.  Keep this check deliberately small and independent of the
    declared slot set: declaration/identity checks remain the responsibility
    of the token counter and compiler.
    """

    if not isinstance(text, str):
        return False
    offset = 0
    for match in _TEMPLATE_TOKEN.finditer(text):
        outside = text[offset : match.start()]
        if "⟦" in outside or "⟧" in outside:
            return False
        offset = match.end()
    tail = text[offset:]
    return "⟦" not in tail and "⟧" not in tail


@dataclass(frozen=True)
class MigrationClassification:
    kind: str
    relative_path: str
    key: str
    original: str
    detail: str = ""


@dataclass(frozen=True)
class RemovedLegacyLiteral:
    """Audit record for a fixed legacy leaf absorbed by a template row."""

    relative_path: str
    key: str
    original: str
    translation: str
    stage: int
    template_relative_path: str
    template_key: str
    template_original: str
    template_translation: str
    template_stage: int
    evidence: str


def _removed_legacy_literal(
    carrier: TranslationRow,
    template_row: TranslationRow,
    evidence: str,
) -> RemovedLegacyLiteral:
    """Build one retirement audit record from the two exact rows involved."""

    return RemovedLegacyLiteral(
        carrier.relative_path,
        carrier.key,
        carrier.original,
        carrier.translation,
        carrier.stage,
        template_row.relative_path,
        template_row.key,
        template_row.original,
        template_row.translation,
        template_row.stage,
        evidence,
    )


@dataclass(frozen=True)
class PriorityCandidate:
    relative_path: str
    source_pointer: str
    matched_terms: tuple[str, ...]
    direct_dynamic_nodes: int
    key: str | None = None
    original: str | None = None
    layout_id: str | None = None
    publication_group: str | None = None
    stage: int | None = None
    exclusion_reason: str | None = None

    def report_record(self) -> dict[str, object]:
        record: dict[str, object] = {
            "relative_path": self.relative_path,
            "source_pointer": self.source_pointer,
            "reason": _PRIORITY_REASON,
            "matched_terms": list(self.matched_terms),
            "direct_dynamic_nodes": self.direct_dynamic_nodes,
        }
        if self.layout_id is None:
            record["exclusion_reason"] = self.exclusion_reason
            return record
        record.update(
            {
                "key": self.key,
                "original": self.original,
                "layout_id": self.layout_id,
                "publication_group": self.publication_group,
                "stage": self.stage,
            }
        )
        return record


@dataclass(frozen=True)
class OrderingAuditMember:
    slot_number: int
    kind: str
    relative_path: str
    key: str
    original: str
    row_number: int


@dataclass(frozen=True)
class OrderingAuditRecord:
    template_kind: str
    layout_id: str | None
    relative_path: str
    key: str
    original: str
    translation: str
    stage: int
    row_number: int
    token_order: tuple[int, ...]
    order_source: str
    direct_members: tuple[OrderingAuditMember, ...]


@dataclass(frozen=True)
class OrderingResidualRecord:
    layout_id: str
    relative_path: str
    key: str
    original: str
    source_pointer: str
    row_number: int


@dataclass(frozen=True)
class TemplateExportResult:
    input_snapshot: TranslationSnapshot
    output_snapshot: TranslationSnapshot
    template_specs: tuple[TemplateSpec, ...]
    migrations: tuple[MigrationClassification, ...]
    priority_candidates: tuple[PriorityCandidate, ...]
    active_leaf_targets: int
    shadowed_aliases: tuple[TranslationRow, ...]
    render_inventory: RenderInventory
    layout_publications: tuple[LayoutPublication, ...] = ()
    branch_flush_rows: tuple[TranslationRow, ...] = ()
    render_inventory_inputs: "RenderInventoryInputs | None" = None
    removed_legacy_literals: tuple[RemovedLegacyLiteral, ...] = ()
    review_only_rows: tuple[TranslationRow, ...] = ()
    ordering_audits: tuple[OrderingAuditRecord, ...] = ()
    ordering_residuals: tuple[OrderingResidualRecord, ...] = ()
    ordering_physical_verified: bool = False
    # Formal source-AST ownership claims used to decide whether direct fixed
    # carriers may be removed.  Consumers must use this plan rather than
    # reconstructing ownership from translated text or key prefixes.
    fixed_literal_ownership: FixedLiteralOwnershipPlan | None = None
    # The body writer binds source occurrences to their exact materialized
    # row identities.  Preserve that closed route projection for downstream
    # writers; reconstructing it from output rows would reintroduce a second
    # ordering authority.
    body_sequence_by_relative: Mapping[
        str,
        tuple[
            tuple[tuple[str, str, str], ...],
            tuple[tuple[tuple[str, str, str], ...], ...],
        ],
    ] = field(default_factory=lambda: MappingProxyType({}))
    physical_rows: tuple[TranslationRow, ...] = ()
    row_provenance: Mapping[tuple[str, str, str], RowProvenance] = field(default_factory=dict)
    source_documents_by_route: Mapping[str, object] = field(default_factory=dict)
    author_frames: Mapping[tuple[str, str, str], tuple[TranslationRow, ...]] = field(default_factory=dict)
    # Same-result current graph projection for retired v1 branch scaffolds.
    # A source fragment may be absorbed by a larger review parent; downstream
    # proof writers must not reconstruct its old physical identity or window.
    branch_review_projections: Mapping[str, tuple[tuple[str, str, str], Mapping[str, object]]] = field(default_factory=dict)

    @property
    def publication_snapshot(self) -> TranslationSnapshot:
        """Keep runtime carriers until their absorbing template is publishable.

        Review rows may absorb fixed text for translator presentation, but
        cannot replace that text in a game runtime layout. Restore only exact
        input rows named by the exporter's removal evidence in this view.
        """
        review = {row.exact_identity for row in self.review_only_rows}
        inputs = {row.exact_identity: row for row in self.input_snapshot.rows}
        rows = {row.exact_identity: row for row in self.output_snapshot.rows}
        for removed in self.removed_legacy_literals:
            owner = (removed.template_relative_path, removed.template_key, removed.template_original)
            if owner not in review:
                continue
            identity = (removed.relative_path, removed.key, removed.original)
            if identity in rows:
                continue
            original = inputs.get(identity)
            if original is None or (original.translation, original.stage) != (removed.translation, removed.stage):
                raise ImportValidationError(f"runtime carrier differs from export input: {identity!r}")
            rows[identity] = original
        ordered = tuple(rows[key] for key in sorted(rows))
        paths = self.output_snapshot.relative_paths
        return TranslationSnapshot(ordered, paths, _snapshot_digest(ordered, paths))

    @property
    def migration_counts(self) -> dict[str, int]:
        counts = Counter(item.kind for item in self.migrations)
        return dict(sorted(counts.items()))

    @property
    def legacy_leaf_rows(self) -> int:
        return sum(
            not _is_synthetic_template_key(row.key)
            for row in self.input_snapshot.rows
        )

    @property
    def physical_files(self) -> int:
        return len(self.input_snapshot.relative_paths)

    @property
    def priority_pool_report(self) -> dict[str, object]:
        registered = [
            item.report_record()
            for item in self.priority_candidates
            if item.layout_id is not None
        ]
        audit_only = [
            item.report_record()
            for item in self.priority_candidates
            if item.layout_id is None
        ]
        stages = Counter(
            item.stage
            for item in self.priority_candidates
            if item.stage is not None
        )
        return {
            "schema": "sorcery-localization-priority-pool/v1",
            "total_candidates": len(self.priority_candidates),
            "exported_registered_candidates": len(registered),
            "audit_only_candidates": len(audit_only),
            "stage_distribution": [
                {"stage": stage, "candidates": stages[stage]}
                for stage in sorted(stages)
            ],
            "registered": registered,
            "audit_only": audit_only,
        }


def _branch_flush_context_sentence(window: object) -> str:
    def branch_order(branch: str) -> tuple[int, ...]:
        return tuple(
            0 if part == "then" else 1 if part == "otherwise" else 2
            for part in branch.split("/")[1:]
        )

    alternatives: list[str] = []
    for branch in sorted(_terminal_branch_paths(window.branch_paths), key=branch_order):
        sentence = "".join(
            leaf.text
            for leaf in window.leaves
            if branch == leaf.branch or branch.startswith(leaf.branch + "/")
        )
        if sentence not in alternatives:
            alternatives.append(sentence)
    if not alternatives:
        raise ImportValidationError("branch-flush window has no human-readable sentence")
    return alternatives[0] if len(alternatives) == 1 else "{" + "|".join(alternatives) + "}"


def render_branch_flush_template_rows(
    audit: BranchFlushAudit,
    leaf_rows: Mapping[tuple[str, str], TranslationRow],
    *,
    existing_template_rows: Mapping[tuple[str, str, str], TranslationRow] | None = None,
    absorbed_leaf_owners: Mapping[tuple[str, str], TranslationRow] | None = None,
    source_documents: Mapping[str, object] | None = None,
) -> tuple[TranslationRow, ...]:
    """Render rows, reusing exact review templates with source-proven absorption.

    Absorbed strings are not reconstructed as translation carriers. Their
    surviving branch template is review-only: its runtime leaf closure is no
    longer available, even though its source window and sentinel still match.
    """

    rendered: list[TranslationRow] = []
    for window in audit.accepted:
        relative = _BRANCH_FLUSH_FILES.get(window.document)
        if relative is None:
            raise ImportValidationError(
                f"branch-flush document has no translation route: {window.document}"
            )
        bindings = branch_flush_leaf_bindings(window)
        exact = (relative, branch_flush_template_key(window), branch_flush_template_original(window))
        existing = (existing_template_rows or {}).get(exact)
        lines = ["完整句子：", _branch_flush_context_sentence(window), "包含叶子："]
        for binding in bindings:
            if binding.kind == "literal":
                continue
            row = leaf_rows.get((window.document, binding.path))
            if row is None:
                owner = (absorbed_leaf_owners or {}).get((window.document, binding.path))
                if existing is None or existing.exact_identity != exact or owner is None:
                    raise ImportValidationError(
                        f"branch-flush translation leaf is missing: {window.document}{binding.path}"
                    )
            lines.append(f"{binding.token} = {binding.text}")
        context = "\n".join(lines)
        if source_documents is not None:
            context = _branch_flush_provenance_context(
                window, bindings, leaf_rows, absorbed_leaf_owners or {},
                source_documents, context, existing,
            )
        rendered.append(
            TranslationRow(
                relative_path=relative,
                key=branch_flush_template_key(window),
                original=branch_flush_template_original(window),
                translation="",
                stage=0,
                context=context,
            )
        )
    return tuple(rendered)


def _branch_flush_provenance_context(
    window: object,
    bindings: Sequence[BranchFlushLeafBinding],
    leaf_rows: Mapping[tuple[str, str], TranslationRow],
    absorbed_leaf_owners: Mapping[tuple[str, str], TranslationRow],
    source_documents: Mapping[str, object],
    base_context: str,
    existing: TranslationRow | None,
) -> str:
    """Persist current AST provenance without inventing missing row members."""
    from packages.packager.branch_flush import classify_branch_flush_window
    from .static_body_coverage import _execution_path

    document = source_documents.get(window.document)
    try:
        current = classify_branch_flush_window(document, window.source_pointer, window.window)
        execution = _execution_path(document, window.source_pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError) as exc:
        raise ImportValidationError("branch-flush context has no current source proof") from exc
    if any(getattr(current, field) != getattr(window, field) for field in (
        "source_fingerprint", "leaves", "branch_paths", "tail_diverts", "branch_tail_diverts",
    )):
        raise ImportValidationError("branch-flush context source proof differs from current AST")
    missing = {(window.document, binding.path) for binding in bindings
        if binding.kind == "slot" and (window.document, binding.path) not in leaf_rows}
    if missing:
        candidate_owners = {owner.exact_identity: owner
            for identity, owner in absorbed_leaf_owners.items() if identity in missing}
        proven_owners = _branch_flush_absorbed_leaf_owners(
            BranchFlushAudit((window,), ()), leaf_rows, tuple(candidate_owners.values()),
            source_documents,
        )
        if set(proven_owners) != missing or any(
            proven_owners[identity] != absorbed_leaf_owners.get(identity) for identity in missing
        ):
            raise ImportValidationError("branch-flush absorbed context owner proof differs from current AST")
    slot_sources = []
    members = []
    absorbed = []
    for binding in bindings:
        if binding.kind != "slot":
            continue
        slot_sources.append({"token": binding.token, "source_pointer": binding.path})
        member = leaf_rows.get((window.document, binding.path))
        if member is not None:
            if member.relative_path != _BRANCH_FLUSH_FILES.get(window.document) or member.original != binding.text:
                raise ImportValidationError("branch-flush context leaf differs from current source binding")
            members.append({"token": binding.token, "key": member.key,
                "original": member.original, "source_pointer": binding.path})
            continue
        owner = absorbed_leaf_owners.get((window.document, binding.path))
        identity = _body_root_source_window(owner) if owner is not None else None
        if owner is None or identity is None:
            raise ImportValidationError("branch-flush absorbed context owner proof is missing")
        absorbed.append({"token": binding.token, "source_pointer": binding.path,
            "owner_identity": list(owner.exact_identity), "owner_source_pointer": identity[1],
            "owner_source_window": list(identity[2]), "owner_execution_path": identity[3]})
    lines = [base_context,
        f"Source owner: {window.document}", f"Source pointer: {window.source_pointer}",
        f"Source window: [{window.window[0]}, {window.window[1]}]",
        f"Source execution path: {execution}", f"Source fingerprint: {window.source_fingerprint}",
        "Template slot sources: " + json.dumps(slot_sources, ensure_ascii=False),
        # Branch captures are a separate frontier from body/concat members.
        # The generic body membership refresher must not erase or replace
        # their exact leaf-only provenance.
        "Branch leaf members: " + json.dumps(members, ensure_ascii=False)]
    if absorbed:
        lines.extend([
            "Branch absorbed leaf owners: " + json.dumps(absorbed, ensure_ascii=False),
            "Review-only status: source-only; publication_rows=0; runtime_artifacts=0; runtime_runnable=false",
        ])
    generated = "\n".join(lines)
    # Preserve custom context verbatim while replacing only this renderer's
    # recognizable generated prefix. A separate tail makes repeated export
    # stable and prevents recursively duplicating old generated sections.
    previous = existing.context if existing is not None else ""
    marker = "\n\nBranch custom context:\n"
    if not previous or previous in (base_context, generated):
        return generated
    if previous.startswith(generated + marker):
        custom = previous[len(generated + marker):]
    elif previous.startswith(base_context + "\n"):
        custom = previous[len(base_context) + 1:]
        # A previous generated prefix can have stale membership/provenance
        # even when its exact branch identity still matches. Refresh those
        # fields instead of nesting them inside custom translator notes.
        generated_labels = (
            "Source owner:", "Source pointer:", "Source window:",
            "Source execution path:", "Source fingerprint:",
            "Template slot sources:", "Branch leaf members:",
            "Branch absorbed leaf owners:", "Review-only status:",
        )
        while custom.startswith(generated_labels):
            _line, separator, custom = custom.partition("\n")
            if not separator:
                custom = ""
        if custom.startswith(marker.lstrip("\n")):
            custom = custom[len(marker.lstrip("\n")):]
        elif custom.startswith("\n" + marker.lstrip("\n")):
            custom = custom[len("\n" + marker.lstrip("\n")):]
    else:
        custom = previous
    return generated + marker + custom if custom else generated


def _branch_flush_absorbed_leaf_owners(
    audit: BranchFlushAudit,
    leaf_rows: Mapping[tuple[str, str], TranslationRow],
    body_rows: Sequence[TranslationRow],
    source_documents: Mapping[str, object],
) -> dict[tuple[str, str], TranslationRow]:
    """Prove missing direct strings against current body-window owners.

    Key decoding supplies only occurrence identity. Source skeleton and
    token binding are reproved by the existing ownership helper. An owner
    must fit wholly inside its branch window; wording, historical context,
    and another route's translation never authorize a missing leaf.
    """
    from packages.packager.branch_flush import classify_branch_flush_window
    from .fixed_literal_ownership import prove_template_token_binding

    missing_by_window = []
    for window in audit.accepted:
        missing = tuple(
            binding for binding in branch_flush_leaf_bindings(window)
            if binding.kind == "slot" and (window.document, binding.path) not in leaf_rows
        )
        if missing:
            missing_by_window.append((window, missing))
    if not missing_by_window:
        return {}

    roots_by_fixed: dict[tuple[str, str], list[TranslationRow]] = {}
    document_digest_cache = SourceDocumentDigestCache()
    needed_documents = {window.document for window, _ in missing_by_window}
    for root in body_rows:
        identity = _body_root_source_window(root)
        if identity is None or identity[0] not in needed_documents:
            continue
        owner, pointer, source_window, _execution = identity
        document = source_documents.get(owner)
        if document is None:
            continue
        try:
            source = resolve_pointer(document, pointer)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            continue
        if not isinstance(source, list) or source_window[1] > len(source):
            continue
        proven, _reason = prove_template_token_binding(
            root, source_window=source[source_window[0]:source_window[1]],
            source_document=document,
            document_digest_cache=document_digest_cache,
        )
        if not proven:
            continue
        # Optional persisted slot provenance is an additional identity
        # assertion, never an alternative to the AST proof. Reject a
        # duplicate, malformed, or redirected vector before granting any
        # direct fixed-string ownership.
        slot_assertions = [line.split(":", 1)[1].strip()
            for line in (root.context or "").splitlines()
            if ":" in line and line.split(":", 1)[0].strip().casefold() == "template slot sources"]
        if slot_assertions:
            if len(slot_assertions) != 1:
                continue
            try:
                slot_sources = json.loads(slot_assertions[0])
            except (TypeError, ValueError):
                continue
            expected_tokens = _body_parse_tokens(root.original)
            dynamic_pointers = [f"{pointer.rstrip('/')}/{index}"
                for index in range(*source_window) if not isinstance(source[index], str)]
            expected_slots = [{"token": token, "source_pointer": slot_pointer}
                for token, slot_pointer in zip(expected_tokens or (), dynamic_pointers)]
            if slot_sources != expected_slots:
                continue
        for fixed_pointer in _body_fixed_source_pointers(root, document) or ():
            roots_by_fixed.setdefault((owner, fixed_pointer), []).append(root)

    absorbed: dict[tuple[str, str], TranslationRow] = {}
    for window, missing in missing_by_window:
        document = source_documents.get(window.document)
        if document is None:
            continue
        try:
            current = classify_branch_flush_window(document, window.source_pointer, window.window)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            continue
        if any(getattr(current, field) != getattr(window, field) for field in (
            "source_fingerprint", "leaves", "branch_paths", "tail_diverts", "branch_tail_diverts",
        )):
            continue
        for binding in missing:
            candidates = []
            for root in roots_by_fixed.get((window.document, binding.path), ()):
                identity = _body_root_source_window(root)
                assert identity is not None
                _owner, pointer, source_window, _execution = identity
                if pointer == window.source_pointer:
                    inside = window.window[0] <= source_window[0] < source_window[1] <= window.window[1]
                else:
                    prefix = window.source_pointer.rstrip("/") + "/"
                    first = pointer[len(prefix):].split("/", 1)[0] if pointer.startswith(prefix) else ""
                    inside = first.isdecimal() and window.window[0] <= int(first) < window.window[1]
                if inside and root.relative_path == _BRANCH_FLUSH_FILES.get(window.document):
                    candidates.append(root)
            if len(candidates) == 1:
                absorbed[(window.document, binding.path)] = candidates[0]
    return absorbed




def _build_legacy_pointer_prefix_index(
    resolved_by_relative: Mapping[str, Sequence[_ResolvedRow]],
) -> dict[str, frozenset[str]]:
    """Index descendant prefixes once for each translation route.

    Template selection only needs to answer whether a route has at least one
    resolved legacy pointer below a discovered source pointer.  Materialize
    every slash terminated prefix once so each template query is a constant
    time, route-scoped membership check instead of rescanning all legacy rows.
    The prefixes intentionally use the same ``pointer + "/"`` spelling as
    the old ``startswith`` predicate, including unusual trailing slashes.
    """

    index: dict[str, frozenset[str]] = {}
    for relative, items in resolved_by_relative.items():
        prefixes: set[str] = set()
        for item in items:
            pointer = item.pointer
            start = 0
            while True:
                slash = pointer.find("/", start)
                if slash < 0:
                    break
                prefixes.add(pointer[: slash + 1])
                start = slash + 1
        index[relative] = frozenset(prefixes)
    return index


def _legacy_pointer_prefix_index_has_descendant(
    prefixes: frozenset[str], source_pointer: str
) -> bool:
    """Return whether an indexed legacy pointer is below ``source_pointer``."""

    return source_pointer + "/" in prefixes


def _is_published_whitespace(row: TranslationRow) -> bool:
    return row.stage > 0 and row.translation != " " and row.translation.isspace()


def _is_semantic(text: str) -> bool:
    return any(character.isalnum() for character in text)


def _is_usable_literal_translation(row: TranslationRow | None) -> bool:
    """Whether a legacy literal can safely appear in a generated seed."""

    return (
        row is not None
        and effective_text_stage(row.translation, row.stage) > 0
        and row.translation != ""
        and not _is_published_whitespace(row)
    )


def _is_absorbable_body_carrier(row: TranslationRow | None) -> bool:
    """Return whether a source-proven body carrier can seed its parent root."""

    # Exact source ownership is checked by the caller. A published empty
    # literal can deliberately omit an article; drafts also carry user text.
    return row is not None


def _is_pure_body_format_literal(value: object) -> bool:
    """Return whether ``value`` contains only markup/layout bytes.

    A negative-stage empty carrier is not an instruction to restore ordinary
    source prose: it may represent an intentional deletion.  The one safe
    exception is a source-owned formatting fragment (for example ``<i>`` or
    ``<br><br>``), whose bytes are structural and must remain balanced around
    dynamic slots.  Use the same format-marker grammar as the composition
    guard and reject any non-whitespace text left after removing the markers.
    """

    if not isinstance(value, str) or not value:
        return False
    if _BODY_FORMAT_MARKER.search(value) is None:
        return False
    return _BODY_FORMAT_MARKER.sub("", value).strip() == ""


def _body_fixed_carrier_text(
    carrier: TranslationRow, source_value: str,
) -> str | None:
    """Choose one fixed carrier's bytes without reviving negative prose."""

    if carrier.stage > 0 or carrier.translation != "":
        return carrier.translation
    if carrier.stage < 0 and not _is_pure_body_format_literal(source_value):
        return None
    # Stage-zero blanks are legacy draft carriers; negative-stage blanks are
    # allowed here only for pure format/layout fragments.
    return source_value


def _body_legacy_leaf_tokens(context: str | None) -> tuple[str, ...]:
    """Read the ordered token vector from an old body-review context.

    Before body rows persisted ``Template slot sources`` the only exact
    ownership proof was the ``包含叶子`` block.  The block is deliberately
    parsed as an identity vector: values are ignored, duplicate tokens or a
    malformed line make the proof unavailable to callers.
    """

    if not isinstance(context, str):
        return ()
    lines = context.splitlines()
    try:
        start = next(index for index, line in enumerate(lines) if line.strip() == "包含叶子：")
    except StopIteration:
        return ()
    tokens: list[str] = []
    for line in lines[start + 1 :]:
        if not line.strip():
            continue
        match = re.fullmatch(r"\s*(⟦[^⟦⟧]+⟧)\s*=.*", line)
        if match is None:
            return ()
        token = match.group(1)
        if token in tokens:
            return ()
        tokens.append(token)
    return tuple(tokens)


def _insert_building_block_review_roots(
    route_rows: Sequence[TranslationRow],
    review_rows: Sequence[TranslationRow],
) -> tuple[list[TranslationRow], list[TranslationRow]]:
    """Insert matched BuildingBlock roots before their first route member."""

    capture_aliases = {"cycle": "cyc", "sequence": "seq"}

    def member_prefixes(capture: str) -> tuple[str, ...]:
        aliased_capture = ".".join(
            capture_aliases.get(segment, segment)
            for segment in capture.split(".")
        )
        prefixes = [f"BB.{capture}."]
        if aliased_capture != capture:
            prefixes.append(f"BB.{aliased_capture}.")
        return tuple(prefixes)

    def s1_trans_member_prefix(capture: str) -> str:
        """Map a canonical S1 trans root path to legacy route key syntax."""

        parts: list[str] = []
        for segment in capture.split("."):
            if segment == "else":
                segment = "otherwise"
            if segment.isdecimal() and parts:
                parts[-1] += f"[{segment}]"
            else:
                parts.append(segment)
        return "buildingBlocks." + ".".join(parts).rstrip(".")

    pattern = re.compile(
        r"^Sorcery\d+\.Sorcery\d+(?:_trans\.json)?\.buildingBlocks\.(.+)\.__template__$"
    )
    insertions: list[tuple[int, int, int, TranslationRow]] = []
    remaining: list[TranslationRow] = []
    for review_index, row in enumerate(review_rows):
        match = pattern.fullmatch(row.key)
        if match is None:
            remaining.append(row)
            continue
        capture = match.group(1)
        if (
            row.relative_path == "Sorcery1/Sorcery1_trans.json.json"
            and row.key.startswith(
                "Sorcery1.Sorcery1_trans.json.buildingBlocks."
            )
        ):
            canonical = s1_trans_member_prefix(capture)
            prefixes = (canonical + ".", canonical + "[")
        else:
            prefixes = member_prefixes(capture)
        member_index = next(
            (
                index
                for index, member in enumerate(route_rows)
                if any(member.key.startswith(prefix) for prefix in prefixes)
            ),
            None,
        )
        if member_index is None:
            remaining.append(row)
            continue
        insertions.append(
            (member_index, len(capture.split(".")), review_index, row)
        )

    ordered: list[TranslationRow] = []
    insertions_by_index: dict[int, list[tuple[int, int, TranslationRow]]] = {}
    for member_index, depth, review_index, row in sorted(insertions, key=lambda item: item[:3]):
        insertions_by_index.setdefault(member_index, []).append((depth, review_index, row))
    for index, row in enumerate(route_rows):
        ordered.extend(
            item[2]
            for item in sorted(insertions_by_index.get(index, ()), key=lambda item: item[:2])
        )
        ordered.append(row)
    return ordered, remaining


def _refresh_source_template_contexts(
    rows: Sequence[TranslationRow],
    specs: Sequence[TemplateSpec],
    provenance: Mapping[tuple[str, str, str], RowProvenance],
) -> list[TranslationRow]:
    """Render standalone navigation from the physical writer's ownership records."""
    from .body_export_support import refresh_template_membership
    from .source_facts import _child_execution_path

    source_header = re.compile(
        r"^\s*(?:Source owner|Source pointer|Source window|Source execution path|"
        r"Source fingerprint|Template slot sources)\s*[:：]", re.IGNORECASE,
    )

    specs_by_identity = {(spec.relative_path, spec.key, spec.canonical_original): spec for spec in specs}
    prepared = []
    for row in rows:
        spec = specs_by_identity.get(row.exact_identity)
        if spec is not None:
            pointer, window = spec.source_pointer, (0, spec.source_child_count)
            # Current discovery binds the complete row triple.  A historical
            # key or matching English alone cannot authorize this projection.
            # Only selected branch/alternative segments extend execution;
            # ordinary object keys named then/otherwise remain plain context.
            parts = pointer.split("/")[1:]
            execution = "root"
            for index, part in enumerate(parts):
                if index == 0 or not parts[index - 1].isdecimal():
                    continue
                if part in {"then", "otherwise"}:
                    execution = _child_execution_path(execution, part)
                elif (part in {"tag", "cycle", "random", "sequence"}
                      and index + 1 < len(parts) and parts[index + 1].isdecimal()):
                    execution = _child_execution_path(
                        _child_execution_path(execution, part), int(parts[index + 1]),
                    )
            sources = [{"token": f"⟦{slot.name}:{slot.number:02d}⟧", "source_pointer": slot.source_pointer}
                       for slot in spec.slots]
            # Refresh generated source fields, never authored notes or payload.
            # Replace stale slot records too: merely retaining an old header
            # would leave the exact current owner edge without source proof.
            context = "\n".join(line for line in (row.context or "").splitlines()
                                if not source_header.match(line))
            for line in (
                f"Source owner: {_document_for(row.relative_path).id}",
                f"Source pointer: {pointer}",
                f"Source window: [{window[0]}, {window[1]}]",
                f"Source execution path: {execution}",
                f"Source fingerprint: {spec.source_fingerprint}",
                "Template slot sources: " + json.dumps(sources, ensure_ascii=False),
            ):
                context = _append_context(context, line)
            row = replace(row, context=context)
        prepared.append(row)

    return list(refresh_template_membership(prepared, provenance))


def _physical_baseline_rows_by_relative(
    translations_root: Path,
    snapshot: TranslationSnapshot,
) -> dict[str, tuple[TranslationRow, ...]]:
    """Read each validated route again while retaining its JSON array order.

    ``_translation_snapshot`` deliberately sorts rows by exact identity.  That
    canonical order is useful for comparisons, but it cannot serve as the
    physical baseline used by template-root anchoring.  Reuse the core loader
    for validation, then project its validated rows through each route's raw
    JSON array order.  The projection is identity-based, so duplicate,
    missing, or changed rows fail closed instead of silently reusing a stale
    baseline.
    """

    root = Path(translations_root).resolve(strict=True)
    rows_by_identity = {
        row.exact_identity: row for row in snapshot.rows
    }
    result: dict[str, tuple[TranslationRow, ...]] = {}
    for relative in snapshot.relative_paths:
        path = root.joinpath(*relative.split("/"))
        try:
            physical = _read_json(path)
        except ImportValidationError as exc:
            raise ImportValidationError(
                f"cannot read physical translation baseline: {relative}"
            ) from exc
        if not isinstance(physical, list):
            raise ImportValidationError(
                f"physical translation baseline must be an array: {relative}"
            )
        ordered: list[TranslationRow] = []
        seen: set[tuple[str, str, str]] = set()
        for index, raw in enumerate(physical):
            if not isinstance(raw, Mapping):
                raise ImportValidationError(
                    f"physical translation baseline row must be an object: {relative}[{index}]"
                )
            key = raw.get("key")
            original = raw.get("original")
            if type(key) is not str or type(original) is not str:
                raise ImportValidationError(
                    f"physical translation baseline row identity is invalid: {relative}[{index}]"
                )
            identity = (relative, key, original)
            if identity in seen:
                raise ImportValidationError(
                    f"duplicate physical translation baseline identity: {relative}::{key}"
                )
            row = rows_by_identity.get(identity)
            if row is None:
                raise ImportValidationError(
                    f"physical translation baseline identity drift: {relative}::{key}"
                )
            expected_record = _row_record(row)
            if dict(raw) != expected_record:
                raise ImportValidationError(
                    f"physical translation baseline row drift: {relative}[{index}]"
                )
            seen.add(identity)
            ordered.append(row)
        expected_route_identities = {
            row.exact_identity
            for row in snapshot.rows
            if row.relative_path == relative
        }
        if seen != expected_route_identities:
            raise ImportValidationError(
                f"physical translation baseline identity closure failed: {relative}"
            )
        result[relative] = tuple(ordered)
    return result


def _legacy_fixed_carriers(
    root: TranslationRow,
    rows: Sequence[TranslationRow],
) -> tuple[TranslationRow, ...]:
    """Find exact legacy carriers for fixed text in a postpositive skeleton.

    Older BuildingBlock exports predate source-pointer metadata.  Their
    carrier keys still retain the complete branch path (``BB.<path>``), while
    the generated root uses ``s2.buildingBlocks.<path>.__postpositive...``.
    Require that path relationship and an exact static segment from the root
    skeleton; this cannot claim a dynamic alternative or an unrelated equal
    source row.
    """

    key = root.key
    is_body = key.endswith(".__body_template__")
    if is_body:
        # Body roots are emitted from the source AST, but review-only/legacy
        # rows can still arrive through the historical sentence stream.  Use
        # the exact ``完整句子`` expression as a provenance fence, then match
        # only literal segments outside ⟦token⟧ placeholders.  This absorbs
        # fixed prose such as ``'Leave them to me,'`` or ``perhaps intended
        # for visitors...`` while leaving dynamic leaves untouched.
        def sentence_expression(value: TranslationRow) -> str | None:
            context = value.context
            if not isinstance(context, str):
                return None
            match = re.search(
                r"^完整句子：(?P<sentence>.*?)(?:\n上文：|\Z)",
                context,
                re.MULTILINE | re.DOTALL,
            )
            return match.group("sentence") if match else None

        root_sentence = sentence_expression(root)
        if not re.search(r"⟦[^⟦⟧]+⟧", root.original):
            return ()
        fixed_segments = tuple(
            segment for segment in re.split(r"⟦[^⟦⟧]+⟧", root.original)
            if segment and segment.strip()
        )
        if not fixed_segments:
            return ()
        # Body legacy keys retain the stitch/branch stem even when their
        # context sentence includes a larger surrounding paragraph.  Derive
        # that stem from the generated key so nested roots can share the same
        # provenance without requiring byte-identical context headers.
        root_stem_match = re.search(
            r"^s2\.stitches\.(?P<stitch>[^.]+)\.stitches\.(?P<name>[^.]+)\.content\.(?P<path>.+?)\.\d+-\d+\.root",
            key,
        )
        root_stem = (
            f"{root_stem_match.group('stitch')}.{root_stem_match.group('name')}."
            f"{root_stem_match.group('path').replace('.sequence.', '.seq.')}"
            if root_stem_match else None
        )
        rows_key = tuple(
            sorted(row.exact_identity for row in rows)
        )
        body_index = _BODY_CARRIER_INDEX.get(rows_key)
        if body_index is None:
            built: dict[str, list[TranslationRow]] = {}
            for candidate in rows:
                parts = candidate.key.split(".")
                if len(parts) >= 2:
                    built.setdefault(".".join(parts[:2]), []).append(candidate)
            body_index = {stem: tuple(values) for stem, values in built.items()}
            _BODY_CARRIER_INDEX[rows_key] = body_index
        root_parts = root.key.split(".")
        candidates = (
            body_index.get(".".join((root_parts[2], root_parts[4])), ())
            if root_stem_match else rows
        )
        found: list[TranslationRow] = []
        for row in candidates:
            if row.exact_identity == root.exact_identity:
                continue
            # Current AST-owned rows carry an exact source pointer and are
            # already represented as template members.  Only historical
            # carrier rows without that proof may be folded into the body
            # skeleton; otherwise a dynamic branch leaf can be mistaken for
            # fixed prose and disappear from the registry.
            if isinstance(row.context, str) and re.search(
                r"^Source pointer:", row.context, re.MULTILINE
            ):
                continue
            if row.relative_path != root.relative_path or row.key.endswith(
                (".__body_template__", ".__postpositive_template__", ".__template__")
            ):
                continue
            if root_stem is not None and not row.key.startswith(root_stem):
                continue
            original = row.original
            if not original or not any(original in segment for segment in fixed_segments):
                continue
            # A row is a fixed carrier only when it is wholly contained in a
            # static segment.  Dynamic leaves are separated by the token
            # delimiters above and therefore cannot satisfy this test.
            found.append(row)
        return tuple(found)

    if not key.endswith(".__postpositive_template__"):
        return ()
    marker = ".buildingBlocks."
    if marker not in key:
        return ()
    root_path = key.split(marker, 1)[1].removesuffix(".__postpositive_template__")
    # Legacy BB keys spell conditional arms as ``else`` while generated
    # postpositive roots use ``otherwise``.  This is a naming alias only; the
    # remaining branch path must still match exactly.
    # The final branch marker may be at the end of the path, so replace both
    # dotted and terminal ``otherwise`` segments.
    root_path = root_path.replace(".otherwise", ".else")
    fixed_segments = tuple(
        segment for segment in re.split(r"⟦[^⟦⟧]+⟧", root.original)
        if segment and segment.strip()
    )
    if not fixed_segments:
        return ()
    def skeleton(value: str) -> str:
        value = re.sub(r"⟦[^⟦⟧]+⟧|\[[^\[\]]+\]", "<slot>", value)
        return re.sub(r"\s+", " ", value).strip()
    root_skeleton = skeleton(root.original)
    found: list[TranslationRow] = []
    # ``legacy_carrier_rows`` is reused for every template in a route.  Cache
    # by immutable row identities so a short-lived tuple's recycled object id
    # cannot return an index built for a different route/test fixture.
    rows_key = tuple(sorted(row.exact_identity for row in rows))
    cached_index = _LEGACY_CARRIER_INDEX.get(rows_key)
    if cached_index is None:
        indexed_rows = tuple(sorted((row for row in rows if row.key.startswith("BB.")), key=lambda row: row.key))
        cached_index = (tuple(row.key for row in indexed_rows), indexed_rows)
        _LEGACY_CARRIER_INDEX[rows_key] = cached_index
    keys, indexed = cached_index
    prefix = "BB." + root_path + "."
    start = bisect_left(keys, prefix)
    end = bisect_left(keys, prefix + "\uffff")
    for row in indexed[start:end]:
        carrier_skeleton = skeleton(row.original)
        if (row.original not in fixed_segments
            and carrier_skeleton != root_skeleton
            and carrier_skeleton not in root_skeleton):
            continue
        if row in found:
            continue
        found.append(row)
    return tuple(found)


def _replace_proven_literal(text: str, literal: str, replacement: str) -> str:
    """Replace one proven fixed fragment without matching inside a word."""

    if literal.strip().isalnum():
        pattern = re.compile(
            rf"(?<![A-Za-z0-9]){re.escape(literal)}(?![A-Za-z0-9])"
        )
        return pattern.sub(replacement, text, count=1)
    return text.replace(literal, replacement, 1)


# HTML-like formatting is part of a fixed carrier's source identity.  Keep
# the matcher deliberately narrow to tags (rather than every ``<``/``>``
# pair), while accepting the format tags used by the story sources.
_BODY_FORMAT_MARKER = re.compile(r"</?[A-Za-z][^<>]*>")











def _body_dynamic_token_name(value: Mapping[str, object]) -> str | None:
    """Derive the same readable name as the body source producers."""

    try:
        from packages.packager.structured_templates import body_visible_slot_name, condition_token_name
        from packages.packager.structured_templates import _representative
    except ImportError:
        return None
    if set(value).issubset({"buildingBlock", "params"}) and "buildingBlock" in value:
        target = value.get("buildingBlock")
        if not isinstance(target, str) or not target:
            return None
        return "".join(part[:1].upper() + part[1:] for part in re.findall(r"[A-Za-z0-9]+", target)) or None
    if "condition" in value:
        return condition_token_name(value.get("then", ""), value.get("otherwise", ""))
    kind = next(iter(value), None)
    if kind in {"tag", "cycle", "random", "sequence"}:
        representative = _representative(value)
        return body_visible_slot_name(representative) if representative else None
    return None


def _body_dynamic_ast_is_well_formed(value: object) -> bool:
    """Validate a direct dynamic node and its visible payload recursively."""

    if isinstance(value, str):
        return True
    if isinstance(value, list):
        # Cycle/sequence alternatives in the story AST may themselves be
        # render lists.  Lists carry no control-flow or side-effect semantics;
        # keep the safety fence by validating every nested item recursively.
        return all(_body_dynamic_ast_is_well_formed(item) for item in value)
    if not isinstance(value, Mapping):
        return False
    keys = set(value)
    if "condition" in keys:
        if not keys.issubset({"condition", "then", "otherwise"}) or "then" not in value:
            return False
        if not isinstance(value.get("condition"), (str, Mapping)):
            return False
        branches = (value.get("then"), value.get("otherwise", ""))
        return all(
            isinstance(branch, (str, list))
            and (isinstance(branch, str) or all(_body_dynamic_ast_is_well_formed(item) for item in branch))
            for branch in branches
        )
    if keys in ({"buildingBlock"}, {"buildingBlock", "params"}):
        return (
            isinstance(value.get("buildingBlock"), str)
            and bool(value.get("buildingBlock"))
            and isinstance(value.get("params", {}), Mapping)
        )
    if len(keys) == 1 and next(iter(keys), None) in {"tag", "cycle", "random", "sequence"}:
        payload = value[next(iter(keys))]
        return isinstance(payload, list) and all(
            _body_dynamic_ast_is_well_formed(item) for item in payload
        )
    return False




def _body_fixed_source_pointers(
    root: TranslationRow,
    document: object,
) -> tuple[str, ...] | None:
    """Return direct non-glue string pointers for one current body window."""

    identity = _body_root_source_window(root)
    if identity is None:
        return None
    _owner, pointer, window, _execution = identity
    try:
        source = resolve_pointer(document, pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return None
    if not isinstance(source, list) or window[1] > len(source):
        return None
    prefix = pointer.rstrip("/")
    result: list[str] = []
    for index in range(window[0], window[1]):
        value = source[index]
        child_pointer = f"{prefix}/{index}" if prefix else f"/{index}"
        if isinstance(value, str):
            if value and not _is_branch_flush_literal(value):
                result.append(child_pointer)
            continue
        # The body root may contain an opaque dynamic node whose leaf rows
        # were historically emitted beside the root.  Traverse only this
        # node's direct payload to identify fixed strings; do not treat any
        # branch/alternative text as a root-owned literal.
        if isinstance(value, Mapping) and "buildingBlock" not in value:
            continue
    return tuple(result)


def _body_compose_fixed_skeleton(
    root: TranslationRow,
    document: object,
    fixed_pointers: Sequence[str],
    carriers: Mapping[str, TranslationRow],
) -> str | None:
    """Render one body skeleton by AST position, preserving dynamic tokens."""

    identity = _body_root_source_window(root)
    if identity is None:
        return None
    _owner, pointer, window, _execution = identity
    try:
        source = resolve_pointer(document, pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return None
    if not isinstance(source, list) or window[1] > len(source) or window[0] < 0:
        return None
    expected_tokens = _body_parse_tokens(root.original)
    if expected_tokens is None:
        return None
    fixed_pointers = tuple(fixed_pointers)
    expected_fixed_pointers = _body_fixed_source_pointers(root, document)
    if expected_fixed_pointers is None or set(fixed_pointers) != set(expected_fixed_pointers):
        return None
    # Fixed pointers must be unique direct children of this exact window.
    if len(set(fixed_pointers)) != len(tuple(fixed_pointers)):
        return None
    if set(carriers) != set(fixed_pointers):
        return None
    fixed = set(fixed_pointers)
    direct_prefix = pointer.rstrip("/") + "/"
    if any(
        _body_canonical_pointer(pointer_value) is None
        or not pointer_value.startswith(direct_prefix)
        or not re.fullmatch(r"0|[1-9][0-9]*", pointer_value[len(direct_prefix):])
        or not (window[0] <= int(pointer_value[len(direct_prefix):]) < window[1])
        for pointer_value in fixed_pointers
    ):
        return None
    for pointer_value in fixed_pointers:
        carrier = carriers.get(pointer_value)
        if (
            not isinstance(carrier, TranslationRow)
            or carrier.relative_path != root.relative_path
        ):
            return None
        try:
            source_value = resolve_pointer(document, pointer_value)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            return None
        if not isinstance(source_value, str) or carrier.original != source_value:
            return None

    # Prove the dynamic positions from the current AST.  Only the documented
    # read-only render nodes are eligible.  BuildingBlock invocations are
    # opaque slots and require an explicit token-to-pointer proof below.
    dynamic_pointers: list[str] = []
    opaque_dynamic = False
    transparent_indices = {index for index in range(*window)
                           if _body_transparent_review_control(source[index], document, f"{pointer.rstrip('/')}/{index}")}
    for index in range(window[0], window[1]):
        value = source[index]
        if isinstance(value, str) or index in transparent_indices:
            continue
        if not _body_dynamic_ast_is_well_formed(value):
            return None
        if not isinstance(value, Mapping):
            return None
        keys = set(value)
        if (
            keys.issubset({"condition", "then", "otherwise"})
            and "condition" in keys
            and "then" in keys
            and isinstance(value.get("then"), (list, str))
            and ("otherwise" not in value or isinstance(value.get("otherwise"), (list, str)))
        ):
            dynamic_pointers.append(f"{pointer.rstrip('/')}/{index}")
            continue
        if len(keys) == 1:
            kind = next(iter(keys))
            if kind in {"tag", "cycle", "random", "sequence"} and isinstance(value[kind], list):
                dynamic_pointers.append(f"{pointer.rstrip('/')}/{index}")
                continue
        if keys in ({"buildingBlock"}, {"buildingBlock", "params"}):
            target = value.get("buildingBlock")
            params = value.get("params", {})
            if isinstance(target, str) and isinstance(params, Mapping):
                dynamic_pointers.append(f"{pointer.rstrip('/')}/{index}")
                opaque_dynamic = True
                continue
        return None
    if len(dynamic_pointers) != len(expected_tokens):
        return None
    from .fixed_literal_ownership import _current_ast_token_projection

    current_tokens = _current_ast_token_projection(
        ["" if index in transparent_indices else source[index] for index in range(*window)], source_document=document,
    )
    from .conditional_body_coverage import _visible_expression
    from packages.packager.structured_templates import disambiguate_condition_token_names

    # The review body producer names whole visible condition expressions,
    # including nested alternatives, while its BB invocations remain opaque.
    # Reuse that exact current-AST naming projection: the pure-structure
    # projection above deliberately cannot name a condition containing BBs.
    # No legacy context text or token-to-pointer declaration supplies a name.
    condition_pointers = [p for p in dynamic_pointers
                          if "condition" in source[int(p.rsplit("/", 1)[-1])]]
    condition_names = dict(zip(condition_pointers, disambiguate_condition_token_names(tuple(
        (_visible_expression(source[int(p.rsplit("/", 1)[-1])].get("then", "")),
         _visible_expression(source[int(p.rsplit("/", 1)[-1])].get("otherwise", "")))
        for p in condition_pointers
    ))))
    for index, dynamic_pointer in enumerate(dynamic_pointers):
        dynamic_index = int(dynamic_pointer.rsplit("/", 1)[-1])
        dynamic_value = source[dynamic_index]
        expected_name = _body_dynamic_token_name(dynamic_value)
        token_match = _BODY_TOKEN.fullmatch(expected_tokens[index])
        postpositive_name = None
        if current_tokens is None and isinstance(dynamic_value, Mapping) and "condition" in dynamic_value:
            from .building_block_body_coverage import _postpositive_condition, _postpositive_representative
            from packages.packager.structured_templates import body_visible_slot_name

            blocks = document.get("buildingBlocks", {}) if isinstance(document, Mapping) else {}
            if _postpositive_condition(dynamic_value, blocks):
                postpositive_name = body_visible_slot_name(_postpositive_representative(dynamic_value, blocks))
        legacy_condition_name = (
            isinstance(dynamic_value, Mapping)
            and "condition" in dynamic_value
            and token_match is not None
            and token_match.group("name") == "Choice"
        )
        if (
            expected_name is None
            or token_match is None
            or (
                token_match.group("name") != expected_name
                and token_match.group("name") != condition_names.get(dynamic_pointer)
                and token_match.group("name") != postpositive_name
                and not legacy_condition_name
                and (current_tokens is None or expected_tokens[index] != current_tokens[index])
            )
        ):
            return None

    # The token names are checked above, but names are a translator-facing
    # compatibility layer (old condition rows may use ``Choice``).  Replace
    # each token with one opaque marker and compare the remaining fixed AST
    # skeleton byte-for-byte with the root's declared ``original`` value.
    ast_pieces: list[str] = []
    ast_token_index = 0
    for source_index in range(*window):
        value = source[source_index]
        if source_index in transparent_indices:
            continue
        if isinstance(value, str):
            ast_pieces.append(value)
        else:
            ast_pieces.append(expected_tokens[ast_token_index])
            ast_token_index += 1
    if ast_token_index != len(expected_tokens):
        return None
    ast_skeleton = "".join(ast_pieces)
    def normalize_slot_boundary_spacing(value: str) -> str:
        # Historical body rows sometimes put a readable space immediately
        # before/after a slot marker even when the source AST stores that
        # space in the neighbouring literal.  It is not part of the fixed
        # wording identity; prose changes remain byte-sensitive.
        value = re.sub(r"\s+(?=⟦)|(?<=⟧)\s+", "", value)
        return value
    marker = "\x00"
    if _BODY_TOKEN.sub(marker, normalize_slot_boundary_spacing(root.original)) != _BODY_TOKEN.sub(
        marker, normalize_slot_boundary_spacing(ast_skeleton)
    ):
        return None
    carrier_text: dict[str, str] = {}
    for pointer_value in fixed_pointers:
        source_value = resolve_pointer(document, pointer_value)
        if not isinstance(source_value, str):
            return None
        translated_value = _body_fixed_carrier_text(
            carriers[pointer_value], source_value,
        )
        if translated_value is None:
            return None
        if tuple(_BODY_FORMAT_MARKER.findall(source_value)) != tuple(
            _BODY_FORMAT_MARKER.findall(translated_value)
        ):
            return None
        carrier_text[pointer_value] = translated_value

    # New exports carry an explicit token-to-pointer table.  When present it
    # is authoritative and order-sensitive; a multiset comparison is unsafe.
    slot_sources: list[tuple[str, str]] = []
    slot_metadata_present = False
    if isinstance(root.context, str):
        for line in root.context.splitlines():
            if not line.startswith("Template slot sources: "):
                continue
            if slot_metadata_present:
                return None
            slot_metadata_present = True
            try:
                payload = json.loads(line.split(": ", 1)[1])
            except (TypeError, ValueError, json.JSONDecodeError):
                return None
            if not isinstance(payload, list):
                return None
            for item in payload:
                if not isinstance(item, Mapping) or not isinstance(item.get("token"), str) or not isinstance(item.get("source_pointer"), str):
                    return None
                token = item["token"]
                source_pointer = _body_canonical_pointer(item["source_pointer"])
                if source_pointer is None or token in {item[0] for item in slot_sources} or source_pointer in {item[1] for item in slot_sources}:
                    return None
                slot_sources.append((token, source_pointer))
    if slot_metadata_present and tuple(slot_sources) != tuple(zip(expected_tokens, dynamic_pointers)):
        return None
    if opaque_dynamic and not slot_metadata_present:
        # Historical body review rows predate ``Template slot sources`` and
        # carry the exact dynamic token vector in ``包含叶子`` instead.  It is
        # a sufficient compatibility proof only when every token occurs once
        # and in the AST order already checked above; otherwise fail closed.
        legacy_tokens = _body_legacy_leaf_tokens(root.context)
        if Counter(legacy_tokens) != Counter(expected_tokens):
            return None

    # Optional BuildingBlocks metadata is an additional proof fence.  When a
    # producer emits it, every opaque call must be listed exactly once with
    # the current target and invocation pointer; stale target annotations are
    # never allowed to authorize a root.
    bb_proofs: dict[str, tuple[str, str]] = {}
    in_bb_section = False
    if isinstance(root.context, str):
        for line in root.context.splitlines():
            if line == "BuildingBlocks:":
                if in_bb_section:
                    return None
                in_bb_section = True
                continue
            if not in_bb_section:
                continue
            if not line.strip():
                continue
            match = re.fullmatch(
                r"(⟦[^⟦⟧]+⟧)\s*->\s*([^\s@]+)\s*@\s*(\S+)",
                line.strip(),
            )
            if match is None:
                return None
            token, target, source_pointer = match.groups()
            source_pointer = _body_canonical_pointer(source_pointer)
            if source_pointer is None or token in bb_proofs or any(
                pointer == source_pointer for _, pointer in bb_proofs.values()
            ):
                return None
            bb_proofs[token] = (target, source_pointer)
    for index, source_pointer in enumerate(dynamic_pointers):
        value = source[int(source_pointer.rsplit("/", 1)[-1])]
        if isinstance(value, Mapping) and set(value).issubset({"buildingBlock", "params"}):
            target = value.get("buildingBlock")
            token = expected_tokens[index]
            if in_bb_section and bb_proofs.get(token) != (target, source_pointer):
                return None
    if in_bb_section:
        expected_bb_tokens = {
            expected_tokens[index]
            for index, source_pointer in enumerate(dynamic_pointers)
            if isinstance(source[int(source_pointer.rsplit("/", 1)[-1])], Mapping)
            and set(source[int(source_pointer.rsplit("/", 1)[-1])]).issubset({"buildingBlock", "params"})
        }
        if set(bb_proofs) != expected_bb_tokens:
            return None

    token_index = 0
    prefix = pointer.rstrip("/")
    pieces: list[str] = []
    for index in range(window[0], window[1]):
        value = source[index]
        child_pointer = f"{prefix}/{index}" if prefix else f"/{index}"
        if index in transparent_indices:
            continue
        if isinstance(value, str):
            if child_pointer in fixed:
                pieces.append(carrier_text[child_pointer])
            else:
                pieces.append(value)
            continue
        if child_pointer != dynamic_pointers[token_index]:
            return None
        pieces.append(expected_tokens[token_index])
        token_index += 1
    if token_index != len(expected_tokens):
        return None
    composed = "".join(pieces)
    if not _template_markers_are_well_formed(composed):
        return None
    if Counter(_TEMPLATE_TOKEN.findall(composed)) != Counter(expected_tokens):
        return None
    return composed


def _source_only_fixed_retirement_proof(
    root: TranslationRow,
    carriers: Sequence[TranslationRow],
    route_rows: Sequence[TranslationRow],
    document: object,
    author_rows: Mapping[tuple[str, str, str], Sequence[TranslationRow]],
    current_sequence: Sequence[tuple[str, str, str]],
    expected_document_sha256: str | None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> Mapping[str, object] | None:
    """Retire empty source leaves, never approve or evaluate a captured atom."""
    if (root.stage != 0 or root.translation != root.original
            or sum(row.exact_identity == root.exact_identity for row in route_rows) != 1
            or current_sequence.count(root.exact_identity) != 1
            or any(row.translation != "" or row.stage != 0
                   for row in author_rows.get(root.exact_identity, ()))):
        return None
    identity = _body_root_source_window(root)
    if identity is None or not carriers:
        return None
    try:
        from packages.packager.structured_templates import canonical_structure_fingerprint
        owner, pointer, window, _execution = identity
        source = resolve_pointer(document, pointer)
        if not isinstance(source, list) or not 0 <= window[0] < window[1] <= len(source):
            return None
        whole = source[window[0]:window[1]]
        witness = captured_source_token_witness(root, whole, document,
            document_digest_cache=document_digest_cache)
        if witness is None or witness["source_document_sha256"] != expected_document_sha256:
            return None
        fingerprints = [line.split(":", 1)[1].strip() for line in (root.context or "").splitlines()
                        if line.startswith("Source fingerprint:")]
        if fingerprints and fingerprints != [canonical_structure_fingerprint(whole)]:
            return None
        archived = []
        for carrier in carriers:
            authors = author_rows.get(carrier.exact_identity, ())
            if (carrier.relative_path != root.relative_path or carrier.stage != 0
                    or carrier.translation != "" or len(authors) != 1
                    or authors[0].stage != 0 or authors[0].translation != ""):
                return None
            archived.append({"current_carrier_five_fields": asdict(carrier),
                             "pristine_author_five_fields": asdict(authors[0])})
        return {**witness, "contract": "source-only-current-parent-empty-fixed-retirement/v1",
                "current_parent_identity": list(root.exact_identity),
                "current_parent_five_fields": asdict(root),
                "source_owner": owner, "current_parent_occurrences": 1,
                "author_approval_or_stage_promotion": False, "fixed_carriers": archived}
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return None


def _body_fixed_ownership_for_route(
    route_rows: Sequence[TranslationRow],
    roots: Sequence[TranslationRow],
    document: object,
    source_pointers: Mapping[tuple[str, str, str], str],
    *,
    source_author_snapshot: TranslationSnapshot | None = None,
    source_review_sequence: Sequence[tuple[str, str, str]] = (),
    source_review_document_sha256: str | None = None,
    source_retirements_out: dict[tuple[str, str, str], Mapping[str, object]] | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> tuple[
    FixedLiteralOwnershipPlan,
    Mapping[tuple[str, str, str], TranslationRow],
    frozenset[tuple[str, str, str]],
]:
    """Build exact body claims and root replacements for one route.

    Multiple render windows may overlap (hurryon has a wide window and a
    nested suffix window).  The widest complete AST window owns each direct
    fixed occurrence; nested roots still retain their own skeletons, while a
    dynamic descendant never enters the fixed set.
    """

    author_rows: dict[tuple[str, str, str], list[TranslationRow]] = {}
    if source_author_snapshot is not None:
        for row in source_author_snapshot.rows:
            author_rows.setdefault(row.exact_identity, []).append(row)
    rows_by_pointer: dict[str, list[TranslationRow]] = {}
    for row in route_rows:
        pointer = source_pointers.get(row.exact_identity)
        if isinstance(pointer, str):
            rows_by_pointer.setdefault(pointer, []).append(row)

    candidates: list[dict[str, object]] = []
    for root in roots:
        identity = _body_root_source_window(root)
        if identity is None:
            continue
        _owner, _pointer, window, _execution = identity
        fixed_pointers = _body_fixed_source_pointers(root, document)
        if fixed_pointers is None or not fixed_pointers:
            continue
        bound: dict[str, TranslationRow] = {}
        complete = True
        for pointer in fixed_pointers:
            matches = tuple(
                row for row in rows_by_pointer.get(pointer, ())
                if row.relative_path == root.relative_path
            )
            if len(matches) != 1:
                complete = False
                continue
            try:
                source_value = resolve_pointer(document, pointer)
            except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
                complete = False
                continue
            if matches[0].original != source_value:
                complete = False
                continue
            bound[pointer] = matches[0]
        candidates.append({
            "root": root,
            "identity": root.exact_identity,
            "window": window,
            "pointers": tuple(fixed_pointers),
            "bound": bound,
            "complete": complete and len(bound) == len(fixed_pointers),
            "window_identity": (_pointer, window),
        })

    window_counts = Counter(
        candidate["window_identity"] for candidate in candidates
    )
    for candidate in candidates:
        candidate["duplicate_window"] = (
            window_counts[candidate["window_identity"]] > 1
        )

    # Give each direct source occurrence one deterministic owner.  A wider
    # complete window wins over a contained suffix; equal windows are ordered
    # by exact synthetic identity rather than wording or physical row order.
    pointer_owners: dict[str, tuple[str, str, str]] = {}
    for candidate in sorted(
        candidates,
        key=lambda item: (
            not bool(item["complete"]),
            -(item["window"][1] - item["window"][0]),  # type: ignore[index]
            item["window"][0],  # type: ignore[index]
            item["identity"],  # type: ignore[index]
        ),
    ):
        if not candidate["complete"] or candidate.get("duplicate_window"):
            continue
        identity = candidate["identity"]
        for pointer in candidate["pointers"]:
            pointer_owners.setdefault(pointer, identity)

    claims: list[FixedLiteralClaim] = []
    replacements: dict[tuple[str, str, str], TranslationRow] = {}
    removed: set[tuple[str, str, str]] = set()
    for candidate in candidates:
        root = candidate["root"]
        identity = candidate["identity"]
        pointers = tuple(candidate["pointers"])
        owned_pointers = tuple(
            pointer for pointer in pointers if pointer_owners.get(pointer) == identity
        )
        if candidate.get("duplicate_window"):
            owned_pointers = pointers
        if not owned_pointers:
            continue
        bound = candidate["bound"]
        segments = tuple(
            FixedLiteralSegment(
                bound[pointer].exact_identity,
                pointer,
                int(pointer.rsplit("/", 1)[-1]),
            )
            for pointer in owned_pointers
            if pointer in bound
        )
        if root.stage > 0 and root.translation == "":
            claims.append(
                FixedLiteralClaim(
                    identity, _body_root_source_window(root)[1], segments,
                    "preserved", "root-positive-stage-empty",
                )
            )
            continue
        if candidate.get("duplicate_window"):
            claims.append(
                FixedLiteralClaim(
                    identity, _body_root_source_window(root)[1], segments,
                    "preserved", "duplicate-body-window",
                )
            )
            continue
        if not candidate["complete"] or len(segments) != len(pointers):
            claims.append(
                FixedLiteralClaim(
                    identity,
                    _body_root_source_window(root)[1],  # type: ignore[index]
                    segments,
                    "preserved",
                    "carrier-missing-or-ambiguous",
                )
            )
            continue
        carriers = tuple(bound[pointer] for pointer in owned_pointers)
        source_retirement = _source_only_fixed_retirement_proof(
            root, carriers, route_rows, document, author_rows,
            source_review_sequence, source_review_document_sha256,
            document_digest_cache=document_digest_cache,
        ) if source_author_snapshot is not None else None
        if source_retirement is not None:
            # The complete current source skeleton already contains these
            # exact fixed occurrences. Captured exits/effects remain in their
            # original slot AST; do not invoke the runtime-pure compositor.
            source_retirement = {**source_retirement, "fixed_carriers": [
                {**archive, "source_pointer": segment.source_pointer,
                 "source_fixed_index": segment.segment_order,
                 "source_literal": bound[segment.source_pointer].original}
                for archive, segment in zip(source_retirement["fixed_carriers"], segments)
            ]}
            claims.append(FixedLiteralClaim(
                identity, _body_root_source_window(root)[1], segments, "absorbed",
                "source-only-current-parent-empty-fixed-retirement",
            ))
            removed.update(row.exact_identity for row in carriers)
            if source_retirements_out is not None:
                source_retirements_out[identity] = source_retirement
            continue
        exact_tokens = (
            Counter(_TEMPLATE_TOKEN.findall(root.translation))
            == Counter(_TEMPLATE_TOKEN.findall(root.original))
            and _template_markers_are_well_formed(root.translation)
            and root.translation != ""
            and root.translation != root.original
        )
        composed = root.translation
        if not exact_tokens:
            if not all(_is_absorbable_body_carrier(row) for row in carriers):
                claims.append(
                    FixedLiteralClaim(
                        identity,
                        _body_root_source_window(root)[1],  # type: ignore[index]
                        segments,
                        "preserved",
                        "carrier-translation-unusable",
                    )
                )
                continue
            composed = _body_compose_fixed_skeleton(
                root, document, pointers, bound
            )
            if composed is None:
                claims.append(
                    FixedLiteralClaim(
                        identity,
                        _body_root_source_window(root)[1],  # type: ignore[index]
                        segments,
                        "preserved",
                        "body-skeleton-composition-failed",
                    )
                )
                continue
            replacements[identity] = replace(
                root,
                translation=composed,
                stage=max(root.stage, min(row.stage for row in carriers)),
            )
        claims.append(
            FixedLiteralClaim(
                identity,
                _body_root_source_window(root)[1],  # type: ignore[index]
                segments,
                "absorbed",
                "body-template-exact-ast-fixed-span",
            )
        )
        removed.update(row.exact_identity for row in carriers)

    return FixedLiteralOwnershipPlan(tuple(claims)), replacements, frozenset(removed)


def _is_exact_fight_tag_template(document: object, spec: TemplateSpec) -> bool:
    """Return whether a no-leaf layout is exactly ``tag + ' ' + tag``."""

    source = resolve_pointer(document, spec.source_pointer)
    if not isinstance(source, list) or len(source) != 3 or source[1] != " ":
        return False
    return all(
        isinstance(value, dict)
        and set(value) == {"tag"}
        and isinstance(value["tag"], list)
        for value in (source[0], source[2])
    )


def _has_semantic_english(text: str) -> bool:
    return any(len(word) >= 3 for word in re.findall(r"[A-Za-z]+", text))


def _row_record(row: TranslationRow) -> dict[str, object]:
    record: dict[str, object] = {
        "key": row.key,
        "original": row.original,
        "translation": row.translation,
        "stage": row.stage,
    }
    if row.context is not None:
        record["context"] = row.context
    return record


def _verify_physical_ordering(
    output_root: Path, output_rows: Mapping[str, list[TranslationRow]]
) -> None:
    """Reject on-disk row identity drift after the export writer returns."""

    for relative, expected_rows in output_rows.items():
        path = output_root / relative
        try:
            physical_rows = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as error:
            raise ImportValidationError(
                f"physical ordering validation failed for {relative}: unreadable JSON"
            ) from error
        if not isinstance(physical_rows, list):
            raise ImportValidationError(
                f"physical ordering validation failed for {relative}: array required"
            )
        physical_identities: list[tuple[str, str, str]] = []
        for row_number, physical_row in enumerate(physical_rows, start=1):
            if not isinstance(physical_row, dict):
                raise ImportValidationError(
                    f"physical ordering validation failed for {relative} row {row_number}: object required"
                )
            key = physical_row.get("key")
            original = physical_row.get("original")
            if type(key) is not str or type(original) is not str:
                raise ImportValidationError(
                    f"physical ordering validation failed for {relative} row {row_number}: string key/original required"
                )
            physical_identities.append((relative, key, original))
        expected_identities = [
            (relative, row.key, row.original) for row in expected_rows
        ]
        if physical_identities != expected_identities:
            raise ImportValidationError(
                f"physical ordering validation failed for {relative}: exact identity sequence drift"
            )


def _append_context(context: str | None, line: str) -> str:
    if not context:
        return line
    lines = context.splitlines()
    return context if line in lines else context + "\n" + line


def _branch_publication_context(context: str | None, groups: Sequence[str]) -> str:
    """Refresh one current-AST branch group's exact navigation display."""
    from .body_export_support import _without_generated_identity_residue

    value = ", ".join(sorted(groups))
    label = "正文模板发布组：" + value
    # The caller has already joined this exact member to current branch AST
    # bindings. Do not grant cleanup authority to historical context strings.
    cleaned = _without_generated_identity_residue(
        (context or "").splitlines(), {label: value},
    )
    return _append_context("\n".join(cleaned), label)


def _root_layout_id(spec: TemplateSpec, by_layout: Mapping[str, TemplateSpec]) -> str:
    current = spec
    while current.parent_layout_id is not None:
        current = by_layout[current.parent_layout_id]
    return current.layout_id


def _publication_status(
    members: tuple[TranslationRow, ...],
    *,
    root_template: tuple[str, str, str],
    template_members: frozenset[tuple[str, str, str]],
    preview_templates: bool = False,
) -> tuple[str, str]:
    """Close a publication group from the final rows, never backend evidence."""

    from packages.packager.template_compiler import _uses_translation

    by_identity = {row.exact_identity: row for row in members}
    root = by_identity.get(root_template)
    if root is None:
        return "draft", "template-row-missing"
    if not _uses_translation(root, preview_templates):
        return "draft", "template-stage"
    if any(not _uses_translation(row, preview_templates) for row in members):
        return "draft", "member-stage"
    if any(not _template_markers_are_well_formed(row.translation) for row in members):
        return "draft", "template-markers"
    for identity in template_members:
        row = by_identity.get(identity)
        if row is None:
            return "draft", "template-row-missing"
        if Counter(_TEMPLATE_TOKEN.findall(row.original)) != Counter(_TEMPLATE_TOKEN.findall(row.translation)):
            return "draft", "template-tokens"
    return "closed", "preview-translated-draft" if any(row.stage == 0 for row in members) else "all-members-positive"


def _slot_for_pointer(
    specs: tuple[TemplateSpec, ...], pointer: str
) -> SlotSpec | None:
    matches = [
        slot
        for spec in specs
        for slot in spec.slots
        if pointer == slot.source_pointer or pointer.startswith(slot.source_pointer + "/")
    ]
    return max(matches, key=lambda slot: len(slot.source_pointer), default=None)


def _expected_fixed_pointers(
    specs: tuple[TemplateSpec, ...], document: object
) -> dict[str, tuple[str, ...]]:
    """Project non-empty direct literal children from the current source AST.

    ``owned_assignments`` only contains rows that happened to exist in the
    input snapshot.  That is sufficient for normal migration, but it cannot
    report a direct source literal whose carrier was deleted before export.
    This source-only projection supplies the missing side of the comparison;
    it never uses English/Chinese text matching and never marks a dynamic,
    branch, postpositive, or BuildingBlock descendant as a fixed carrier.
    """

    expected: dict[str, tuple[str, ...]] = {}
    for spec in specs:
        if not template_spec_allows_publication(spec):
            continue
        try:
            source = resolve_pointer(document, spec.source_pointer)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            # The source resolver has already validated the selected template
            # before this seam.  If a custom caller supplies a stale spec,
            # leave it without a speculative ownership claim; the normal
            # resolver will report the stale source identity separately.
            continue
        if not isinstance(source, list):
            continue
        slot_indices = set(spec.source_slot_indices)
        pointers: list[str] = []
        for index, value in enumerate(source):
            if index in slot_indices or not isinstance(value, str) or value == "":
                continue
            prefix = spec.source_pointer.rstrip("/")
            pointers.append(f"{prefix}/{index}" if prefix else f"/{index}")
        expected[spec.layout_id] = tuple(pointers)
    return expected


def _row_slot_order(
    row: TranslationRow, token_numbers: Mapping[str, int]
) -> tuple[int, ...]:
    """Return translator order when valid, otherwise deterministic source order."""

    fallback = tuple(token_numbers.values())
    # A translator may deliberately save a valid template ordering as a draft.
    # Ordering is a display concern, not a publication decision, so stage zero
    # must not discard a non-empty valid translation here.
    text = row.translation
    if not text:
        return fallback
    matches = tuple(match.group(0) for match in _TEMPLATE_TOKEN.finditer(text))
    if (
        len(matches) != len(token_numbers)
        or len(set(matches)) != len(matches)
        or set(matches) != set(token_numbers)
        or text.count("⟦") != len(matches)
        or text.count("⟧") != len(matches)
    ):
        return fallback
    return tuple(token_numbers[token] for token in matches)


def _row_slot_order_with_source(
    row: TranslationRow, token_numbers: Mapping[str, int]
) -> tuple[tuple[int, ...], str]:
    """Return the existing row order with its auditable selection source."""

    order = _row_slot_order(row, token_numbers)
    if not row.translation:
        return order, "source"
    expected = set(token_numbers)
    actual = tuple(match.group(0) for match in _TEMPLATE_TOKEN.finditer(row.translation))
    valid_translation = (
        len(actual) == len(expected)
        and len(set(actual)) == len(actual)
        and set(actual) == expected
        and row.translation.count("⟦") == len(actual)
        and row.translation.count("⟧") == len(actual)
    )
    return order, "translation" if valid_translation else "source"


def _template_translation_has_exact_tokens(
    row: TranslationRow, spec: TemplateSpec
) -> bool:
    """Reject unknown, repeated, or omitted slot tokens before literal removal."""

    expected = {
        f"⟦{slot.name}:{slot.number:02d}⟧"
        for slot in spec.slots
    }
    actual = tuple(match.group(0) for match in _TEMPLATE_TOKEN.finditer(row.translation))
    return (
        len(actual) == len(expected)
        and len(set(actual)) == len(actual)
        and set(actual) == expected
        and row.translation.count("⟦") == len(actual)
        and row.translation.count("⟧") == len(actual)
    )


def _normalize_source_tag_placeholder(
    row: TranslationRow, spec: TemplateSpec, document: object
) -> tuple[TranslationRow, dict[str, str]] | None:
    """Normalize one legacy visible tag only with exact current-source proof.

    A single missing slot, a unique source tag expression and a single visible
    marker form a bijection. Repeated tags, other missing/extra tokens and brace
    choices are deliberately not a migration authority.
    """
    if row.original != spec.canonical_original or not row.translation:
        return None
    if any(mark in row.translation for mark in "{}"):
        return None
    expected = {f"⟦{slot.name}:{slot.number:02d}⟧": slot for slot in spec.slots}
    actual = tuple(match.group(0) for match in _TEMPLATE_TOKEN.finditer(row.translation))
    if (len(set(actual)) != len(actual) or not set(actual) <= set(expected)
            or row.translation.count("⟦") != len(actual)
            or row.translation.count("⟧") != len(actual)):
        return None
    missing = set(expected) - set(actual)
    if len(missing) != 1:
        return None
    token = next(iter(missing))
    slot = expected[token]
    if slot.behavior != "tag":
        return None
    markers: list[str] = []
    for candidate in spec.slots:
        if candidate.behavior != "tag":
            continue
        try:
            node = resolve_pointer(document, candidate.source_pointer)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            return None
        tag = node.get("tag") if isinstance(node, dict) and set(node) == {"tag"} else None
        if (not isinstance(tag, list) or len(tag) != 1
                or not isinstance(tag[0], str) or not tag[0]
                or any(mark in tag[0] for mark in "[]{}")):
            return None
        marker = candidate.source_expression
        if marker != f"[{tag[0]}]":
            return None
        markers.append(marker)
    marker = slot.source_expression
    if (markers.count(marker) != 1
            or sum(candidate.source_expression == marker for candidate in spec.slots) != 1):
        return None
    if (row.translation.count(marker) != 1
            or row.translation.count("[") != 1 or row.translation.count("]") != 1):
        return None
    normalized = replace(row, translation=row.translation.replace(marker, token, 1))
    if not _template_translation_has_exact_tokens(normalized, spec):
        return None
    return normalized, {"marker": marker, "token": token, "source_pointer": slot.source_pointer}


@dataclass(frozen=True)
class _CompleteTemplateMigration:
    """Result of migrating a complete-sentence value into a template row.

    ``status`` deliberately distinguishes an ordinary non-applicable value
    from an unsafe candidate.  The exporter can therefore keep an ambiguous
    full sentence reviewable instead of treating it as a leaf-only seed.
    """

    status: str
    row: TranslationRow | None = None
    detail: str = ""


def _migrate_complete_sentence_template(
    row: TranslationRow, spec: TemplateSpec
) -> _CompleteTemplateMigration:
    """Migrate only a row carrying explicit source-occurrence slot tokens.

    A complete translated sentence with only ``{...}``/``[...]`` choices has
    no occurrence identity.  Its apparent shape is deliberately ignored: it
    remains a manual-review conflict rather than being guessed into slots.
    The exporter bypasses this legacy classifier for an exact canonical row;
    that row retains its payload and must satisfy the normal exact-token gate.
    """

    if (row.relative_path, row.key) != (spec.relative_path, spec.key):
        return _CompleteTemplateMigration("not-applicable")
    if row.original not in {spec.canonical_original, spec.full_source_sentence}:
        return _CompleteTemplateMigration("not-applicable")
    # ``full_source_sentence`` is inherited by nested child templates for
    # display.  It is not the child's local source identity and must never be
    # used to migrate a child row, even if its translation happens to contain
    # the child's exact tokens.
    if row.original == spec.full_source_sentence and spec.parent_layout_id is not None:
        if row.translation:
            return _CompleteTemplateMigration(
                "conflict", detail="child template requires local source occurrence identity"
            )
        return _CompleteTemplateMigration("not-applicable")
    if _template_translation_has_exact_tokens(row, spec):
        if row.original == spec.full_source_sentence:
            return _CompleteTemplateMigration(
                "migrated", row=replace(row, original=spec.canonical_original)
            )
        return _CompleteTemplateMigration("not-applicable")
    if row.translation and (
        row.original == spec.full_source_sentence
        or any(mark in row.translation for mark in "{[")
    ):
        return _CompleteTemplateMigration(
            "conflict", detail="complete sentence has no explicit source slot identity"
        )
    return _CompleteTemplateMigration("not-applicable")


@lru_cache(maxsize=65536)
def _sanitize_template_context(context: str | None) -> str | None:
    """Use the shared context payload cleanup for template exports."""

    return sanitize_context(context)


def _current_template_context_with_notes(
    current: str | None, previous: str | None,
) -> str | None:
    """Refresh generated context without deleting an exact row's notes.

    Source displays and structural headers belong to the current producer.
    Unrecognised lines belong to the translator and stay in their original
    order; they are not interpreted as source or ownership evidence.
    """
    if not previous:
        return current
    # The same producer's exact leading display is one generated block,
    # including wrapped source lines. Removing only its headers would turn
    # those continuation lines into new notes on every roundtrip.
    current = _sanitize_template_context(current)
    if current and previous.startswith(current):
        previous = previous[len(current):].lstrip("\r\n")
    generated = re.compile(
        r"^\s*(?:(?:Source (?:owner|pointer|window|execution path|fingerprint|expression|ordinal|guards)"
        r"|Template (?:members|owners|slot sources)|Parent (?:template|slot)"
        r"|例句|空值例句|完整句子|上文|下文|包含叶子|包含块|Slots|BuildingBlocks"
        r"|所属模板|所属槽位)\s*[:：]|⟦[^⟦⟧]+⟧\s*(?:=>|->|=|:))",
        re.IGNORECASE,
    )
    notes = "\n".join(line for line in previous.splitlines()
                      if not generated.match(line))
    if not notes.strip():
        return current
    return (current + "\n" + notes) if current else notes


_NUMBERED_TEMPLATE_TOKEN = re.compile(r"⟦([^:⟦⟧]+):(\d{2})⟧")


def _migrate_contextual_value_tokens(
    row: TranslationRow, spec: TemplateSpec
) -> TranslationRow | None:
    """Migrate only legacy ``Value`` names proven by the current source spec."""
    old_matches = tuple(_NUMBERED_TEMPLATE_TOKEN.finditer(row.original))
    old_by_number = {int(match.group(2)): match.group(0) for match in old_matches}
    if len(old_matches) != len(old_by_number) or len(old_by_number) != len(spec.slots):
        return None
    replacements: dict[str, str] = {}
    for slot in spec.slots:
        old = old_by_number.get(slot.number)
        new = f"⟦{slot.name}:{slot.number:02d}⟧"
        if old == new:
            continue
        if old != f"⟦Value:{slot.number:02d}⟧" or slot.name == "Value":
            return None
        replacements[old] = new
    if not replacements:
        return None

    def migrated(text: str | None) -> str | None:
        if text is None:
            return None
        for old, new in replacements.items():
            text = text.replace(old, new)
        return text

    original = migrated(row.original)
    translation = migrated(row.translation)
    if original != spec.canonical_original or not isinstance(translation, str):
        return None
    candidate = replace(
        row,
        original=original,
        translation=translation,
        context=migrated(row.context),
    )
    if candidate.translation and not _template_translation_has_exact_tokens(candidate, spec):
        return None
    return candidate


def _replace_obsolete_value_slot_context(
    context: str | None, slot: SlotSpec
) -> str | None:
    if not context or slot.name == "Value":
        return context
    obsolete = f"所属槽位：⟦Value:{slot.number:02d}⟧"
    current = f"所属槽位：⟦{slot.name}:{slot.number:02d}⟧"
    return context.replace(obsolete, current)


def _seed_template_from_legacy(
    spec: TemplateSpec,
    document: object,
    active_by_pointer: Mapping[str, TranslationRow],
    *, source_window: tuple[int, int] | None = None, allow_unowned_layout: bool = False,
) -> tuple[str, int, str | None]:
    """Rebuild a new synthetic row from exact legacy leaves.

    Only direct dynamic children become tokens.  Literal text is taken from
    its exact leaf translation when available, while every leaf below the
    source expression participates in the conservative publication gate.
    """

    source = resolve_pointer(document, spec.source_pointer)
    if not isinstance(source, list):
        raise ImportValidationError(f"template source is not a list: {spec.source_pointer}")
    start, end = source_window if source_window is not None else (0, len(source))
    if not 0 <= start < end <= len(source):
        raise ImportValidationError(f"template source window is invalid: {spec.source_pointer}")
    token_by_pointer = {
        slot.source_pointer: f"⟦{slot.name}:{slot.number:02d}⟧"
        for slot in spec.slots
    }
    all_rows: list[TranslationRow | None] = []
    unusable_literal = False

    def effective_leaf(value: str, pointer: str, *, literal: bool, collect: bool) -> str:
        nonlocal unusable_literal
        row = active_by_pointer.get(pointer)
        if row is None and allow_unowned_layout:
            from .body_export_support import _is_source_only_layout_gap
            if _is_source_only_layout_gap(value):
                return value
        if collect:
            all_rows.append(row)
        if literal and (row is None or (row.stage == 0 and row.translation == "")):
            unusable_literal = True
            return value
        # A positive-stage empty translation is an intentional deletion; a
        # stage-zero empty field is merely an untranslated legacy source.
        if row is not None and (row.translation != "" or row.stage > 0):
            return row.translation
        return value

    def render_source_ast(value: object, pointer: str, *, literal: bool) -> str:
        """Render legacy leaves directly from the source AST for the seed gate."""

        if isinstance(value, str):
            return effective_leaf(value, pointer, literal=literal, collect=True)
        if allow_unowned_layout and _body_transparent_review_control(value, document, pointer):
            return ""
        if isinstance(value, list):
            return "".join(
                render_source_ast(item, f"{pointer}/{index}", literal=literal)
                for index, item in enumerate(value)
            )
        if not isinstance(value, dict):
            return ""
        if "condition" in value:
            then = value.get("then")
            otherwise = value.get("otherwise")
            primary = (
                render_source_ast(then, f"{pointer}/then", literal=literal)
                if then is not None
                else ""
            )
            if otherwise is not None:
                render_source_ast(otherwise, f"{pointer}/otherwise", literal=literal)
            return primary
        if len(value) != 1:
            return ""
        key = next(iter(value))
        alternatives = value[key]
        if not isinstance(alternatives, list):
            return ""
        rendered = [
            render_source_ast(item, f"{pointer}/{key}/{index}", literal=literal)
            for index, item in enumerate(alternatives)
        ]
        return next((candidate for candidate in rendered if candidate), "")

    def render_seed_literal(value: object, pointer: str) -> str:
        """Render a static seed segment without contributing to source coverage."""

        if isinstance(value, str):
            return effective_leaf(value, pointer, literal=True, collect=False)
        if allow_unowned_layout and _body_transparent_review_control(value, document, pointer):
            return ""
        if isinstance(value, list):
            return "".join(
                render_seed_literal(item, f"{pointer}/{index}")
                for index, item in enumerate(value)
            )
        return ""

    def render_slot_representative(value: object, pointer: str) -> str:
        """Independently render a seeded slot's representative legacy value."""

        if isinstance(value, str):
            return effective_leaf(value, pointer, literal=False, collect=False)
        if allow_unowned_layout and _body_transparent_review_control(value, document, pointer):
            return ""
        if isinstance(value, list):
            return "".join(
                render_slot_representative(item, f"{pointer}/{index}")
                for index, item in enumerate(value)
            )
        if not isinstance(value, dict):
            return ""
        if "condition" in value:
            then = value.get("then")
            otherwise = value.get("otherwise")
            primary = (
                render_slot_representative(then, f"{pointer}/then")
                if then is not None
                else ""
            )
            if otherwise is not None:
                render_slot_representative(otherwise, f"{pointer}/otherwise")
            return primary
        if len(value) != 1:
            return ""
        key = next(iter(value))
        alternatives = value[key]
        if not isinstance(alternatives, list):
            return ""
        rendered = [
            render_slot_representative(item, f"{pointer}/{key}/{index}")
            for index, item in enumerate(alternatives)
        ]
        return next((candidate for candidate in rendered if candidate), "")

    expected = "".join(
        render_source_ast(
            value,
            f"{spec.source_pointer}/{index}",
            literal=f"{spec.source_pointer}/{index}" not in token_by_pointer,
        )
        for index, value in enumerate(source[start:end], start)
    )
    seeded: list[str] = []
    for index, value in enumerate(source[start:end], start):
        pointer = f"{spec.source_pointer}/{index}"
        token = token_by_pointer.get(pointer)
        seeded.append(token if token is not None else render_seed_literal(value, pointer))

    translation = "".join(seeded)
    replacements = {
        token: render_slot_representative(resolve_pointer(document, pointer), pointer)
        for pointer, token in token_by_pointer.items()
    }
    actual = _TEMPLATE_TOKEN.sub(
        lambda match: replacements.get(match.group(0), match.group(0)), translation
    )
    closed = bool(all_rows) and all(
        row is not None
        and effective_text_stage(row.translation, row.stage) > 0
        and not _is_published_whitespace(row)
        for row in all_rows
    )
    equivalent = actual.encode("utf-8") == expected.encode("utf-8")
    if unusable_literal:
        return translation, 0, "template-seed-unusable-literal"
    if not closed:
        return translation, 0, "template-seed-incomplete-or-unsafe-legacy"
    if not equivalent:
        return translation, 0, "template-seed-preview-mismatch"
    return translation, min(row.stage for row in all_rows if row is not None), None


def _complete_body_empty_donor_stage(
    candidate: object, path: str, translation: str,
    legacy_rows_by_path: Mapping[str, Sequence[object]],
    source_documents: Mapping[str, object], registry_snapshot: Mapping[str, object],
    *, registry_index: object = None, legacy_index: object = None,
) -> int:
    """Retain approval only for an exact complete frame, not byte-change luck.

    New source-review frames use the same complete author gate whether an
    approved fixed donor is empty or nonempty. Every visible leaf in every
    current slot alternative must bind once and
    have positive integer author stage. Only absent pure-layout/empty AST
    gaps are copied. No equal target alone, unexecuted branch borrowing or
    whole-parent approval from a partial fixed contributor is accepted.
    """
    from .body_export_support import (
        _identity_record,
        _is_source_only_layout_gap,
        _legacy_building_block_leaf,
        _legacy_row_for_entry,
        _legacy_seed_index,
        _registry_index_entries,
        _registry_seed_index,
        _source_document,
    )
    from .body_source_guards import _value
    identity = _identity_record(_value(candidate, "identity", None))
    owner, pointer = str(identity["document_id"]), str(identity["source_pointer"])
    window = tuple(identity["window"])
    try:
        document = _source_document(source_documents, owner)
        source = resolve_pointer(document, pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return 0
    if not isinstance(source, list) or not 0 <= window[0] < window[1] <= len(source):
        return 0
    slot_by_pointer, slots = {}, []
    for slot in _value(candidate, "slots", ()):
        absolute, token = _value(slot, "absolute_pointer"), _value(slot, "token")
        if not isinstance(absolute, str) or not absolute.startswith(pointer + "/"):
            return 0
        suffix = absolute[len(pointer) + 1:]
        if not suffix.isascii() or not suffix.isdigit() or str(int(suffix)) != suffix:
            return 0
        if not window[0] <= int(suffix) < window[1] or absolute in slot_by_pointer:
            return 0
        number = _value(slot, "number")
        match = _NUMBERED_TEMPLATE_TOKEN.fullmatch(token) if isinstance(token, str) else None
        if type(number) is not int or number <= 0 or match is None or match.group(2) != f"{number:02d}":
            return 0
        slot_by_pointer[absolute] = token
        slots.append(SimpleNamespace(source_pointer=absolute, name=match.group(1), number=int(match.group(2))))
    if not slots or len({slot.number for slot in slots}) != len(slots):
        return 0
    frame = []
    for index in range(*window):
        absolute, value = f"{pointer}/{index}", source[index]
        if absolute in slot_by_pointer:
            if isinstance(value, str):
                return 0
            frame.append(slot_by_pointer[absolute])
        elif isinstance(value, str):
            frame.append(value)
        elif not _body_transparent_review_control(value, document, absolute):
            return 0
    original = _value(candidate, "original")
    if "".join(frame) != original or Counter(_TEMPLATE_TOKEN.findall(translation)) != Counter(slot_by_pointer.values()):
        return 0
    registry_index = registry_index or _registry_seed_index(registry_snapshot)
    legacy_index = legacy_index or _legacy_seed_index(legacy_rows_by_path)
    active = {}
    def bind(value: object, absolute: str) -> bool:
        if isinstance(value, str):
            entries = tuple(entry for entry in _registry_index_entries(registry_index, owner, absolute)
                            if entry.get("translation_file") == path)
            indexed = None
            if entries:
                if len(entries) != 1 or entries[0].get("original_sentinel", {}).get("value") != value:
                    return False
                indexed, _ = _legacy_row_for_entry(entries[0], legacy_index)
                if indexed is None:
                    return False
            elif pointer.startswith("/buildingBlocks/"):
                indexed, state = _legacy_building_block_leaf(
                    candidate, path, absolute, value, legacy_rows_by_path.get(path, ()), legacy_index)
                if indexed is None and state not in (None, "missing"):
                    return False
            if indexed is None:
                return _is_source_only_layout_gap(value)
            row = indexed[0]
            if (not isinstance(row, TranslationRow) or type(row.stage) is not int
                    or effective_text_stage(row.translation, row.stage) <= 0 or _is_published_whitespace(row)):
                return False
            active[absolute] = row
            return True
        if isinstance(value, list):
            return all(bind(child, f"{absolute}/{index}") for index, child in enumerate(value))
        if _body_transparent_review_control(value, document, absolute):
            return True
        if not isinstance(value, Mapping):
            return False
        if "condition" in value:
            return "then" in value and all(bind(value[key], absolute + "/" + key)
                                           for key in ("then", "otherwise") if key in value)
        if len(value) == 1:
            key = next(iter(value))
            if key in {"tag", "cycle", "random", "sequence"} and isinstance(value[key], list):
                return bind(value[key], absolute + "/" + key)
        # Source shape is not author approval for an opaque invocation. A
        # whole-author frame may cover it at the later exact-window seam;
        # unrelated approved fixed leaves cannot approve its call/params.
        return False
    if not all(bind(source[index], f"{pointer}/{index}") for index in range(*window)) or not active:
        return 0
    spec = SimpleNamespace(source_pointer=pointer, slots=tuple(slots))
    seeded, stage, reason = _seed_template_from_legacy(
        spec, document, active, source_window=window, allow_unowned_layout=True)
    return stage if reason is None and seeded == translation else 0


_BODY_TEMPLATE_SUFFIXES = (".__body_template__", ".__postpositive_template__")


def _project_closed_body_sequence(
    specs: Sequence[TemplateSpec],
    template_rows: Sequence[TranslationRow],
    owned_assignments: Sequence[tuple[TranslationRow, str, int | None, str]],
    branch_member_identities: set[tuple[str, str, str]],
    row_source_ordinals: Mapping[
        tuple[str, str, str], tuple[int, ...] | None
    ],
    layout_source_ordinals: Mapping[str, tuple[int, ...] | None],
    body_physical_sequence: Sequence[tuple[str, str, str]] | None,
    body_sequence_components: Sequence[Sequence[tuple[str, str, str]]] | None,
    unowned_rows: Sequence[TranslationRow] = (),
) -> tuple[tuple[str, str, str], tuple[tuple[tuple[str, str, str], ...], ...]] | None:
    """Validate and consume the one closed body sequence supplied by L2.

    This function is deliberately a consumer boundary.  It does not infer
    parentage, construct edges, sort pointers, or run a second DFS.  L2 owns
    the closed identity sequence and component boundaries; L3 only verifies
    that the sequence can be mapped bijectively to the rows being written and
    returns the exact component blocks for the final merge.
    """

    body_specs = tuple(
        spec for spec in specs if spec.key.endswith(_BODY_TEMPLATE_SUFFIXES)
    )
    if not body_specs:
        if (
            body_physical_sequence is None
            and body_sequence_components is None
            and any(row.key.endswith(_BODY_TEMPLATE_SUFFIXES) for row in unowned_rows)
        ):
            raise ImportValidationError(
                "body physical sequence proof missing: closed sequence"
            )
        if body_physical_sequence is not None or body_sequence_components is not None:
            # Review-only body roots do not have TemplateSpec entries.  They
            # still enter the same ordering seam as unowned rows, but their
            # immutable source sequence remains authoritative.
            # ``unowned_rows`` also carries historical body roots from review
            # snapshots.  Their synthetic key can still look source-shaped,
            # but without an entry in the current source-ordinal map they have
            # no L2 proof for this export.  Keep those rows in the ordinary
            # stream so their translations remain visible; only the exact
            # current identities may participate in the closed sequence.
            review_identities = {
                row.exact_identity
                for row in unowned_rows
                if row.key.endswith(_BODY_TEMPLATE_SUFFIXES)
                and row_source_ordinals.get(row.exact_identity) is not None
            }
            if review_identities and (
                body_physical_sequence is None or body_sequence_components is None
            ):
                raise ImportValidationError(
                    "body physical sequence proof missing: closed sequence"
                )
            sequence = tuple(body_physical_sequence or ())
            if review_identities != set(sequence) or len(sequence) != len(review_identities):
                raise ImportValidationError(
                    "body physical sequence proof invalid: identity set mismatch"
                )
            components = tuple(tuple(component) for component in (body_sequence_components or ()))
            flattened = tuple(identity for component in components for identity in component)
            if flattened != sequence or len(flattened) != len(set(flattened)):
                raise ImportValidationError(
                    "body physical sequence proof invalid: component sequence mismatch"
                )
            if any(identity not in review_identities for identity in flattened):
                raise ImportValidationError(
                    "body physical sequence proof invalid: component identity closure"
                )
            if any(row_source_ordinals.get(identity) is None for identity in sequence):
                raise ImportValidationError(
                    "body physical sequence proof missing: source ordinal"
                )
            return sequence, components
        return None
    if body_physical_sequence is None or body_sequence_components is None:
        raise ImportValidationError(
            "body physical sequence proof missing: closed sequence"
        )

    if len(specs) != len(template_rows):
        raise ImportValidationError(
            "body physical sequence proof missing: template row/layout closure"
        )

    template_by_layout: dict[str, TranslationRow] = {}
    template_identity_to_layout: dict[tuple[str, str, str], str] = {}
    for spec, row in zip(specs, template_rows):
        if (
            row.relative_path != spec.relative_path
            or row.key != spec.key
            or row.original != spec.canonical_original
        ):
            raise ImportValidationError(
                "body physical sequence proof missing: template row "
                f"{spec.layout_id}"
            )
        if spec.layout_id in template_by_layout:
            raise ImportValidationError(
                "body physical sequence proof missing: duplicate layout"
            )
        if row.exact_identity in template_identity_to_layout:
            raise ImportValidationError(
                "body physical sequence proof missing: duplicate exact identity"
            )
        template_by_layout[spec.layout_id] = row
        template_identity_to_layout[row.exact_identity] = spec.layout_id

    body_layouts = {spec.layout_id for spec in body_specs}
    for spec in body_specs:
        if spec.parent_layout_id is not None and spec.parent_layout_id not in body_layouts:
            raise ImportValidationError(
                "body physical sequence proof missing: parent layout "
                f"{spec.parent_layout_id!r}"
            )
        if spec.parent_layout_id is not None and spec.parent_slot_number is None:
            raise ImportValidationError(
                "body physical sequence proof missing: parent slot "
                f"{spec.layout_id!r}"
            )
        unknown_children = tuple(
            child_layout_id
            for child_layout_id in spec.child_layout_ids
            if child_layout_id not in body_layouts
        )
        if unknown_children:
            raise ImportValidationError(
                "body physical sequence proof missing: child layout "
                f"{unknown_children[0]!r}"
            )
    body_template_identities = {
        template_by_layout[spec.layout_id].exact_identity for spec in body_specs
    }
    row_by_identity: dict[tuple[str, str, str], TranslationRow] = {
        row.exact_identity: row for row in template_rows
    }
    body_identities = set(body_template_identities)
    assignment_owner_seen: set[
        tuple[tuple[str, str, str], str]
    ] = set()
    slots_by_layout = {
        spec.layout_id: {slot.number: slot for slot in spec.slots}
        for spec in body_specs
    }
    for row, layout_id, slot_number, pointer in owned_assignments:
        if layout_id not in body_layouts:
            continue
        if row.relative_path != template_by_layout[layout_id].relative_path:
            raise ImportValidationError(
                "body physical sequence proof missing: assignment route "
                f"{row.exact_identity!r}"
            )
        if slot_number is None:
            raise ImportValidationError(
                "body physical sequence proof missing: fixed assignment "
                f"{row.exact_identity!r}"
            )
        slot = slots_by_layout[layout_id].get(slot_number)
        if slot is None:
            raise ImportValidationError(
                "body physical sequence proof missing: assignment slot "
                f"{layout_id}:{slot_number}"
            )
        if not (pointer == slot.source_pointer or pointer.startswith(slot.source_pointer + "/")):
            raise ImportValidationError(
                "body physical sequence proof missing: assignment pointer "
                f"{layout_id}:{pointer}"
            )
        if row.exact_identity in branch_member_identities:
            raise ImportValidationError(
                "body physical sequence proof invalid: branch member duplicated "
                f"{row.exact_identity!r}"
            )
        owner_key = (row.exact_identity, layout_id)
        if owner_key in assignment_owner_seen:
            raise ImportValidationError(
                "body physical sequence proof missing: duplicate assignment "
                f"{row.exact_identity!r}"
            )
        assignment_owner_seen.add(owner_key)
        body_identities.add(row.exact_identity)
        row_by_identity[row.exact_identity] = row

    try:
        sequence = tuple(body_physical_sequence)
    except TypeError as exc:
        raise ImportValidationError(
            "body physical sequence proof invalid: sequence is not iterable"
        ) from exc
    if len(sequence) != len(set(sequence)):
        raise ImportValidationError(
            "body physical sequence proof invalid: duplicate exact identity"
        )
    if set(sequence) != body_identities:
        raise ImportValidationError(
            "body physical sequence proof invalid: identity set mismatch"
        )
    for identity in sequence:
        if identity not in row_by_identity:
            raise ImportValidationError(
                "body physical sequence proof invalid: unknown row "
                f"{identity!r}"
            )
        layout_id = template_identity_to_layout.get(identity)
        ordinal = (
            layout_source_ordinals.get(layout_id)
            if layout_id is not None
            else row_source_ordinals.get(identity)
        )
        if ordinal is None:
            raise ImportValidationError(
                "body physical sequence proof missing: source ordinal "
                f"{identity!r}"
            )

    try:
        components = tuple(tuple(component) for component in body_sequence_components)
    except TypeError as exc:
        raise ImportValidationError(
            "body physical sequence proof invalid: components are not iterable"
        ) from exc
    if not components or any(not component for component in components):
        raise ImportValidationError(
            "body physical sequence proof missing: empty component"
        )
    flattened = tuple(identity for component in components for identity in component)
    if flattened != sequence:
        raise ImportValidationError(
            "body physical sequence proof invalid: component sequence mismatch"
        )
    if len(flattened) != len(set(flattened)) or set(flattened) != body_identities:
        raise ImportValidationError(
            "body physical sequence proof invalid: component identity closure"
        )
    return sequence, components


def _order_export_rows(
    specs: tuple[TemplateSpec, ...],
    template_rows: list[TranslationRow],
    owned_assignments: list[tuple[TranslationRow, str, int | None, str]],
    unowned_rows: list[TranslationRow],
    branch_rows: list[TranslationRow],
    branch_members: Mapping[
        tuple[str, str, str],
        tuple[tuple[str, int, tuple[str, str, str]], ...],
    ],
    row_source_ordinals: Mapping[
        tuple[str, str, str], tuple[int, ...] | None
    ] | None = None,
    layout_source_ordinals: Mapping[str, tuple[int, ...] | None] | None = None,
    branch_source_ordinals: Mapping[
        tuple[str, str, str], tuple[int, ...] | None
    ] | None = None,
    *,
    body_physical_sequence: Sequence[tuple[str, str, str]] | None = None,
    body_sequence_components: Sequence[
        Sequence[tuple[str, str, str]]
    ] | None = None,
    body_provenance: Mapping[tuple[str, str, str], RowProvenance] | None = None,
    source_pointers: Mapping[tuple[str, str, str], str] | None = None,
    row_provenance_out: dict[tuple[str, str, str], RowProvenance] | None = None,
) -> tuple[
    list[TranslationRow],
    tuple[OrderingAuditRecord, ...],
    tuple[OrderingResidualRecord, ...],
]:
    """Group synthetic rows with their leaves in translator-visible slot order."""

    row_source_ordinals = row_source_ordinals or {}
    layout_source_ordinals = layout_source_ordinals or {}
    branch_source_ordinals = branch_source_ordinals or {}

    # Validate the closed L2 body projection before any legacy DFS/merge
    # scaffolding is built.  This keeps malformed parent/layout proof from
    # leaking as a KeyError or being hidden by the old ordering path.
    branch_member_identities = {
        identity
        for members in branch_members.values()
        for _, _, identity in members
    }
    body_projection = _project_closed_body_sequence(
        specs,
        template_rows,
        owned_assignments,
        branch_member_identities,
        row_source_ordinals,
        layout_source_ordinals,
        body_physical_sequence,
        body_sequence_components,
        unowned_rows,
    )

    all_leaf_rows = [
        *(row for row, _, _, _ in owned_assignments),
        *unowned_rows,
    ]
    leaf_by_identity = {row.exact_identity: row for row in all_leaf_rows}
    template_by_layout = {
        spec.layout_id: row for spec, row in zip(specs, template_rows)
    }
    specs_by_layout = {spec.layout_id: spec for spec in specs}
    children: dict[tuple[str, int], list[TemplateSpec]] = {}
    for spec in specs:
        if spec.parent_layout_id is None or spec.parent_slot_number is None:
            continue
        children.setdefault(
            (spec.parent_layout_id, spec.parent_slot_number), []
        ).append(spec)

    leaves_by_slot: dict[tuple[str, int], list[tuple[str, TranslationRow]]] = {}
    for row, layout_id, slot_number, pointer in owned_assignments:
        if slot_number is not None:
            leaves_by_slot.setdefault((layout_id, slot_number), []).append(
                (pointer, row)
            )

    # A shared definition can be referenced by more than one owner.  Physical
    # export rows remain occurrence-identity based, but the shared row itself
    # is emitted once; the source-ordered owner walk below determines which
    # group receives it.
    expected_rows = [*template_rows, *branch_rows, *all_leaf_rows]
    expected_identities: list[tuple[str, str, str]] = []
    expected_identity_set: set[tuple[str, str, str]] = set()
    for row in expected_rows:
        if row.exact_identity in expected_identity_set:
            continue
        expected_identity_set.add(row.exact_identity)
        expected_identities.append(row.exact_identity)

    emitted: set[tuple[str, str, str]] = set()
    audit_drafts: list[
        tuple[
            str,
            str | None,
            TranslationRow,
            tuple[int, ...],
            str,
            tuple[tuple[int, str, TranslationRow], ...],
        ]
    ] = []
    external_body_sequence = body_physical_sequence is not None

    def collect_template_members(spec: TemplateSpec) -> None:
        row = template_by_layout[spec.layout_id]
        emitted.add(row.exact_identity)
        token_numbers = {
            f"⟦{slot.name}:{slot.number:02d}⟧": slot.number
            for slot in spec.slots
        }
        token_order, order_source = _row_slot_order_with_source(row, token_numbers)
        if external_body_sequence and spec.key.endswith(_BODY_TEMPLATE_SUFFIXES):
            audit_drafts.append(
                ("concat", spec.layout_id, row, token_order, order_source, ())
            )
            return
        # Visit the spec tree in source order to assign each legacy leaf to
        # its first owner for the audit and typed review group.
        direct_members: list[tuple[int, str, TranslationRow]] = []
        all_members: list[tuple[str, int, str, object]] = []
        for slot_number, slot in ((slot.number, slot) for slot in spec.slots):
            all_members.extend(
                (child.source_pointer, slot_number, "child", child)
                for child in children.get((spec.layout_id, slot_number), ())
            )
            all_members.extend(
                (pointer, slot_number, "leaf", leaf)
                for pointer, leaf in leaves_by_slot.get((spec.layout_id, slot_number), ())
            )
        for _, slot_number, kind, member in sorted(
            all_members, key=lambda item: _pointer_sort_key(item[0])
        ):
            if kind == "child":
                direct_members.append(
                    (
                        slot_number,
                        "child-template",
                        template_by_layout[member.layout_id],
                    )
                )
                collect_template_members(member)  # type: ignore[arg-type]
            else:
                if member.exact_identity in branch_member_identities:
                    continue
                if member.exact_identity in emitted:
                    continue
                direct_members.append((slot_number, "leaf", member))
                emitted.add(member.exact_identity)
        audit_drafts.append(
            (
                "concat",
                spec.layout_id,
                row,
                token_order,
                order_source,
                tuple(direct_members),
            )
        )
    root_specs: list[TemplateSpec] = [
        spec for spec in specs if spec.parent_layout_id is None
    ]
    root_specs.sort(
        key=lambda spec: (
            layout_source_ordinals.get(spec.layout_id) is None,
            layout_source_ordinals.get(spec.layout_id) or (),
            specs.index(spec),
        )
    )
    for spec in root_specs:
        collect_template_members(spec)
    for spec in specs:
        if template_by_layout[spec.layout_id].exact_identity not in emitted:
            collect_template_members(spec)

    branch_ordinals = dict(branch_source_ordinals)
    for row in branch_rows:
        members = branch_members.get(row.exact_identity, ())
        token_numbers = {token: number for token, number, _ in members}
        token_order, order_source = _row_slot_order_with_source(row, token_numbers)
        direct_members: list[tuple[int, str, TranslationRow]] = []
        for _, number, identity in members:
            leaf = leaf_by_identity.get(identity)
            if leaf is not None:
                direct_members.append((number, "leaf", leaf))
        audit_drafts.append(
            ("branch", None, row, token_order, order_source, tuple(direct_members))
        )
        member_ordinals = [
            row_source_ordinals.get(identity)
            for _, _, identity in members
            if row_source_ordinals.get(identity) is not None
        ]
        ordinal = branch_source_ordinals.get(row.exact_identity)
        if ordinal is None and member_ordinals:
            branch_ordinals[row.exact_identity] = min(member_ordinals)
    # Ordinary source occurrences inside a root's exact ordinal/window are
    # part of its presentation walk even when they are not translation slots.
    # Do not let a whole-root merge block push them past all nested children.
    presentation_members: dict[tuple[str, str, str], list[tuple[str, str, str]]] = {}
    for spec in specs:
        identity = template_by_layout[spec.layout_id].exact_identity
        presentation_members.setdefault(identity, [])
        if spec.parent_layout_id is not None:
            parent = template_by_layout[spec.parent_layout_id].exact_identity
            presentation_members.setdefault(parent, []).append(identity)
    for member, layout_id, _slot_number, _pointer in owned_assignments:
        presentation_members[template_by_layout[layout_id].exact_identity].append(member.exact_identity)
    for row in branch_rows:
        presentation_members[row.exact_identity] = [identity for _token, _number, identity in branch_members.get(row.exact_identity, ())]
    presentation_ordinals = dict(row_source_ordinals)
    presentation_root_ordinals = {
        # Layout ordinals address the containing array, while the inline
        # proof below addresses its half-open [0, child_count) window.  A
        # dictionary rank (for example then=1) is not that window's start.
        template_by_layout[spec.layout_id].exact_identity: (
            (*ordinal, 0) if (ordinal := layout_source_ordinals.get(spec.layout_id)) is not None
            else None
        )
        for spec in specs
    }
    presentation_root_ordinals.update(branch_ordinals)
    presentation_windows = {}
    presentation_pointers = dict(source_pointers or {})
    presentation_pointers.update((row.exact_identity, pointer) for row, _layout, _slot, pointer in owned_assignments)
    for spec in specs:
        identity = template_by_layout[spec.layout_id].exact_identity
        presentation_pointers[identity] = spec.source_pointer
        presentation_windows[identity] = (0, spec.source_child_count)
    for row in [*template_rows, *branch_rows]:
        match = re.search(r"^Source window:\s*\[(\d+),\s*(\d+)\]", row.context or "", re.MULTILINE)
        if match and int(match[2]) > int(match[1]):
            presentation_windows.setdefault(row.exact_identity, (int(match[1]), int(match[2])))
        pointer_match = _SOURCE_POINTER_CONTEXT.search(row.context or "")
        if pointer_match:
            presentation_pointers.setdefault(row.exact_identity, pointer_match.group("pointer"))
    provenance = dict(body_provenance or {})
    for _, layout_id, row, _, _, members in audit_drafts:
        if layout_id is None:
            provenance.setdefault(row.exact_identity, RowProvenance(
                source_pointer=presentation_pointers.get(row.exact_identity),
                window=presentation_windows.get(row.exact_identity),
                owner_key=row.key,
                slot_names=tuple(_TEMPLATE_TOKEN.findall(row.original)),
                members=tuple(member.exact_identity for _, _, member in members),
            ))
            continue
        spec = specs_by_layout[layout_id]
        slot_sources = tuple((f"⟦{slot.name}:{slot.number:02d}⟧", slot.source_pointer) for slot in spec.slots)
        provenance.setdefault(row.exact_identity, RowProvenance(
            source_pointer=spec.source_pointer,
            window=(0, spec.source_child_count),
            owner_key=row.key,
            slot_names=tuple(token for token, _ in slot_sources),
            members=tuple(member.exact_identity for _, _, member in members),
            slot_sources=slot_sources,
        ))
    # Bind current body slots to surviving route rows. The draft migration
    # proof requires every source literal, including fixed skeleton carriers
    # that may already have been absorbed in an earlier export.
    members_by_slot_pointer: dict[tuple[str, str], list[tuple[str, str, str]]] = {}
    for identity in expected_identities:
        pointer = presentation_pointers.get(identity)
        if (proof := provenance.get(identity)) is not None and proof.source_pointer is not None:
            pointer = proof.source_pointer
            if proof.window is not None:
                pointer = child_pointer(pointer, proof.window[0])
        if pointer is not None:
            parts = pointer.split("/")
            for depth in range(2, len(parts) + 1):
                members_by_slot_pointer.setdefault((identity[0], "/".join(parts[:depth])), []).append(identity)

    precedence: dict[tuple[str, str, str], list[tuple[str, str, str]]] = {}
    for identity in expected_identities:
        proof = provenance.get(identity)
        if proof is None or proof.owner_key != identity[1]:
            continue
        if proof.source_pointer is not None and proof.window is not None:
            presentation_pointers[identity] = proof.source_pointer
            presentation_windows[identity] = proof.window
            presentation_members.setdefault(identity, [])
            presentation_root_ordinals.setdefault(identity, row_source_ordinals.get(identity))
        if any(member[0] != identity[0] for member in proof.members):
            raise ImportValidationError(f"template ownership crosses translation routes: {identity!r}")
        members = tuple(member for member in proof.members if member in expected_identity_set)
        if len(members) != len(set(members)):
            raise ImportValidationError(f"duplicate formal ownership edge: {identity!r}")
        if identity[1].endswith(_BODY_TEMPLATE_SUFFIXES):
            members = tuple(dict.fromkeys((
                *members,
                *(member for _, pointer in proof.slot_sources
                  for member in members_by_slot_pointer.get((identity[0], pointer), ())
                  if member != identity),
            )))
        precedence[identity] = list(members)
        if row_provenance_out is not None:
            row_provenance_out[identity] = replace(proof, members=members)
    body_identities = set()
    if body_projection is not None:
        body_identities.update(body_projection[0])
        for component in body_projection[1]:
            for previous, following in zip(component, component[1:]):
                precedence.setdefault(previous, []).append(following)

    source_ordinals = {**presentation_ordinals, **presentation_root_ordinals}
    presentation_members = _source_presentation_members(
        presentation_members, presentation_pointers, presentation_windows,
        identities=expected_identities, source_ordinals=source_ordinals,
        include_ordinal_descendants=True,
    )
    physical_edges = {identity: [] for identity in expected_identities}
    for owner, members in presentation_members.items():
        for member in members:
            if member not in expected_identity_set:
                continue
            # The source graph already established the order between body
            # identities. Route-level presentation adds only the other rows.
            if owner not in body_identities or member not in body_identities:
                physical_edges[owner].append(member)

    staged_rows = {row.exact_identity: row for row in expected_rows}
    ordering_ordinals = {
        identity: (0, *ordinal) if (ordinal := source_ordinals.get(identity)) is not None else (1, index)
        for index, identity in enumerate(expected_identities)
    }
    components = project_physical_identity_components(
        expected_identities, physical_edges, ordering_ordinals, precedence=precedence,
    )
    ordered = [staged_rows[identity] for component in components for identity in component]
    row_numbers = {
        row.exact_identity: number
        for number, row in enumerate(ordered, start=1)
    }
    audits = tuple(
        sorted(
            (
                OrderingAuditRecord(
                    template_kind=template_kind,
                    layout_id=layout_id,
                    relative_path=row.relative_path,
                    key=row.key,
                    original=row.original,
                    translation=row.translation,
                    stage=row.stage,
                    row_number=row_numbers[row.exact_identity],
                    token_order=token_order,
                    order_source=order_source,
                    direct_members=tuple(
                        OrderingAuditMember(
                            slot_number=slot_number,
                            kind=kind,
                            relative_path=member.relative_path,
                            key=member.key,
                            original=member.original,
                            row_number=row_numbers[member.exact_identity],
                        )
                        for slot_number, kind, member in direct_members
                    ),
                )
                for (
                    template_kind,
                    layout_id,
                    row,
                    token_order,
                    order_source,
                    direct_members,
                ) in audit_drafts
            ),
            key=lambda audit: audit.row_number,
        )
    )
    residuals = tuple(
        OrderingResidualRecord(layout_id=layout_id, relative_path=row.relative_path,
                               key=row.key, original=row.original,
                               source_pointer=pointer, row_number=row_numbers[row.exact_identity])
        for row, layout_id, slot_number, pointer in sorted(
            owned_assignments, key=lambda item: _pointer_sort_key(item[3])
        ) if slot_number is None
    )
    return ordered, audits, residuals




def _source_occurrence_ordinal_or_none(
    document: object, pointer: str
) -> tuple[int, ...] | None:
    """Return current story occurrence order for a discovered source node."""

    try:
        return source_occurrence_ordinal(document, pointer)
    except ImportValidationError:
        return None


def _source_window_ordinal_or_none(
    document: object, pointer: str, window: tuple[int, int]
) -> tuple[int, ...] | None:
    """Return the exact AST position of an audited branch window."""

    try:
        return source_window_ordinal(document, pointer, window)
    except ImportValidationError:
        return None


# A resolved item retains its input row, and catalog resolution depends on
# stage. Exact identity alone would reuse old translations, contexts or the
# stage-zero compatibility target after a later platform update.


def _catalog_passthrough_routes(
    baseline_rows: Mapping[str, Sequence[TranslationRow]], source_root: Path
) -> dict[str, tuple[TranslationRow, ...]]:
    """Retain static inventory exchange rows without inventing an occurrence.

    Inventory transport keys can collapse distinct source occurrences. Only
    routes whose actual source has no discoverable templates may bypass the
    template exporter's resolver; formal importer/registry resolution stays
    strict. Synthetic rows and source layouts retain the normal strict path.
    """
    result: dict[str, tuple[TranslationRow, ...]] = {}
    for relative, rows in baseline_rows.items():
        if not rows:
            continue
        spec = _document_for(relative)
        if spec.adapter != "keyed-catalog" or spec.relative_path != "inventory.json":
            continue
        if any(_is_synthetic_template_key(row.key) for row in rows):
            continue
        _, document = _read_source_document(source_root, spec)
        if not discover_templates(relative, spec.id, document):
            result[relative] = tuple(rows)
    return result






def _cross_slot_findings(
    relative: str,
    specs: tuple[TemplateSpec, ...],
    document: object,
    active_rows: Mapping[str, TranslationRow],
) -> list[MigrationClassification]:
    findings: list[MigrationClassification] = []
    for spec in specs:
        for left, right in zip(spec.slots, spec.slots[1:]):
            if left.behavior not in ("cycle", "random") or right.behavior != left.behavior:
                continue
            left_node = resolve_pointer(document, left.source_pointer)
            right_node = resolve_pointer(document, right.source_pointer)
            if not isinstance(left_node, dict) or not isinstance(right_node, dict):
                continue
            left_values = left_node.get(left.behavior)
            right_values = right_node.get(right.behavior)
            if not isinstance(left_values, list) or not isinstance(right_values, list):
                continue
            if len(left_values) != len(right_values) or not left_values:
                continue
            left_pointers = [f"{left.source_pointer}/{left.behavior}/{index}" for index in range(len(left_values))]
            right_pointers = [f"{right.source_pointer}/{right.behavior}/{index}" for index in range(len(right_values))]
            if not all(pointer in active_rows and active_rows[pointer].stage > 0 for pointer in (*left_pointers, *right_pointers)):
                continue
            findings.append(
                MigrationClassification(
                    "indexed-cross-slot-borrowing",
                    relative,
                    spec.key,
                    " | ".join(map(str, left_values)),
                    "adjacent indexed alternatives: " + " | ".join(map(str, right_values)),
                )
            )
    return findings


def _paths_overlap(left: Path, right: Path) -> bool:
    return left == right or left.is_relative_to(right) or right.is_relative_to(left)


def _canonical_render_document_id(document_id: str) -> str:
    # Lazy to keep the registry/compiler -> exporter import graph acyclic.
    from packages.packager.core import canonical_render_document_id

    return canonical_render_document_id(document_id)


def _render_inventory_inputs(
    *,
    relative_specs: Mapping[str, Any],
    documents: Mapping[str, object],
    templates_by_relative: Mapping[str, tuple[TemplateSpec, ...]],
    relative_paths: tuple[str, ...],
) -> tuple[
    tuple[RenderRoute, ...],
    dict[str, object],
    dict[str, tuple[TemplateSpec, ...]],
]:
    """Canonicalize exporter-resident data for the file-free inventory builder."""
    source_documents: dict[str, object] = {}
    selected_by_document: dict[str, list[TemplateSpec]] = {}
    for relative in relative_paths:
        spec = relative_specs.get(relative)
        if spec is None:
            continue
        document_id = _canonical_render_document_id(spec.id)
        document = documents[spec.id]
        existing = source_documents.get(document_id)
        if existing is None:
            source_documents[document_id] = document
        elif existing != document:
            raise ImportValidationError(
                f"render inventory canonical document collision: {document_id}"
            )
        selected_by_document.setdefault(document_id, []).extend(
            templates_by_relative.get(relative, ())
        )
    routes = tuple(
        RenderRoute(name=document_id, document_id=document_id)
        for document_id in sorted(source_documents)
    )
    return (
        routes,
        source_documents,
        {
            route.name: tuple(selected_by_document.get(route.name, ()))
            for route in routes
        },
    )


def _render_inventory_discovered_inputs(
    *,
    relative_specs: Mapping[str, Any],
    discovered_by_relative: Mapping[str, tuple[TemplateSpec, ...]],
    templates_by_relative: Mapping[str, tuple[TemplateSpec, ...]],
    relative_paths: tuple[str, ...],
) -> tuple[dict[str, tuple[TemplateSpec, ...]], dict[str, dict[str, str]]]:
    """Preserve every discovered layout when canonical routes share a source."""
    grouped: dict[tuple[str, str], list[tuple[str, TemplateSpec, bool]]] = {}
    for relative in relative_paths:
        source = relative_specs.get(relative)
        if source is None:
            continue
        document_id = _canonical_render_document_id(source.id)
        selected_layouts = {
            template.layout_id for template in templates_by_relative.get(relative, ())
        }
        for template in discovered_by_relative.get(relative, ()):
            grouped.setdefault((document_id, template.source_pointer), []).append(
                (relative, template, template.layout_id in selected_layouts)
            )

    discovered: dict[str, list[TemplateSpec]] = {}
    decisions: dict[str, dict[str, str]] = {}
    for (document_id, _), entries in grouped.items():
        selected = [entry for entry in entries if entry[2]]
        # A primary identity is global to the canonical document.  Keep the
        # selected representative when present; otherwise retain one audited
        # representative and make the loss explicit.
        representative = selected[0] if selected else entries[0]
        relative, template, is_selected = representative
        discovered.setdefault(document_id, []).append(template)
        if is_selected:
            continue
        if len(entries) > 1:
            reason = "duplicate-route-loser"
        elif "/FightScenes/" in relative:
            reason = "not-exact-tag-template"
        else:
            reason = "legacy-unowned"
        decisions.setdefault(document_id, {})[template.layout_id] = reason
    return (
        {document_id: tuple(specs) for document_id, specs in discovered.items()},
        decisions,
    )


def _body_current_root_proofs(
    graph: object,
    materialized: object,
    rows: Sequence[TranslationRow],
    *,
    source_documents: Mapping[str, object],
    source_pointer_by_identity: Mapping[tuple[str, str, str], str] | None,
) -> dict[tuple[str, str], dict[str, object]]:
    """Build exact compatibility proofs for current materialized roots.

    The source graph and the materializer establish which root was emitted;
    the resolved row-to-pointer map establishes which existing rows are its
    members.  Do not recover member keys from a body key or from source text:
    an incomplete pointer map simply leaves that collision without a proof,
    and reconciliation keeps its fail-closed behavior.
    """

    if source_pointer_by_identity is None:
        return {}
    from .body_candidate_registry_bridge import canonical_identity_key

    graph_records = tuple(getattr(graph, "records", ()))
    graph_identities = {
        canonical_identity_key(record.candidate.identity)
        for record in graph_records
        if getattr(record, "candidate", None) is not None
    }
    rows_by_pointer: dict[tuple[str, str], list[TranslationRow]] = {}
    for row in rows:
        pointer = source_pointer_by_identity.get(row.exact_identity)
        if not isinstance(pointer, str) or not pointer.startswith("/"):
            continue
        rows_by_pointer.setdefault((row.relative_path, pointer), []).append(row)

    proofs: dict[tuple[str, str], dict[str, object]] = {}
    for emission in tuple(getattr(materialized, "emissions", ())):
        root = getattr(emission, "row", None)
        identity = getattr(emission, "identity", None)
        if not isinstance(root, TranslationRow) or not isinstance(identity, Mapping):
            continue
        if not root.key.endswith(".__body_template__"):
            continue
        try:
            raw_window = identity.get("window")
            canonical = canonical_identity_key(
                (
                    identity.get("document_id", identity.get("document")),
                    identity.get("source_pointer"),
                    tuple(raw_window),
                    identity.get("execution_path", "root"),
                )
            )
        except (TypeError, ValueError):
            continue
        if canonical not in graph_identities:
            continue
        owner = canonical[0]
        document = source_documents.get(owner)
        if document is None:
            document = source_documents.get(f"{owner}-reference")
        if document is None:
            continue
        try:
            member_pointers = source_member_pointers(
                document, canonical[1], canonical[2]
            )
        except ImportValidationError:
            continue
        members: list[dict[str, str]] = []
        complete = True
        for pointer, original in member_pointers.items():
            matches = rows_by_pointer.get((root.relative_path, pointer), ())
            if len(matches) != 1 or matches[0].original != original:
                complete = False
                break
            member = matches[0]
            members.append(
                {
                    "translation_file": member.relative_path,
                    "key": member.key,
                    "original": member.original,
                    "source_pointer": pointer,
                }
            )
        if not complete:
            continue
        proof_key = (root.relative_path, root.key)
        if proof_key in proofs:
            raise ImportValidationError(
                "body review current root has duplicate materialized proof: "
                f"{root.relative_path}::{root.key}"
            )
        proofs[proof_key] = {
            "root": {
                "translation_file": root.relative_path,
                "key": root.key,
                "original": root.original,
            },
            "members": members,
        }
    return proofs


def _bridge_materialized_body_records(
    records: Sequence[object],
    bridge: object,
) -> tuple[object, ...]:
    """Keep only source occurrences with independent route/reuse proof."""

    routes = getattr(bridge, "route_by_identity", None)
    reuse = getattr(bridge, "reuse_by_identity", None)
    if not isinstance(routes, Mapping) or not isinstance(reuse, Mapping):
        raise ImportValidationError("body candidate bridge evidence is malformed")
    result: list[object] = []
    for record in records:
        candidate = getattr(record, "candidate", None)
        identity = getattr(candidate, "identity", None)
        try:
            route = routes.get(identity)
            decision = reuse.get(identity)
        except (TypeError, ValueError):
            continue
        if (
            getattr(route, "status", None) == "mapped"
            and getattr(decision, "decision", None) in {"append", "reuse"}
        ):
            result.append(record)
    return tuple(result)


def _body_transparent_review_control(value: object, document: object, pointer: str) -> bool:
    """Reprove zero-visible direct controls for source review, never runtime."""
    if not isinstance(value, Mapping) or not isinstance(document, Mapping):
        return False
    if not any(key in value for key in ("doFuncs", "condition", "action")):
        return False
    from .source_review_control import classify_source_review_control
    blocks = document.get("buildingBlocks", {})
    proof = classify_source_review_control(value, blocks if isinstance(blocks, Mapping) else {},
                                          source_pointer=pointer)
    return proof["transparent"]


def _refresh_stale_body_slot_contexts(
    rows: Sequence[TranslationRow],
    story_documents: Mapping[str, object],
) -> tuple[TranslationRow, ...]:
    """Replace legacy translated Slots only when the current AST proves them."""

    def source_text(value: object) -> str | None:
        if isinstance(value, str):
            return value
        if _body_transparent_review_control(value, document, ""):
            return ""
        if isinstance(value, list):
            parts = [source_text(item) for item in value]
            return "".join(parts) if all(item is not None for item in parts) else None
        if not isinstance(value, Mapping):
            return None
        if set(value).issubset({"buildingBlock", "params"}) and isinstance(value.get("buildingBlock"), str):
            return "{BuildingBlock:" + value["buildingBlock"] + "}"
        if set(value).issubset({"condition", "then", "otherwise"}) and "condition" in value and "then" in value:
            then = source_text(value["then"])
            otherwise = source_text(value.get("otherwise", ""))
            return None if then is None or otherwise is None else "{" + then + "|" + otherwise + "}"
        if len(value) == 1:
            kind = next(iter(value))
            choices = value[kind]
            if kind in {"tag", "cycle", "random", "sequence"} and isinstance(choices, list):
                parts = [source_text(item) for item in choices]
                if any(item is None for item in parts):
                    return None
                delimiter = "[" if kind == "tag" else "{"
                closer = "]" if kind == "tag" else "}"
                return delimiter + "|".join(item or "∅" for item in parts) + closer
        return None

    def unproven_slot_context(context: str) -> str:
        """Remove legacy translated Slot payloads when source proof is absent."""

        lines: list[str] = []
        in_slots = False
        for line in context.splitlines():
            if line.strip() == "Slots:":
                in_slots = True
                lines.append(line)
                continue
            if not in_slots or not re.search(r"[\u3400-\u9fff]", line):
                lines.append(line)
                continue
            match = re.match(r"^(\s*⟦[^⟦⟧]+⟧\s*=).*?$", line)
            if match is not None:
                lines.append(match.group(1) + " source slot unavailable; see matching leaf entry")
            # Wrapped translated payloads have no independent structural fact.
            # Dropping them is safer than presenting Chinese as source context.
        return "\n".join(lines)

    refreshed: list[TranslationRow] = []
    for row in rows:
        context = row.context or ""
        # Chinese translator notes do not make the producer's current source
        # display stale. Only translated machine slot values trigger refresh.
        if "Slots:" not in context or (
            "Source owner:" in context and not any(
                re.match(r"^\s*⟦[^⟦⟧]+⟧\s*=", line)
                and re.search(r"[\u3400-\u9fff]", line)
                for line in context.splitlines()
            )
        ):
            refreshed.append(row)
            continue
        identity = _body_root_source_window(row)
        if identity is None:
            refreshed.append(replace(row, context=unproven_slot_context(context)))
            continue
        owner, pointer, window, execution = identity
        document = story_documents.get(owner)
        try:
            source = resolve_pointer(document, pointer)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            refreshed.append(replace(row, context=unproven_slot_context(context)))
            continue
        if not isinstance(source, list) or window[1] > len(source):
            refreshed.append(replace(row, context=unproven_slot_context(context)))
            continue
        tokens = tuple(match.group(0) for match in _BODY_TOKEN.finditer(row.original))
        dynamic = [
            (index, item)
            for index, item in enumerate(source[window[0] : window[1]])
            if isinstance(item, Mapping)
            and not _body_transparent_review_control(item, document, f"{pointer}/{window[0] + index}")
            and (
                set(item).issubset({"buildingBlock", "params"})
                or (set(item).issubset({"condition", "then", "otherwise"}) and "condition" in item and "then" in item)
                or (len(item) == 1 and next(iter(item)) in {"tag", "cycle", "random", "sequence"})
            )
        ]
        if len(tokens) != len(dynamic) or len(set(tokens)) != len(tokens):
            refreshed.append(replace(row, context=unproven_slot_context(context)))
            continue
        slot_text = [source_text(item) for _index, item in dynamic]
        expression = source_text(source[window[0] : window[1]])
        if expression is None or any(item is None for item in slot_text):
            refreshed.append(replace(row, context=unproven_slot_context(context)))
            continue
        parts: list[str] = []
        token_index = 0
        for item in source[window[0] : window[1]]:
            if isinstance(item, str):
                parts.append(item)
            elif _body_transparent_review_control(item, document, ""):
                continue
            elif token_index < len(tokens):
                parts.append(tokens[token_index])
                token_index += 1
            else:
                parts = []
                break
        if "".join(parts) != row.original:
            refreshed.append(replace(row, context=unproven_slot_context(context)))
            continue
        lines = [
            f"Source owner: {owner}",
            f"Source pointer: {pointer}",
            f"Source window: [{window[0]}, {window[1]}]",
            f"Source execution path: {execution}",
            f"Source expression: {expression}",
            "Slots:",
        ]
        for token, value in zip(tokens, slot_text):
            lines.append(f"{token} = {value}")
        sources = [
            {"token": token, "source_pointer": f"{pointer}/{window[0] + index}"}
            for token, (index, _item) in zip(tokens, dynamic)
        ]
        lines.append("Template slot sources: " + json.dumps(sources, ensure_ascii=False))
        refreshed.append(replace(
            row,
            context=_current_template_context_with_notes("\n".join(lines), context),
        ))
    return tuple(refreshed)


def _preserve_replaced_review_translations(
    legacy: Sequence[TranslationRow],
    current: Sequence[TranslationRow],
    documents: Mapping[str, object],
    *,
    existing_exact_identities: set[tuple[str, str, str]] | None = None,
    source_author_rows_by_pointer: Mapping[tuple[str, str], Sequence[TranslationRow]] | None = None,
    author_frames_out: dict[tuple[str, str, str], tuple[TranslationRow, ...]] | None = None,
) -> tuple[list[TranslationRow], set[tuple[str, str, str]]]:
    """Migrate contained historical windows by their exact AST slot positions.

    Approval follows the complete current author frame, not whether migration
    happened to change its bytes. Existing exact rows retain their own stage;
    partial donors and opaque/unbound outside slots cannot approve a parent.
    The lineage never changes a runtime/publication flag.
    """
    rows = list(current)
    by_source: dict[tuple[str, str, str, str], list[tuple[int, tuple[int, int]]]] = {}
    by_unqualified_source: dict[tuple[str, str, str, tuple[int, int]], list[tuple[int, str]]] = {}
    for index, row in enumerate(rows):
        identity = _body_root_source_window(row)
        if identity is not None:
            owner, pointer, window, execution = identity
            by_source.setdefault((row.relative_path, owner, pointer, execution), []).append((index, window))
            by_unqualified_source.setdefault(
                (row.relative_path, owner, pointer, window), []
            ).append((index, execution))

    canonical_execution_cache: dict[tuple[str, str], str | None] = {}

    def current_execution(owner: str, pointer: str) -> str | None:
        cache_key = (owner, pointer)
        if cache_key in canonical_execution_cache:
            return canonical_execution_cache[cache_key]
        try:
            from .static_body_coverage import _execution_path
            execution = _execution_path(documents[owner], pointer)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            execution = None
        canonical_execution_cache[cache_key] = execution
        return execution

    def declared_slot_sources(row: TranslationRow) -> tuple[tuple[str, str], ...] | None:
        """Read the ordered slot-to-AST-pointer proof, fail closed if malformed."""

        if not isinstance(row.context, str):
            return None
        found = False
        result: list[tuple[str, str]] = []
        for line in row.context.splitlines():
            if not line.startswith("Template slot sources: "):
                continue
            if found:
                return None
            found = True
            try:
                payload = json.loads(line.split(": ", 1)[1])
            except (TypeError, ValueError, json.JSONDecodeError):
                return None
            if not isinstance(payload, list):
                return None
            for item in payload:
                if (
                    not isinstance(item, Mapping)
                    or not isinstance(item.get("token"), str)
                    or not isinstance(item.get("source_pointer"), str)
                ):
                    return None
                token = item["token"]
                pointer_value = _body_canonical_pointer(item["source_pointer"])
                if (
                    pointer_value is None
                    or token in {value[0] for value in result}
                    or pointer_value in {value[1] for value in result}
                ):
                    return None
                result.append((token, pointer_value))
        return tuple(result) if found else None

    def declared_fingerprint(row: TranslationRow) -> tuple[bool, str | None]:
        if not isinstance(row.context, str):
            return False, None
        found = False
        value: str | None = None
        for line in row.context.splitlines():
            if not line.casefold().startswith("source fingerprint:"):
                continue
            if found:
                return True, None
            found = True
            value = line.split(":", 1)[1].strip()
            if not value:
                return True, None
        return found, value

    def original_silent_statement_pointers(row: TranslationRow) -> frozenset[str]:
        """Use only a fresh full native effect frame, never a pure whitelist."""
        identity = _body_root_source_window(row)
        declared = declared_slot_sources(row)
        if identity is None or declared is None or identity[0] not in documents:
            return frozenset()
        from .body_source_guards import _source_review_effect_slot_proof
        for _, absolute in declared:
            if not absolute.endswith("/doFuncs/0"):
                continue
            proof = _source_review_effect_slot_proof(
                documents[identity[0]], absolute, frame_pointer=identity[1], frame_window=identity[2],
            )
            if proof is not None:
                return frozenset(proof["silent_statement_pointers"])
        return frozenset()

    def alias_ast_proof(
        old: TranslationRow,
        root: TranslationRow,
        source: list[object],
        pointer: str,
        window: tuple[int, int],
        old_tokens: tuple[str, ...],
        tokens: tuple[str, ...],
    ) -> bool:
        """Require both rows' explicit slot proof to bind the same current AST."""

        old_slots = declared_slot_sources(old)
        root_slots = declared_slot_sources(root)
        if old_slots is None or root_slots is None:
            return False
        old_identity = _body_root_source_window(old)
        if old_identity is None:
            return False
        document = documents[old_identity[0]]
        silent_statements = original_silent_statement_pointers(root)
        dynamic = tuple(
            index for index in range(window[0], window[1])
            if not isinstance(source[index], str)
            and f"{pointer}/{index}" not in silent_statements
            and not _body_transparent_review_control(source[index], document, f"{pointer}/{index}")
        )
        if any(not _body_dynamic_ast_is_well_formed(source[index]) for index in dynamic):
            return False
        expected_old = tuple(
            (token, f"{pointer.rstrip('/')}/{index}")
            for token, index in zip(old_tokens, dynamic)
        )
        expected_root = tuple(
            (token, f"{pointer.rstrip('/')}/{index}")
            for token, index in zip(tokens, dynamic)
        )
        if old_slots != expected_old or root_slots != expected_root:
            return False
        try:
            from packages.packager.structured_templates import canonical_structure_fingerprint
            source_fingerprint = canonical_structure_fingerprint(
                list(source[window[0] : window[1]])
            )
        except (ImportError, TypeError, ValueError):
            return False
        for row in (old, root):
            present, fingerprint = declared_fingerprint(row)
            if present and fingerprint != source_fingerprint:
                return False
        old_present, old_fingerprint = declared_fingerprint(old)
        root_present, root_fingerprint = declared_fingerprint(root)
        return not (
            old_present and root_present and old_fingerprint != root_fingerprint
        )

    def declared_window_proof(
        row: TranslationRow, source: list[object], pointer: str,
        window: tuple[int, int], indexed_tokens: Mapping[int, str],
    ) -> bool:
        """Reject contradictory explicit metadata on its own historical span.

        Legacy rows without these declarations still use the exact AST fixed
        skeleton/token proof. A narrower row's fingerprint is never compared
        to the containing parent's different source window.
        """
        if any(line.startswith("Template slot sources: ") for line in (row.context or "").splitlines()):
            declared = declared_slot_sources(row)
            expected = []
            identity = _body_root_source_window(row)
            if identity is None or declared is None or len(declared) != len(indexed_tokens):
                return False
            from .body_source_guards import _source_review_effect_slot_proof
            for (index, token), (declared_token, actual_pointer) in zip(indexed_tokens.items(), declared):
                direct_pointer = f"{pointer}/{index}"
                if actual_pointer != direct_pointer:
                    proof = _source_review_effect_slot_proof(
                        documents[identity[0]], actual_pointer, frame_pointer=pointer, frame_window=window,
                    )
                    if proof is None or proof["wrapper_pointer"] != direct_pointer:
                        return False
                expected.append((token, actual_pointer))
            if declared != tuple(expected):
                return False
        present, fingerprint = declared_fingerprint(row)
        if present:
            from packages.packager.structured_templates import canonical_structure_fingerprint
            if fingerprint != canonical_structure_fingerprint(list(source[window[0]:window[1]])):
                return False
        return True

    def targets_for(old: TranslationRow) -> list[tuple[int, tuple[int, int], bool]]:
        identity = _body_root_source_window(old)
        if identity is None:
            return []
        owner, pointer, window, execution = identity
        exact = [
            (i, span, False)
            for i, span in by_source.get((old.relative_path, owner, pointer, execution), ())
            if span != window and span[0] <= window[0] < window[1] <= span[1]
        ]
        if exact:
            return exact
        # A historical body writer sometimes omitted the branch suffix from
        # the execution component (``root`` instead of ``root/then``).  Only
        # a new automatic seed may use this compatibility seam.  The current
        # source pointer must derive the target execution path, and the target
        # must be the same exact AST window/original with the same slots.
        if existing_exact_identities is not None:
            canonical = current_execution(owner, pointer)
            if canonical is not None and canonical != execution and execution == "root":
                aliases = [
                    (i, window, True)
                    for i, target_execution in by_unqualified_source.get(
                        (old.relative_path, owner, pointer, window), ()
                    )
                    if target_execution == canonical
                    and rows[i].exact_identity not in existing_exact_identities
                    and rows[i].original == old.original
                ]
                if len(aliases) == 1:
                    return aliases
        return []

    alias_donors: Counter[int] = Counter()
    for old in legacy:
        targets = targets_for(old)
        if len(targets) == 1 and targets[0][2]:
            alias_donors[targets[0][0]] += 1
    accepted_author_frames: dict[int, list[tuple[TranslationRow, tuple[int, int], str]]] = {}
    retired: set[tuple[str, str, str]] = set()
    for old in legacy:
        identity = _body_root_source_window(old)
        if identity is None:
            continue
        owner, pointer, window, _execution = identity
        targets = targets_for(old)
        if len(targets) != 1:
            continue
        index, span, execution_alias = targets[0]
        if execution_alias and alias_donors[index] != 1:
            continue
        root = rows[index]
        try:
            source = resolve_pointer(documents[owner], pointer)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            continue
        tokens = _body_parse_tokens(root.original)
        old_tokens = _body_parse_tokens(old.original)
        if not tokens or not old_tokens or not isinstance(source, list) or not 0 <= span[0] < span[1] <= len(source):
            continue
        silent_statements = original_silent_statement_pointers(root)
        dynamic = [i for i in range(*span) if not isinstance(source[i], str)
                   and f"{pointer}/{i}" not in silent_statements
                   and not _body_transparent_review_control(source[i], documents[owner], f"{pointer}/{i}")]
        old_dynamic = [i for i in dynamic if window[0] <= i < window[1]]
        if len(dynamic) != len(tokens) or len(old_dynamic) != len(old_tokens):
            continue
        slots, old_slots = dict(zip(dynamic, tokens)), dict(zip(old_dynamic, old_tokens))
        if not (declared_window_proof(old, source, pointer, window, old_slots)
                and declared_window_proof(root, source, pointer, span, slots)):
            continue
        if execution_alias and not alias_ast_proof(
            old, root, source, pointer, window, old_tokens, tokens
        ):
            continue
        pieces = [source[i] if isinstance(source[i], str) else slots.get(i, "") for i in range(*span)]
        old_pieces = [source[i] if isinstance(source[i], str) else old_slots.get(i, "") for i in range(*window)]
        if "".join(pieces) != root.original or "".join(old_pieces) != old.original:
            continue
        token_map = {token: slots[i] for i, token in old_slots.items()}
        segment = "".join(pieces[window[0] - span[0]:window[1] - span[0]])
        if old.translation in ("", old.original) and not execution_alias:
            if old.translation == "" and old.stage > 0:
                continue
        else:
            if (
                Counter(_TEMPLATE_TOKEN.findall(old.translation)) != Counter(old_tokens)
                or not _template_markers_are_well_formed(old.translation)
            ):
                continue
            translated = _TEMPLATE_TOKEN.sub(lambda m: token_map[m.group(0)], old.translation)
            target = root.translation or root.original
            generated_parent = (existing_exact_identities is not None and root.exact_identity not in existing_exact_identities
                                and not execution_alias and current_execution(owner, pointer) == _execution)
            previous = accepted_author_frames.get(index, ())
            if any(start < window[1] and window[0] < end for _, (start, end), _ in previous):
                continue
            if generated_parent:
                seeded = pieces.copy()
                for offset, literal in enumerate(pieces):
                    absolute = span[0] + offset
                    hits = (source_author_rows_by_pointer or {}).get((root.relative_path, f"{pointer}/{absolute}"), ())
                    if isinstance(source[absolute], str) and len(hits) == 1 and hits[0].original == literal:
                        value = _body_fixed_carrier_text(hits[0], literal)
                        if (value is not None and not _TEMPLATE_TOKEN.search(value)
                                and _BODY_FORMAT_MARKER.findall(value) == _BODY_FORMAT_MARKER.findall(literal)):
                            seeded[offset] = value
                for _, (start, end), text in previous:
                    seeded[start - span[0]:end - span[0]] = [text] + [""] * (end - start - 1)
            if generated_parent and target in (root.original, "".join(seeded)):
                target = "".join((*seeded[:window[0] - span[0]], translated, *seeded[window[1] - span[0]:]))
            elif target.count(segment) == 1 and not (
                existing_exact_identities is not None and old.exact_identity not in existing_exact_identities
                and root.exact_identity in existing_exact_identities and (root.stage > 0 or root.translation not in ("", root.original))
            ):
                target = target.replace(segment, translated, 1)
            elif target.count(translated) != 1:
                # Conflicting independent translations need review; never
                # discard one merely because their source windows overlap.
                continue
            if (
                Counter(_TEMPLATE_TOKEN.findall(target)) != Counter(tokens)
                or not _template_markers_are_well_formed(target)
            ):
                continue
            stage = old.stage if execution_alias else min(root.stage, old.stage)
            context = _current_template_context_with_notes(root.context, old.context)
            if existing_exact_identities is not None and root.exact_identity in existing_exact_identities:
                stage = root.stage
            elif existing_exact_identities is not None and not execution_alias:
                # A generated parent's stage is not independent approval for
                # its newly combined authored payload. Recompute below after
                # every donor and uncovered source occurrence is known.
                stage = 0
            rows[index] = replace(root, translation=target, stage=stage, context=context)
            if not execution_alias:
                accepted_author_frames.setdefault(index, []).append((old, window, translated))
        retired.add(old.exact_identity)

    for index, frames in accepted_author_frames.items():
        root = rows[index]
        if author_frames_out is not None:
            author_frames_out[root.exact_identity] = tuple(frame for frame, _, _ in frames)
        if existing_exact_identities is None or root.exact_identity in existing_exact_identities:
            continue
        identity = _body_root_source_window(root)
        if identity is None:
            continue
        owner, pointer, span, execution = identity
        if current_execution(owner, pointer) != execution:
            # Matching claims on both rows do not prove a current branch.
            continue
        document = documents[owner]
        source = resolve_pointer(document, pointer)
        tokens = _body_parse_tokens(root.original)
        silent_statements = original_silent_statement_pointers(root)
        dynamic = [i for i in range(*span) if not isinstance(source[i], str)
                   and f"{pointer}/{i}" not in silent_statements
                   and not _body_transparent_review_control(source[i], document, f"{pointer}/{i}")]
        slots = dict(zip(dynamic, tokens))
        covered: set[int] = set()
        overlays: dict[int, tuple[int, str]] = {}
        stages: list[int] = []
        complete = True
        for old, window, translated in frames:
            indexes = set(range(*window))
            if (covered.intersection(indexes) or type(old.stage) is not int or old.stage <= 0
                    or old.translation in ("", old.original)):
                complete = False
                break
            covered.update(indexes)
            overlays[window[0]] = (window[1], translated)
            stages.append(old.stage)

        def author_leaf(value: str, absolute: str) -> str | None:
            nonlocal complete
            # Layout is source-owned. A positive stage without exact occurrence
            # binding is not author evidence, including an approved-looking
            # unchanged English value. Empty translations require the same
            # unique source-sentinel contract as every other authored leaf.
            if not value.strip() or _is_pure_body_format_literal(value):
                return value
            hits = (source_author_rows_by_pointer or {}).get((root.relative_path, absolute), ())
            if len(hits) != 1:
                complete = False
                return None
            leaf = hits[0]
            if (leaf.relative_path != root.relative_path or leaf.original != value
                    or type(leaf.stage) is not int or leaf.stage <= 0
                    or leaf.translation == value or _TEMPLATE_TOKEN.search(leaf.translation)
                    or not _template_markers_are_well_formed(leaf.translation)):
                complete = False
                return None
            stages.append(leaf.stage)
            return leaf.translation

        def bind_added_body_text(occurrences: Sequence[Mapping[str, object]]) -> None:
            for occurrence in occurrences:
                leaf_pointer = occurrence["source_pointer"]
                author_leaf(resolve_pointer(document, leaf_pointer), leaf_pointer)

        def prove_visible_leaves(value: object, absolute: str, *, added: bool) -> None:
            nonlocal complete
            if isinstance(value, str):
                author_leaf(value, absolute)
            elif isinstance(value, list):
                for child_index, child in enumerate(value):
                    prove_visible_leaves(child, f"{absolute}/{child_index}", added=added)
            elif absolute in silent_statements or _body_transparent_review_control(value, document, absolute):
                return
            elif isinstance(value, Mapping) and set(value) == {"doFuncs"}:
                # An opaque native append is original statement syntax, not
                # newly authored fixed prose or a second callee evaluation.
                # Keep its exact slot/source/native closure as a separate
                # structural obligation; only actual author frames/leaves
                # contribute approval stages above and below it.
                from .body_source_guards import _source_review_effect_slot_proof
                effect_pointer = absolute + "/doFuncs/0"
                declared = declared_slot_sources(root) or ()
                proof = _source_review_effect_slot_proof(
                    document, effect_pointer, frame_pointer=pointer, frame_window=span,
                )
                if proof is None or sum(p == effect_pointer for _, p in declared) != 1:
                    complete = False
                    return
                invocation = proof["invocation"]
                if added:
                    bind_added_body_text(invocation["body_occurrences"])
                return
            elif (isinstance(value, Mapping) and "buildingBlock" in value
                    and set(value).issubset({"buildingBlock", "params"})):
                # A source body call remains an opaque original expression,
                # not a fabricated doFuncs statement or authored callee prose.
                # Its current native closure proves the original parameters
                # and body/non-body role without evaluating or inlining them.
                # Require this exact occurrence to lie in one current slot;
                # a matching target name or English display is not identity.
                from .source_review_control import _inspect_source_review_effect_capture
                declared = declared_slot_sources(root) or ()
                containing = [(token, slot_pointer) for token, slot_pointer in declared
                              if absolute == slot_pointer
                              or absolute.startswith(slot_pointer.rstrip("/") + "/")]
                proof = _inspect_source_review_effect_capture(
                    value, document.get("buildingBlocks", {}), source_pointer=absolute,
                )
                if len(containing) != 1 or proof is None:
                    complete = False
                    return
                if added:
                    bind_added_body_text(proof["body_occurrences"])
                return
            elif (isinstance(value, Mapping) and "condition" in value and "then" in value
                    and set(value).issubset({"condition", "then", "otherwise"})):
                for arm in ("then", "otherwise"):
                    if arm in value:
                        prove_visible_leaves(value[arm], f"{absolute}/{arm}", added=added)
            elif (isinstance(value, Mapping) and len(value) == 1
                    and next(iter(value)) in {"tag", "cycle", "random", "sequence"}
                    and isinstance(next(iter(value.values())), list)):
                kind = next(iter(value))
                prove_visible_leaves(value[kind], f"{absolute}/{kind}", added=added)
            else:
                # An uncovered BB or opaque control needs independent current
                # author/source closure; a well-shaped AST alone is not review.
                complete = False

        expected: list[str] = []
        source_index = span[0]
        while complete and source_index < span[1]:
            if source_index in overlays:
                end, translated = overlays[source_index]
                # The authored frame proves fixed wording, not the values of
                # its retained slots. Every visible branch leaf still needs
                # its own exact source-bound author evidence before the
                # enlarged complete frame can inherit any positive stage.
                for covered_index in range(source_index, end):
                    covered_value = source[covered_index]
                    if not isinstance(covered_value, str):
                        prove_visible_leaves(covered_value, f"{pointer}/{covered_index}", added=False)
                expected.append(translated)
                source_index = end
                continue
            value = source[source_index]
            absolute = f"{pointer}/{source_index}"
            if isinstance(value, str):
                translated_leaf = author_leaf(value, absolute)
                if translated_leaf is not None:
                    expected.append(translated_leaf)
            elif absolute not in silent_statements and not _body_transparent_review_control(value, document, absolute):
                prove_visible_leaves(value, absolute, added=True)
                expected.append(slots[source_index])
            source_index += 1
        if not complete or not stages or "".join(expected) != root.translation:
            continue
        rows[index] = replace(root, stage=min(stages))
    return rows, retired


_absorb_body_subwindows = _preserve_replaced_review_translations


def _is_invalid_untranslated_body_seed(
    row: TranslationRow,
    documents: Mapping[str, object],
    literals: Mapping[tuple[str, str], str],
) -> bool:
    """Discard only source seeds that invented slots for fixed AST prose.

    Every direct fixed occurrence must still have its ordinary source row.
    Authored translations and valid source skeletons are never discarded.
    """
    if not row.key.endswith(".__body_template__") or row.stage != 0 or row.translation not in ("", row.original):
        return False
    identity = _body_root_source_window(row)
    if identity is None or identity[0] not in documents:
        return False
    owner, pointer, window, _execution = identity
    try:
        source = resolve_pointer(documents[owner], pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
        return False
    tokens = _body_parse_tokens(row.original)
    if tokens is None or not isinstance(source, list) or not 0 <= window[0] < window[1] <= len(source):
        return False
    fixed = [(f"{pointer}/{i}", source[i]) for i in range(*window) if isinstance(source[i], str) and source[i] and not _is_branch_flush_literal(source[i])]
    if not fixed or any(literals.get((row.relative_path, p)) != value for p, value in fixed):
        return False
    fragment = source[window[0]:window[1]]
    if sum(not isinstance(value, str) and not _body_transparent_review_control(value, documents[owner], f"{pointer}/{index}")
           for index, value in enumerate(fragment, window[0])) != len(tokens):
        return True
    slots = iter(tokens)
    return "".join(value if isinstance(value, str) else "" if _body_transparent_review_control(
        value, documents[owner], f"{pointer}/{index}") else next(slots)
        for index, value in enumerate(fragment, window[0])) != row.original


def _retire_empty_source_alias_seeds(
    seeds: Sequence[TranslationRow], authors: Sequence[TranslationRow],
    current: Sequence[TranslationRow], aliases: Mapping[bytes, tuple[tuple[str, str, str], Mapping[str, object]]],
    documents: Mapping[str, object], physical_sequence: set[tuple[str, str, str]],
) -> set[tuple[str, str, str]]:
    """Retire source-absorbed empty seed views, never author or child evaluations."""
    from packages.packager.structured_templates import canonical_structure_fingerprint

    def digest(value: object) -> str:
        return hashlib.sha256(json.dumps(value, ensure_ascii=False, sort_keys=True,
            separators=(",", ":"), allow_nan=False).encode("utf-8")).hexdigest()

    def slots(row: TranslationRow) -> dict[str, str]:
        headers = [line.split(": ", 1)[1] for line in (row.context or "").splitlines()
                   if line.startswith("Template slot sources: ")]
        values = json.loads(headers[0]) if len(headers) == 1 else []
        result = {item["source_pointer"]: item["token"] for item in values}
        if len(result) != len(values):
            raise ValueError("duplicate alias slot source")
        return result

    author_exact = {row.exact_identity for row in authors}
    author_source = {_body_root_source_window(row) for row in authors}
    by_exact = {row.exact_identity: row for row in current}
    parent_counts = Counter(row.exact_identity for row in current)
    retired: set[tuple[str, str, str]] = set()
    source_tree_sha256: str | None = None
    for seed in seeds:
        identity = _body_root_source_window(seed)
        if (identity is None or seed.translation != "" or type(seed.stage) is not int or seed.stage != 0
                or seed.exact_identity in author_exact or identity in author_source):
            continue
        owner, pointer, span, execution = identity
        source_record = {"document_id": owner, "source_pointer": pointer,
                         "window": list(span), "execution_path": execution}
        binding = aliases.get(_branch_projection_source_key(source_record))
        if binding is None or binding[0] not in physical_sequence or parent_counts[binding[0]] != 1:
            continue
        parent, proof = by_exact[binding[0]], binding[1]
        try:
            target = _body_root_source_window(parent)
            if (target is None or parent.relative_path != seed.relative_path
                    or target[:2] != identity[:2] or target[3] != execution or target[2] == span
                    or not target[2][0] <= span[0] < span[1] <= target[2][1]
                    or proof.get("proof") != "current-ast-exact-containing-source-review-window"
                    or proof.get("runtime_publication_claim") is not False
                    or proof.get("source_identity") != source_record or proof.get("source_original") != seed.original
                    or _branch_projection_source_key(proof["target_identity"]) != _branch_projection_source_key(
                        {"document_id": target[0], "source_pointer": target[1], "window": list(target[2]), "execution_path": target[3]})):
                continue
            source = resolve_pointer(documents[owner], pointer)
            fragment, whole = source[slice(*span)], source[slice(*target[2])]
            if source_tree_sha256 is None:
                source_tree_sha256 = digest(documents)
            if (proof.get("source_tree_sha256") != source_tree_sha256
                    or proof.get("window_sha256") != digest(fragment)
                    or proof.get("source_fingerprint") != canonical_structure_fingerprint(fragment)
                    or proof.get("target_window_sha256") != digest(whole)
                    or proof.get("target_source_fingerprint") != canonical_structure_fingerprint(whole)):
                continue
            before, after = slots(seed), slots(parent)
            expected = [{"source_pointer": p, "before": token, "after": after[p]} for p, token in before.items()]
            if not expected or proof.get("token_map_by_ast_pointer") != expected:
                continue
            unchanged, exact = _preserve_replaced_review_translations((seed,), (parent,), documents)
            if unchanged == [parent]:
                retired.update(exact)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            continue
    return retired


@dataclass(frozen=True)
class BodyReviewDiscovery:
    documents: Mapping[str, object]
    source_tree_sha256: str
    branch_audit: BranchFlushAudit
    static: BodyTemplateDiscovery
    conditional: ConditionalBodyCoverage
    building_blocks: BuildingBlockBodyCoverage

    def candidate_graph(
        self,
        translation_paths: Sequence[str],
        excluded_scopes: Sequence[tuple[str, str, tuple[int, int], str]] = (),
    ) -> BodyCandidateGraph:
        return build_body_candidate_graph(
            self.static,
            self.conditional,
            self.building_blocks,
            {},
            source_tree_sha256=self.source_tree_sha256,
            source_documents=self.documents,
            translation_paths=translation_paths,
            excluded_identities=frozenset(BodyWindowIdentity(*scope) for scope in excluded_scopes),
        )


def discover_body_review(
    story_documents: Mapping[str, object],
    frozen_inventory: Mapping[str, object] | None,
    branch_audit: BranchFlushAudit,
    source_review_records: Sequence[Mapping[str, object]] | None = None,
) -> BodyReviewDiscovery:
    from .body_render_inventory import _assemble_body_render_inventory, build_building_block_source_review_records
    from .building_block_body_coverage import build_building_block_body_coverage
    from .conditional_body_coverage import discover_conditional_body_coverage
    from .static_body_coverage import discover_body_boundary_templates

    raw_records = []
    if frozen_inventory is not None:
        try:
            assembled, _ = _assemble_body_render_inventory(story_documents, frozen_inventory, branch_audit)
        except ImportValidationError as exc:
            if "branch-flush validated audit does not exactly match frozen identities" not in str(exc):
                raise
            assembled, _ = _assemble_body_render_inventory(story_documents, frozen_inventory, BranchFlushAudit((), ()))
        raw_records = assembled["records"]
    if source_review_records is None:
        source_review_records = tuple(
            record for owner, document in story_documents.items()
            if owner in {"s1", "s2"} and isinstance(document, Mapping)
            and isinstance(document.get("stitches"), Mapping)
            for record in build_building_block_source_review_records(owner, document)
        )
    marker = _canonical_sha256(story_documents)
    aliases = {"s1-reference": "s1", "s2-reference": "s2"}
    return BodyReviewDiscovery(
        story_documents,
        marker,
        branch_audit,
        discover_body_boundary_templates(raw_records, story_documents, marker, aliases),
        discover_conditional_body_coverage(raw_records, story_documents, marker, aliases,
                                           source_review_records=source_review_records),
        build_building_block_body_coverage(raw_records, story_documents, marker,
                                           source_review_records=source_review_records),
    )


def _refresh_body_review_roots(
    snapshot: TranslationSnapshot,
    *,
    story_documents: Mapping[str, object] | None,
    frozen_inventory: Mapping[str, object] | None,
    branch_audit: BranchFlushAudit,
    sequence_out: dict[str, tuple[tuple[tuple[str, str, str], ...], tuple[tuple[tuple[str, str, str], ...], ...]]] | None = None,
    source_pointer_by_identity: Mapping[tuple[str, str, str], str] | None = None,
    source_window_aliases_out: dict[bytes, tuple[tuple[str, str, str], Mapping[str, object]]] | None = None,
    source_author_snapshot: TranslationSnapshot | None = None,
    readonly_window_authors: Sequence[TranslationRow] = (),
    prove_editorial_body_source_row: Callable[..., object] | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
    source_review_records: Sequence[Mapping[str, object]] | None = None,
    excluded_body_review_scopes: Sequence[tuple[str, str, tuple[int, int], str]] = (),
    body_discovery: BodyReviewDiscovery | None = None,
    body_candidate_graph: BodyCandidateGraph | None = None,
    author_frames_out: dict[tuple[str, str, str], tuple[TranslationRow, ...]] | None = None,
    row_provenance_out: dict[tuple[str, str, str], RowProvenance] | None = None,
    reconcile_legacy_review_drafts: bool = False,
) -> TranslationSnapshot:
    """Replace stale body roots with the current source-AST projection.

    Body review rows are not runtime rows, but their ``original`` value is
    still a source identity.  Once the caller supplies the joined story and
    the matching body/branch inventory, rediscover current source occurrences
    on authoritative routes.  Missing review roots are added from that source
    proof, not from key/text resemblance to existing rows.  Legacy roots stay
    lossless unless their exact source binding proves a migration.

    Discovery and row rendering use the same lower-level coverage, graph and
    materialization APIs as UTF-8 regeneration.  Reconciliation then migrates
    a translated historical token vector only when current AST binding proves
    a bijection; ambiguous or unbound payloads fail closed.
    """

    from .body_candidate_registry_bridge import build_body_candidate_registry_bridge
    from .body_export_support import (
        _deterministic_key,
        _legacy_seed_index,
        _registry_seed_index,
        bind_body_row_sequence,
        render_body_review_rows,
    )

    if story_documents is not None:
        literal_sources = {
            (row.relative_path, pointer): row.original
            for row in snapshot.rows
            if (pointer := (source_pointer_by_identity or {}).get(row.exact_identity)) is not None
        }
        retained = tuple(row for row in snapshot.rows if not _is_invalid_untranslated_body_seed(row, story_documents, literal_sources))
        if len(retained) != len(snapshot.rows):
            snapshot = TranslationSnapshot(retained, snapshot.relative_paths, _snapshot_digest(retained, snapshot.relative_paths))
    body_rows = tuple(
        row for row in snapshot.rows if row.key.endswith(".__body_template__")
    )
    # Source discovery may have replaced old execution-label carriers before
    # this caller. Explicit author input is separate from that generated seed;
    # neither a derived stage0 root nor its key can erase current author text.
    author_rows = snapshot.rows if source_author_snapshot is None else source_author_snapshot.rows
    author_body_rows = tuple(row for row in author_rows if row.key.endswith(".__body_template__"))
    if source_author_snapshot is not None and len({row.exact_identity for row in author_rows}) != len(author_rows):
        raise ImportValidationError("duplicate explicit source-author occurrence")
    # Before body review rows had a stable ``.__body_template__`` suffix,
    # older exports used an ordinary ``.__template__`` sentinel for the same
    # source window.  Keep those rows in the refresh input so a current
    # source-only candidate can prove and migrate them.  Do not classify every
    # ordinary template as a body row: admission below still requires the
    # candidate's exact source pointer, route namespace, token vector, and
    # fixed skeleton to match.
    legacy_template_rows = tuple(
        row
        for row in snapshot.rows
        if row.key.endswith(".__template__")
        and not _is_branch_flush_template_key(row.key)
    )
    # A pre-body ordinary template is an explicit legacy review artifact, not
    # evidence to manufacture a second synthetic root.  Fresh roots are for
    # source occurrences represented only by their ordinary leaves.
    if len({row.exact_identity for row in snapshot.rows}) != len(snapshot.rows):
        return snapshot
    # An unresolved legacy fixture without source bindings remains lossless.
    # Its presence must not veto unrelated, source-bound windows in a real
    # export merely because any ordinary template is already present.
    if legacy_template_rows and not body_rows and not source_pointer_by_identity:
        return snapshot
    if story_documents is None or (frozen_inventory is None and body_discovery is None):
        return snapshot
    if set(story_documents) != {"s1", "s2"}:
        raise ImportValidationError(
            "body review refresh requires joined s1 and s2 source documents"
        )

    if body_discovery is None:
        body_discovery = discover_body_review(story_documents, frozen_inventory, branch_audit, source_review_records)
    source_tree_sha256 = body_discovery.source_tree_sha256
    graph = body_candidate_graph or body_discovery.candidate_graph(snapshot.relative_paths, excluded_body_review_scopes)
    from .body_export_support import reprove_body_guard_context
    for current_body_row in body_rows:
        reprove_body_guard_context(current_body_row, story_documents, source_tree_sha256)

    selected_records = []
    ordinary_covered_count = 0
    ordinary_by_route: dict[str, dict[tuple[str, int], TemplateSpec]] = {}
    migrated_body_roots: dict[tuple[str, str, str], TranslationRow] = {}
    snapshot_by_key = {row.identity: row for row in snapshot.rows}
    # ``discover_templates`` describes an ordinary layout, but that layout is
    # not itself an emittable owner.  It is only safe to suppress the source
    # review root when a current ordinary row is present, a resolved source
    # row is bound below its pointer, or a matching body row can be
    # migrated into that ordinary identity.  In particular, a newly discovered
    # ordinary layout with no physical owner must remain a body emission.
    resolved_by_relative: dict[str, list[_ResolvedRow]] = {}
    for row in snapshot.rows:
        pointer = (source_pointer_by_identity or {}).get(row.exact_identity)
        if pointer is None:
            continue
        resolved_by_relative.setdefault(row.relative_path, []).append(
            _ResolvedRow(row, "", pointer, "legacy")
        )
    legacy_pointer_prefixes = _build_legacy_pointer_prefix_index(
        resolved_by_relative
    )

    excluded_scopes = {
        (owner, pointer, tuple(window), execution)
        for owner, pointer, window, execution in excluded_body_review_scopes
    }
    records_by_identity = {record.candidate.identity: record for record in graph.records}
    for identity in graph.sequence_view.physical_identities:
        record = records_by_identity[identity]
        candidate = record.candidate
        identity = candidate.identity
        if (identity.document_id, identity.source_pointer, identity.window,
                identity.execution_path) in excluded_scopes:
            continue
        route = _body_review_route_for_candidate(
            candidate, snapshot.relative_paths
        )
        if route is None:
            continue
        if route not in ordinary_by_route:
            ordinary_by_route[route] = {
                (spec.source_pointer, spec.source_child_count): spec
                for spec in discover_templates(
                    route, f"{candidate.owner}-reference", story_documents[candidate.owner]
                )
            }
        ordinary = ordinary_by_route[route].get((
            candidate.identity.source_pointer, candidate.identity.window[1]
        )) if candidate.identity.window[0] == 0 else None
        if ordinary is not None and (
            tuple(slot.absolute_pointer for slot in candidate.slots) != tuple(slot.source_pointer for slot in ordinary.slots)
            or _TEMPLATE_TOKEN.sub("\x00", candidate.original) != _TEMPLATE_TOKEN.sub("\x00", ordinary.canonical_original)
        ):
            ordinary = None
        if ordinary is not None:
            body_key = _deterministic_key(record.source_kind, candidate.identity)
            previous = snapshot_by_key.get((route, body_key))
            existing = snapshot_by_key.get((route, ordinary.key))
            legacy_prefixes = legacy_pointer_prefixes.get(route, frozenset())
            has_resolved_source_owner = _legacy_pointer_prefix_index_has_descendant(
                legacy_prefixes, ordinary.source_pointer
            )
            has_existing_ordinary_owner = (
                existing is not None
                and (
                    existing.original
                    in {ordinary.canonical_original, ordinary.full_source_sentence}
                    or _migrate_contextual_value_tokens(existing, ordinary) is not None
                )
            )
            has_migratable_body_owner = (
                previous is not None and previous.original == candidate.original
            )
            if not (
                has_resolved_source_owner
                or has_existing_ordinary_owner
                or has_migratable_body_owner
            ):
                ordinary = None
        if ordinary is not None:
            ordinary_covered_count += 1
            # A current runtime-safe template and a body review draft must not
            # publish the same AST window twice. Reuse the ordinary identity;
            # migrate only an exact source skeleton, preserving its payload.
            body_key = _deterministic_key(record.source_kind, candidate.identity)
            previous = snapshot_by_key.get((route, body_key))
            existing = snapshot_by_key.get((route, ordinary.key))
            if previous is not None and previous.original == candidate.original:
                token_map = {slot.token: f"⟦{target.name}:{target.number:02d}⟧" for slot, target in zip(candidate.slots, ordinary.slots)}
                migrated_translation = _TEMPLATE_TOKEN.sub(lambda match: token_map.get(match.group(0), match.group(0)), previous.translation)
                if existing is not None and previous.translation not in ("", previous.original):
                    if existing.translation not in ("", existing.original, migrated_translation):
                        raise ImportValidationError(f"conflicting source-window translations: {route}::{body_key}")
                migrated_body_roots[previous.exact_identity] = replace(
                    previous, key=ordinary.key, original=ordinary.canonical_original,
                    translation=existing.translation if existing is not None and existing.translation not in ("", existing.original) else migrated_translation,
                    stage=max(previous.stage, existing.stage) if existing is not None else previous.stage,
                )
            continue
        selected_records.append(
            replace(record, candidate=replace(candidate, relative_path=route))
        )
    if migrated_body_roots:
        migrated_keys = {row.identity for row in migrated_body_roots.values()}
        rows = tuple(
            migrated_body_roots.get(row.exact_identity, row)
            for row in snapshot.rows
            if row.exact_identity in migrated_body_roots or row.identity not in migrated_keys
        )
        snapshot = TranslationSnapshot(rows, snapshot.relative_paths, _snapshot_digest(rows, snapshot.relative_paths))
        body_rows = tuple(row for row in rows if row.key.endswith(".__body_template__"))
    if not selected_records:
        if migrated_body_roots or ordinary_covered_count:
            return snapshot
        if any((identity.document_id, identity.source_pointer, identity.window,
                identity.execution_path) not in excluded_scopes
                for identity in graph.sequence_view.source_identities):
            # A pre-proof ``.__template__`` row is an unresolved legacy
            # input.  Keep it losslessly; do not route it by key/text shape
            # or manufacture a replacement root.  Current body rows still
            # require a closed source route, so their missing binding remains
            # an explicit export error.
            if legacy_template_rows and not body_rows:
                return snapshot
            raise ImportValidationError(
                "body source sequence proof missing: no current route binding"
            )
        return snapshot

    selected_graph = replace(
        graph,
        records=tuple(selected_records),
    )
    rows_by_path: dict[str, list[TranslationRow]] = {}
    composition_rows = {row.exact_identity: row for row in snapshot.rows}
    composition_rows.update((row.exact_identity, row) for row in author_rows)
    for row in composition_rows.values():
        rows_by_path.setdefault(row.relative_path, []).append(row)
    route_registry = {
        "translation_paths": list(snapshot.relative_paths),
        "entries": [],
        "template_owned": [],
    }
    # Route/ordering ownership deliberately remains a separate graph proof.
    # Translation composition may consume an exact fixed source occurrence
    # from the public resolver, but must not register that leaf as a second
    # slot owner. Keep duplicate pointer carriers so the seed's existing
    # uniqueness guard fails closed rather than borrowing by English text.
    source_owners_by_route: dict[str, set[str]] = {}
    for record in selected_records:
        candidate = record.candidate
        source_owners_by_route.setdefault(candidate.relative_path, set()).add(candidate.identity.document_id)
    seed_entries = []
    for row in composition_rows.values():
        pointer = (source_pointer_by_identity or {}).get(row.exact_identity)
        owners = source_owners_by_route.get(row.relative_path, set())
        if not isinstance(pointer, str) or not pointer.startswith("/") or len(owners) != 1:
            continue
        owner = next(iter(owners))
        try:
            value = resolve_pointer(story_documents[owner], pointer)
        except (ImportValidationError, KeyError, IndexError, TypeError, ValueError):
            continue
        if not isinstance(value, str) or value != row.original:
            continue
        seed_entries.append({"translation_file": row.relative_path, "key": row.key,
            "document": owner, "json_pointer": pointer, "original_sentinel": {"value": value}})
    seed_registry = {**route_registry, "entries": seed_entries}
    author_stage_registry_index = _registry_seed_index(seed_registry)
    author_stage_legacy_index = _legacy_seed_index(rows_by_path)
    bridge = build_body_candidate_registry_bridge(
        selected_graph,
        route_registry,
        story_documents,
        snapshot.rows,
        source_tree_sha256=source_tree_sha256,
    )
    selected_records = list(
        _bridge_materialized_body_records(selected_records, bridge)
    )
    if not selected_records:
        return snapshot
    selected_ids = {record.candidate.identity for record in selected_records}
    graph_view = graph.sequence_view
    source_view = replace(
        graph_view,
        source_identities=tuple(identity for identity in graph_view.source_identities if identity in selected_ids),
        edges=tuple(
            (identity, tuple(child for child in children if child in selected_ids))
            for identity, children in graph_view.edges if identity in selected_ids
        ),
        source_ordinals=tuple((identity, ordinal) for identity, ordinal in graph_view.source_ordinals if identity in selected_ids),
        physical_identities=tuple(identity for identity in graph_view.physical_identities if identity in selected_ids),
        components=tuple(
            selected for component in graph_view.components
            if (selected := tuple(identity for identity in component if identity in selected_ids))
        ),
    )
    selected_graph = replace(
        graph,
        records=tuple(selected_records),
        sequence_view=source_view,
    )
    materialized = render_body_review_rows(
        selected_graph,
        rows_by_path,
        authoritative_paths=snapshot.relative_paths,
        candidate_bridge=bridge,
        source_documents=story_documents,
        registry_snapshot=route_registry,
        seed_registry_snapshot=seed_registry,
    )

    if sequence_out is not None:
        # The graph and these emissions are one source snapshot.  Bind their
        # exact row triples before the snapshot is reconciled; never rebuild
        # order from keys, text, or the eventual output row order.
        bound = bind_body_row_sequence(source_view, bridge, materialized.emissions)
        route_components: dict[str, list[tuple[tuple[str, str, str], ...]]] = {}
        for component in bound.row_components:
            routes_in_component = {identity[0] for identity in component}
            if len(routes_in_component) != 1:
                raise ImportValidationError("body source sequence component crosses translation routes")
            route_components.setdefault(next(iter(routes_in_component)), []).append(component)
        route_physical: dict[str, list[tuple[str, str, str]]] = {}
        for identity in bound.physical_rows:
            route_physical.setdefault(identity[0], []).append(identity)
        for route, physical in route_physical.items():
            components = tuple(route_components.get(route, ()))
            if not components or tuple(identity for component in components for identity in component) != tuple(physical):
                raise ImportValidationError("body source sequence route projection is not closed")
            sequence_out[route] = (tuple(physical), components)

    existing_by_exact: dict[tuple[str, str, str], TranslationRow] = {}
    for row in author_body_rows:
        if row.exact_identity in existing_by_exact:
            raise ImportValidationError(
                "duplicate body review exact identity: "
                f"{row.relative_path}::{row.key}"
            )
        existing_by_exact[row.exact_identity] = row
    current_rows: list[TranslationRow] = []
    formal_source_aliases = source_window_aliases_out if source_window_aliases_out is not None else {}
    superseded_exact: set[tuple[str, str, str]] = set()
    candidate_by_source = {record.candidate.identity.canonical_bytes: record.candidate
                           for record in graph.records}
    emitted_candidates = {record.candidate.identity.canonical_bytes: record.candidate
                          for record in selected_graph.records}
    for emission in materialized.emissions:
        current = emission.row
        if current.stage == 0 and current.exact_identity not in existing_by_exact:
            candidate = emitted_candidates.get(_branch_projection_source_key(emission.identity))
            if candidate is not None:
                # Complete exact author composition determines stage even
                # when earlier seeding has already produced these bytes.
                # The later fixed-carrier rewrite is not an approval gate.
                author_stage = _complete_body_empty_donor_stage(
                    candidate, current.relative_path, current.translation,
                    rows_by_path, story_documents, seed_registry,
                    registry_index=author_stage_registry_index, legacy_index=author_stage_legacy_index,
                )
                if author_stage > 0:
                    current = replace(current, stage=author_stage)
        absorptions = emission.sidecar.get("control_evidence", {}).get("source_window_absorptions", ())
        if absorptions:
            current = replace(current, context=_append_context(current.context,
                "Review source-window absorption: " + json.dumps(list(absorptions), ensure_ascii=False, sort_keys=True)))
            for absorption in absorptions:
                source_key = _branch_projection_source_key(absorption["source_identity"])
                target = candidate_by_source[_branch_projection_source_key(absorption["target_identity"])]
                proof = {**absorption, "source_tree_sha256": target.source_tree_sha256,
                         "target_source_fingerprint": target.source_fingerprint,
                         "target_window_sha256": target.window_sha256}
                binding = (current.exact_identity, proof)
                previous = formal_source_aliases.get(source_key)
                if previous is not None and previous != binding:
                    raise ImportValidationError("ambiguous branch source-window canonical projection")
                formal_source_aliases[source_key] = binding
        existing = existing_by_exact.get(current.exact_identity)
        if existing is not None:
            current = replace(
                current,
                translation=existing.translation,
                stage=existing.stage,
                context=_current_template_context_with_notes(current.context, existing.context),
            )
            superseded_exact.add(existing.exact_identity)
        current_rows.append(current)

    # Reuse the exact current source-sentinel bindings already resolved for
    # author seeding; keep duplicates so full-frame stage proof fails closed.
    source_author_rows_by_pointer: dict[tuple[str, str], list[TranslationRow]] = {}
    source_author_by_exact = composition_rows
    for entry in seed_entries:
        exact = (entry["translation_file"], entry["key"], entry["original_sentinel"]["value"])
        source_author_rows_by_pointer.setdefault(
            (entry["translation_file"], entry["json_pointer"]), []).append(source_author_by_exact[exact])
    donors = [row for row in author_body_rows if row.exact_identity not in superseded_exact]
    if readonly_window_authors and prove_editorial_body_source_row is not None:
        counts = Counter((row.relative_path, _body_root_source_window(row)) for row in (*author_body_rows, *readonly_window_authors))
        for row in readonly_window_authors:
            scope = _body_root_source_window(row)
            if (scope is None or scope in excluded_scopes or counts[row.relative_path, scope] != 1
                    or row.translation in ("", row.original)):
                continue
            try:
                prove_editorial_body_source_row(row, story_documents, source_tree_sha256, document_digest_cache=document_digest_cache)
            except (ImportValidationError, ValueError, TypeError, KeyError, IndexError):
                continue
            donors.append(row)
    current_rows, absorbed_subwindows = _absorb_body_subwindows(
        donors,
        current_rows, story_documents,
        existing_exact_identities={row.exact_identity for row in author_body_rows},
        source_author_rows_by_pointer=source_author_rows_by_pointer,
        author_frames_out=author_frames_out,
    )
    superseded_exact.update(absorbed_subwindows)
    if source_author_snapshot is not None:
        # These exact source-derived emission identities already replace the
        # discovery seed; retaining both copies would duplicate the same AST
        # occurrence. Author identities were independently overlaid above.
        emitted_exact = {row.exact_identity for row in current_rows}
        superseded_exact.update(row.exact_identity for row in body_rows
                                if row.exact_identity in emitted_exact)

    superseded_exact.update(_retire_empty_source_alias_seeds(
        body_rows, author_rows, current_rows, formal_source_aliases, story_documents,
        {identity for sequence, _components in (sequence_out or {}).values() for identity in sequence},
    ))
    current_keys = {(row.relative_path, row.key) for row in current_rows}
    stale_stage0 = {
        row.exact_identity
        for row in body_rows
        if (row.relative_path, row.key) in current_keys
        and row.exact_identity not in superseded_exact
        and "⟦" not in row.original
        and "⟧" not in row.original
        and row.translation == ""
        and type(row.stage) is int
        and row.stage == 0
    }
    stale_raw_with_payload = [
        row
        for row in body_rows
        if (row.relative_path, row.key) in current_keys
        and row.exact_identity not in superseded_exact
        and row.exact_identity not in stale_stage0
        and "⟦" not in row.original
        and "⟧" not in row.original
    ]
    if stale_raw_with_payload:
        raise ImportValidationError(
            "stale raw body review root has translator payload: "
            f"{stale_raw_with_payload[0].relative_path}::"
            f"{stale_raw_with_payload[0].key}"
        )

    combined = tuple(
        row
        for row in snapshot.rows
        if row.exact_identity not in superseded_exact
        and row.exact_identity not in stale_stage0
    ) + tuple(current_rows)
    current_root_proofs = _body_current_root_proofs(
        selected_graph,
        materialized,
        combined,
        source_documents=story_documents,
        source_pointer_by_identity=source_pointer_by_identity,
    )
    if row_provenance_out is not None:
        for emission in materialized.emissions:
            candidate = emitted_candidates[_branch_projection_source_key(emission.identity)]
            row = emission.row
            slot_sources = tuple((slot["token"], slot["absolute_pointer"])
                                 for slot in emission.sidecar["ordering"]["slots"])
            proof = current_root_proofs.get(row.identity)
            members = tuple(
                (member["translation_file"], member["key"], member["original"])
                for member in proof["members"]
            ) if proof is not None else ()
            row_provenance_out[row.exact_identity] = RowProvenance(
                source_pointer=candidate.identity.source_pointer,
                window=candidate.identity.window,
                owner_key=row.key,
                slot_names=tuple(token for token, _ in slot_sources),
                members=members,
                slot_sources=slot_sources,
            )
    # Historical body keys already encode the exact source window. Bind their
    # metadata from that window and fixed skeleton before token reconciliation;
    # fixed literals absorbed by an earlier export need not reappear as leaves.
    bound_legacy = _refresh_stale_body_slot_contexts(
        tuple(row for row in combined if row.identity not in current_root_proofs),
        story_documents,
    )
    bound_by_exact = {row.exact_identity: row for row in bound_legacy}
    combined = tuple(bound_by_exact.get(row.exact_identity, row) for row in combined)
    if reconcile_legacy_review_drafts:
        from .migrations.review_draft_reconciliation import reconcile_review_root_drafts

        combined, _ = reconcile_review_root_drafts(
            combined, source_documents=story_documents, current_root_proofs=current_root_proofs,
        )
    reconciled = _refresh_stale_body_slot_contexts(combined, story_documents)
    return TranslationSnapshot(
        reconciled,
        snapshot.relative_paths,
        _snapshot_digest(reconciled, snapshot.relative_paths),
    )


def _branch_projection_source_key(identity: Mapping[str, object]) -> bytes:
    from .body_boundary_templates import BodyWindowIdentity
    try:
        return BodyWindowIdentity(identity["document_id"], identity["source_pointer"],
                                  tuple(identity["window"]), identity["execution_path"]).canonical_bytes
    except (KeyError, TypeError, ValueError) as exc:
        raise ImportValidationError("invalid branch source projection identity") from exc


def _prepare_branch_review_projection(
    snapshot: TranslationSnapshot,
    audit: BranchFlushAudit,
    documents: Mapping[str, object] | None,
    resolved: Sequence[_ResolvedRow],
    source_window_aliases: Mapping[bytes, object],
) -> tuple[TranslationSnapshot, dict[str, tuple[tuple[str, str, str], Mapping[str, object]]]]:
    """Retire only exact English v1 scaffolds, preserving their source evidence.

    The frozen runtime audit stays intact. Its old flattened capture sentinel
    is not the complete source-review parent. A public roundtrip suppresses
    that old sentinel only beside an exact current parent carrying the same
    source-reproved migration archive.
    """

    if documents is None or not audit.accepted:
        return snapshot, {}
    tree_hash = hashlib.sha256(json.dumps(documents, ensure_ascii=False, sort_keys=True,
                                         separators=(",", ":"), allow_nan=False).encode("utf-8")).hexdigest()
    by_exact = {row.exact_identity: row for row in snapshot.rows}
    _, aliases = _classify_targets(resolved)
    shadowed = {row.exact_identity for row in aliases}
    leaves = {(_canonical_render_document_id(item.document_id), item.pointer): item.row
              for item in resolved if item.row.exact_identity not in shadowed}
    absorbed = _branch_flush_absorbed_leaf_owners(audit, leaves, snapshot.rows, documents)
    projections = {}
    retired = set()
    for window in audit.accepted:
        old_identity = (_BRANCH_FLUSH_FILES[window.document], branch_flush_template_key(window),
                        branch_flush_template_original(window))
        old = by_exact.get(old_identity)
        if old is not None:
            plan = plan_branch_scaffold_migration(window, documents, tree_hash, old, leaves,
                                                   absorbed_leaf_owners=absorbed)
            if (plan.replacement_draft.exact_identity not in by_exact
                    and plan.contract.parent.identity.canonical_bytes not in source_window_aliases):
                continue
            projections[branch_flush_layout_id(window)] = (plan.replacement_draft.exact_identity, plan.archive)
            retired.add(old.exact_identity)
            continue
        contract = build_branch_parent_contract(window, documents, tree_hash)
        parent_identity = (_BRANCH_FLUSH_FILES[window.document], contract.parent.key, contract.parent.original)
        parent = by_exact.get(parent_identity)
        archives = []
        for candidate in ((parent,) if parent is not None else snapshot.rows):
            for line in (candidate.context or "").splitlines():
                if line.startswith("Branch scaffold lineage: "):
                    try:
                        value = json.loads(line.split(": ", 1)[1])
                    except (TypeError, ValueError) as exc:
                        raise ImportValidationError("invalid branch scaffold lineage") from exc
                    old = value.get("old_scaffold", {}) if isinstance(value, Mapping) else {}
                    if tuple(old.get(field) for field in ("relative_path", "key", "original")) == old_identity:
                        archives.append((candidate, value))
        if not archives:
            continue
        if len(archives) != 1:
            raise ImportValidationError("ambiguous branch scaffold lineage")
        parent, archive = archives[0]
        previous = archive.get("old_scaffold", {}) if isinstance(archive, Mapping) else {}
        if not (
            archive.get("schema") == "branch-scaffold-migration-v1"
            and archive.get("replacement_identity") == list(parent.exact_identity)
            and archive.get("contract_replacement_identity", archive.get("replacement_identity")) == list(parent_identity)
            and archive.get("source_identity") == contract.parent.identity.canonical_record
            and archive.get("source_tree_sha256") == tree_hash
            and archive.get("source_fingerprint") == contract.parent.source_fingerprint
            and archive.get("window_sha256") == contract.parent.window_sha256
            and archive.get("capture_evidence_scope") == "source-reproved-v1-contract"
            and archive.get("runtime_publication_claim") is False
            and archive.get("legacy_captures") == [asdict(binding) for binding in branch_flush_leaf_bindings(window)]
            and isinstance(previous, Mapping)
            and tuple(previous.get(field) for field in ("relative_path", "key", "original")) == old_identity
            and previous.get("translation") == previous.get("original")
        ):
            raise ImportValidationError("branch scaffold lineage differs from current source contract")
        projections[branch_flush_layout_id(window)] = (parent_identity, archive)
    rows = tuple(row for row in snapshot.rows if row.exact_identity not in retired)
    return TranslationSnapshot(rows, snapshot.relative_paths, _snapshot_digest(rows, snapshot.relative_paths)), projections


def _bind_branch_review_projection(
    snapshot: TranslationSnapshot,
    projections: Mapping[str, tuple[tuple[str, str, str], Mapping[str, object]]],
    *,
    source_window_aliases: Mapping[bytes, tuple[tuple[str, str, str], Mapping[str, object]]] = MappingProxyType({}),
    canonical_projections_out: dict[str, tuple[tuple[str, str, str], Mapping[str, object]]] | None = None,
) -> TranslationSnapshot:
    by_exact = {row.exact_identity: row for row in snapshot.rows}
    replacements = {}
    for layout_id, (identity, archive) in projections.items():
        expected_identity = identity
        updated_archive = dict(archive)
        updated_archive.pop("contract_replacement_identity", None)
        updated_archive.pop("canonical_parent_projection", None)
        updated_archive["replacement_identity"] = list(identity)
        parent = by_exact.get(identity)
        if parent is None:
            binding = source_window_aliases.get(_branch_projection_source_key(archive.get("source_identity", {})))
            if binding is None:
                raise ImportValidationError("branch complete source-review parent was not physically materialized: " + repr(identity))
            identity, proof = binding
            if not (proof.get("source_identity") == archive.get("source_identity")
                    and proof.get("source_original") == expected_identity[2]
                    and proof.get("source_fingerprint") == archive.get("source_fingerprint")
                    and proof.get("window_sha256") == archive.get("window_sha256")
                    and proof.get("source_tree_sha256") == archive.get("source_tree_sha256")
                    and proof.get("runtime_publication_claim") is False):
                raise ImportValidationError("branch source-window projection differs from current contract")
            parent = by_exact.get(identity)
            if parent is None:
                raise ImportValidationError("branch canonical source-review parent was not physically materialized")
            anchor = _body_root_source_window(parent)
            if anchor is None or _branch_projection_source_key({"document_id": anchor[0], "source_pointer": anchor[1],
                    "window": list(anchor[2]), "execution_path": anchor[3]}) != _branch_projection_source_key(proof["target_identity"]):
                raise ImportValidationError("branch canonical row source identity differs from graph projection")
            updated_archive.update(replacement_identity=list(identity), contract_replacement_identity=list(expected_identity),
                                   canonical_parent_projection=dict(proof))
        label = "Branch scaffold lineage: " + json.dumps(updated_archive, ensure_ascii=False, sort_keys=True)
        context = parent.context
        existing = [line for line in (context or "").splitlines() if line.startswith("Branch scaffold lineage: ")]
        if existing and existing != [label]:
            raise ImportValidationError("conflicting branch scaffold archive on current complete parent")
        if not existing:
            context = _append_context(context, label)
        replacements[identity] = replace(parent, context=context)
        if canonical_projections_out is not None:
            canonical_projections_out[layout_id] = (identity, updated_archive)
    rows = tuple(replacements.get(row.exact_identity, row) for row in snapshot.rows)
    return TranslationSnapshot(rows, snapshot.relative_paths, _snapshot_digest(rows, snapshot.relative_paths))


def _discover_external_action_scalars(
    snapshot: TranslationSnapshot, source_root: Path,
) -> TranslationSnapshot:
    """Discover share-message leaves without making them body literals."""
    rows = list(snapshot.rows)
    documents: dict[str, tuple[Any, Any]] = {}
    existing: set[tuple[str, str]] = set()
    for relative in snapshot.relative_paths:
        spec = _document_for(relative)
        if spec.adapter != "story-reference":
            continue
        if spec.id not in documents:
            try:
                documents[spec.id] = (spec, _read_source_document(source_root, spec)[1])
            except FileNotFoundError:
                # Synthetic-only fixtures may intentionally have no story source.
                continue
        document = documents[spec.id][1]
        names = None
        for row in snapshot.rows:
            if row.relative_path != relative or _is_synthetic_template_key(row.key):
                continue
            number = _l_number(row.key)
            if number is not None and names is None:
                names = _indexed_stitch_names(source_root, spec)
            name = names[number] if number is not None and names is not None and number < len(names) else None
            try:
                existing.add((spec.id, canonical_pointer(_resolve_row(document, row, spec, name))))
            except ImportValidationError:
                # The ordinary resolver still validates stale input below.
                continue
    for document_id, (spec, document) in documents.items():
        owner = _canonical_render_document_id(document_id)
        pending = [(document.get(namespace), (namespace,)) for namespace in ("buildingBlocks", "stitches")]
        while pending:
            node, tokens = pending.pop()
            if isinstance(node, Mapping):
                if "action" in node:
                    info = node.get("userInfo")
                    message = info.get("message") if isinstance(info, Mapping) else None
                    if node["action"] != "setTweet" or not isinstance(message, str) or not message.strip():
                        continue
                    message_tokens = (*tokens, "userInfo", "message")
                    pointer = canonical_pointer(message_tokens)
                    if (document_id, pointer) in existing:
                        continue
                    relative = _body_review_route_for_candidate(
                        {"owner": owner, "identity": {"source_pointer": pointer}}, snapshot.relative_paths,
                    )
                    if relative is None:
                        raise ImportValidationError(f"external action has no unique story route: {owner}:{pointer}")
                    key_tokens = (("BB", *tokens[1:]) if tokens[0] == "buildingBlocks" else tokens[1:])
                    row = TranslationRow(relative, ".".join(map(str, (*key_tokens, "userInfo", "message"))), message, "", 0)
                    if canonical_pointer(_resolve_row(document, row, spec)) != pointer:
                        raise ImportValidationError(f"external action key does not bind exact source: {owner}:{pointer}")
                    rows.append(row)
                    existing.add((document_id, pointer))
                    continue
                pending.extend((child, (*tokens, key)) for key, child in reversed(tuple(node.items())))
            elif isinstance(node, list):
                pending.extend((node[index], (*tokens, index)) for index in range(len(node) - 1, -1, -1))
    result = tuple(sorted(rows, key=lambda row: row.exact_identity))
    return TranslationSnapshot(result, snapshot.relative_paths, _snapshot_digest(result, snapshot.relative_paths))


def export_template_snapshot(
    translations_root: Path,
    source_root: Path,
    output_root: Path,
    *,
    branch_audit: BranchFlushAudit | None = None,
    frozen_inventory: Mapping[str, object] | None = None,
    story_documents: Mapping[str, object] | None = None,
    review_only_entries: Sequence[Mapping[str, object]] = (),
    translation_paths: Sequence[str] | None = None,
    write_output: bool = True,
    preview_templates: bool = False,
    allow_unresolved_templates: bool = False,
    source_author_snapshot: TranslationSnapshot | None = None,
    readonly_window_authors: Sequence[TranslationRow] = (),
    prove_editorial_body_source_row: Callable[..., object] | None = None,
    source_review_records: Sequence[Mapping[str, object]] | None = None,
    excluded_body_review_scopes: Sequence[tuple[str, str, tuple[int, int], str]] = (),
    document_digest_cache: SourceDocumentDigestCache | None = None,
    body_discovery: BodyReviewDiscovery | None = None,
    body_candidate_graph: BodyCandidateGraph | None = None,
    reconcile_legacy_review_drafts: bool = False,
    workers: int = 8,
) -> TemplateExportResult:
    supplied_branch_audit = branch_audit is not None
    if document_digest_cache is None:
        document_digest_cache = SourceDocumentDigestCache()
    if branch_audit is not None and (
        frozen_inventory is not None or story_documents is not None
    ):
        raise ImportValidationError(
            "branch-flush export accepts either an audit or inventory plus documents"
        )
    if branch_audit is None:
        if frozen_inventory is None and story_documents is None:
            branch_audit = BranchFlushAudit((), ())
        elif frozen_inventory is not None and story_documents is not None:
            branch_audit = body_discovery.branch_audit if body_discovery is not None else audit_branch_flush(story_documents, frozen_inventory)
        else:
            raise ImportValidationError(
                "branch-flush inventory and story documents must be supplied together"
            )
    translations_root = Path(translations_root).resolve(strict=True)
    source_root = Path(source_root).resolve(strict=True)
    output_root = Path(output_root).resolve(strict=False)
    if write_output:
        for label, input_root in (
            ("translation", translations_root),
            ("source", source_root),
        ):
            if _paths_overlap(output_root, input_root):
                raise ImportValidationError(f"template output overlaps {label} root")
    # The historical export command uses the frozen game route set by
    # default.  Maintenance/regeneration callers can supply the current
    # structure route set so added or removed files are handled naturally.
    effective_translation_paths = tuple(
        AUTHORITATIVE_TRANSLATION_PATHS
        if translation_paths is None
        else translation_paths
    )
    input_snapshot = _translation_snapshot(
        translations_root,
        allowlist=effective_translation_paths,
        allow_published_whitespace=True,
    )
    if input_snapshot.relative_paths != effective_translation_paths:
        input_snapshot = TranslationSnapshot(
            input_snapshot.rows,
            effective_translation_paths,
            _snapshot_digest(input_snapshot.rows, effective_translation_paths),
        )
    original_input_snapshot = input_snapshot
    # Plain source-review regeneration discovers body roots from the native
    # SOURCE and its adjacent frozen inventory without enabling branch-flush
    # publication.  Consume those same proof inputs here so L2 can bind their
    # closed sequence; the explicitly selected branch audit remains unchanged.
    body_review_documents = body_discovery.documents if body_discovery is not None else story_documents
    body_review_inventory = frozen_inventory
    body_review_audit = branch_audit
    if (
        not supplied_branch_audit
        and body_discovery is None
        and story_documents is None
        and frozen_inventory is None
        and any(row.key.endswith(_BODY_TEMPLATE_SUFFIXES) for row in input_snapshot.rows)
    ):
        inventory_path = source_root.parent / "body-branch-flush-v1-inventory.json"
        native_paths = tuple(
            source_root / f"s{number}_stub" / filename
            for number in (1, 2)
            for filename in (f"Sorcery{number}.json", f"Sorcery{number}.inkcontent")
        )
        if inventory_path.is_file() and all(path.is_file() for path in native_paths):
            body_review_inventory = _read_json(inventory_path)
            if not isinstance(body_review_inventory, Mapping):
                raise ImportValidationError(f"body inventory must be an object: {inventory_path}")
            body_review_documents = load_story_documents(source_root)
            body_review_audit = audit_branch_flush(body_review_documents, body_review_inventory)
    from packages.packager.review_only import partition_review_only_snapshot

    # Supplied registry identities describe the input, before source refresh
    # can absorb a smaller paragraph root into its current parent template.
    _, supplied_review_rows = partition_review_only_snapshot(
        original_input_snapshot, {"review_only_entries": list(review_only_entries)}
    )
    # Catalogs are passed through in their original array order.
    baseline_rows_by_relative = _physical_baseline_rows_by_relative(
        translations_root,
        original_input_snapshot,
    )
    catalog_passthrough_by_relative = _catalog_passthrough_routes(
        baseline_rows_by_relative, source_root
    )
    # Resolve ordinary rows once before body refresh so compatibility proofs
    # can name exact source pointers.  Synthetic body rows are excluded by
    # ``_resolve_rows`` itself; a deliberately minimal fixture may not carry
    # source files, in which case refresh remains fail-closed without proof.
    source_pointer_by_identity: dict[tuple[str, str, str], str] = {}
    pre_resolved = ()
    if body_review_documents is not None:
        try:
            _pre_specs, _pre_documents, pre_resolved = _resolve_rows(
                tuple(row for row in input_snapshot.rows
                      if row.relative_path not in catalog_passthrough_by_relative),
                source_root,
            )
        except (ImportValidationError, OSError, UnicodeError, ValueError):
            pre_resolved = ()
        source_pointer_by_identity = {
            item.row.exact_identity: item.pointer for item in pre_resolved
        }
        if source_author_snapshot is not None:
            # Resolve the actual supplied author rows, not their discarded
            # discovery successors. Synthetic frames keep their absolute AST
            # proof; ordinary leaf rows use the normal current-source adapter.
            author_by_route: dict[str, tuple[TranslationRow, ...]] = {
                path: tuple(row for row in source_author_snapshot.rows if row.relative_path == path)
                for path in source_author_snapshot.relative_paths
            }
            author_catalogs = _catalog_passthrough_routes(author_by_route, source_root)
            _, _, resolved_authors = _resolve_rows(tuple(
                row for row in source_author_snapshot.rows if row.relative_path not in author_catalogs
            ), source_root)
            source_pointer_by_identity.update(
                (item.row.exact_identity, item.pointer) for item in resolved_authors)
    source_window_aliases: dict[bytes, tuple[tuple[str, str, str], Mapping[str, object]]] = {}
    author_frames: dict[tuple[str, str, str], tuple[TranslationRow, ...]] = {}
    row_provenance: dict[tuple[str, str, str], RowProvenance] = {}
    try:
        body_sequence_by_relative: dict[
            str,
            tuple[
                tuple[tuple[str, str, str], ...],
                tuple[tuple[tuple[str, str, str], ...], ...],
            ],
        ] = {}
        input_snapshot = _refresh_body_review_roots(
            input_snapshot,
            story_documents=body_review_documents,
            frozen_inventory=body_review_inventory,
            branch_audit=body_review_audit,
            sequence_out=body_sequence_by_relative,
            source_pointer_by_identity=source_pointer_by_identity,
            source_window_aliases_out=source_window_aliases,
            source_author_snapshot=source_author_snapshot,
            readonly_window_authors=readonly_window_authors,
            prove_editorial_body_source_row=prove_editorial_body_source_row,
            document_digest_cache=document_digest_cache,
            source_review_records=source_review_records,
            excluded_body_review_scopes=excluded_body_review_scopes,
            body_discovery=body_discovery,
            body_candidate_graph=body_candidate_graph,
            author_frames_out=author_frames,
            row_provenance_out=row_provenance,
            reconcile_legacy_review_drafts=reconcile_legacy_review_drafts,
        )
    except ImportValidationError as exc:
        # A caller may supply a deliberately minimal source fixture together
        # with an empty/frozen inventory.  Body refresh is an optimization for
        # matching existing review roots; it must not turn that fixture into a
        # branch-audit requirement.  Preserve the original snapshot and let
        # the normal resolver/reporting seam handle any stale root.
        if "branch-flush validated audit does not exactly match frozen identities" not in str(exc):
            raise
        branch_audit = BranchFlushAudit((), ())
        body_sequence_by_relative = {}
    if (
        frozen_inventory is not None
        and isinstance(frozen_inventory.get("accepted"), list)
        and isinstance(frozen_inventory.get("excluded"), list)
        and not frozen_inventory["accepted"]
        and not frozen_inventory["excluded"]
        and branch_audit.inventory_drift
    ):
        # Empty fixture inventories intentionally carry no branch publication
        # universe.  Keep their source refresh focused on stitch/BB rows.
        branch_audit = BranchFlushAudit((), ())
    input_snapshot = _discover_external_action_scalars(input_snapshot, source_root)
    input_snapshot, branch_review_projections = _prepare_branch_review_projection(
        input_snapshot, branch_audit, story_documents, pre_resolved, source_window_aliases,
    )
    physical_branch_audit = replace(branch_audit, accepted=tuple(
        window for window in branch_audit.accepted
        if branch_flush_layout_id(window) not in branch_review_projections
    ))
    canonical_branch_projections: dict[str, tuple[tuple[str, str, str], Mapping[str, object]]] = {}
    input_snapshot = _bind_branch_review_projection(input_snapshot, branch_review_projections,
        source_window_aliases=source_window_aliases, canonical_projections_out=canonical_branch_projections)
    # These suffixes are stable public markers for source-only render-boundary
    # rows.  They must be partitioned before legacy source resolution.
    # Keep the default API lossless: callers may provide additional review-only
    # identities, but do not need to rediscover these rows from a registry just
    # to prevent them from entering legacy source resolution.
    refreshed_identities = {row.exact_identity for row in input_snapshot.rows}
    effective_review_only_entries = [review_only_entry_for_row(row)
        for row in supplied_review_rows if row.exact_identity in refreshed_identities]
    supplied_identities = {
        (
            entry.get("translation_file"),
            entry.get("key"),
            entry.get("original_sentinel", {}).get("value")
            if isinstance(entry.get("original_sentinel"), Mapping)
            else None,
        )
        for entry in effective_review_only_entries
        if isinstance(entry, Mapping)
    }
    for row in input_snapshot.rows:
        if not row.key.endswith((".__body_template__", ".__postpositive_template__")):
            continue
        if row.exact_identity not in supplied_identities:
            effective_review_only_entries.append(review_only_entry_for_row(row))

    runtime_snapshot, review_only_rows = partition_review_only_snapshot(
        input_snapshot,
        {"review_only_entries": effective_review_only_entries},
    )
    relative_specs, documents, resolved = _resolve_rows(
        tuple(row for row in runtime_snapshot.rows
              if row.relative_path not in catalog_passthrough_by_relative),
        source_root,
    )
    active_leaf_targets, shadowed_aliases = _classify_targets(resolved)
    shadowed_exact = {row.exact_identity for row in shadowed_aliases}
    alias_migrations = tuple(
        MigrationClassification(
            "shadowed-source-alias", item.row.relative_path, item.row.key, item.row.original,
            json.dumps({"source_pointer": item.pointer, "translation": item.row.translation,
                        "stage": item.row.stage, "context": item.row.context}, ensure_ascii=False),
        )
        for item in resolved if item.row.exact_identity in shadowed_exact
    )
    resolved = tuple(item for item in resolved if item.row.exact_identity not in shadowed_exact)
    active_exact = {
        item.row.exact_identity
        for item in resolved
        if item.row.exact_identity not in shadowed_exact
    }
    pointer_row_counts = Counter(item.pointer for item in resolved)
    branch_leaf_rows: dict[tuple[str, str], TranslationRow] = {}
    for item in resolved:
        if item.row.exact_identity in shadowed_exact:
            continue
        document = _canonical_render_document_id(item.document_id)
        if document in ("s1", "s2"):
            branch_leaf_rows[(document, item.pointer)] = item.row
    existing_branch = {
        row.exact_identity: row
        for row in input_snapshot.rows
        if _is_branch_flush_template_key(row.key)
    }
    branch_source_documents = {
        _canonical_render_document_id(document_id): document
        for document_id, document in documents.items()
    }
    if story_documents is not None:
        branch_source_documents.update(story_documents)
    absorbed_branch_leaves = _branch_flush_absorbed_leaf_owners(
        physical_branch_audit, branch_leaf_rows, input_snapshot.rows, branch_source_documents,
    )
    branch_drafts = render_branch_flush_template_rows(
        physical_branch_audit, branch_leaf_rows, existing_template_rows=existing_branch,
        absorbed_leaf_owners=absorbed_branch_leaves,
        source_documents=story_documents,
    )
    expected_branch_by_identity = {row.exact_identity: row for row in branch_drafts}
    if len(expected_branch_by_identity) != len(branch_drafts):
        raise ImportValidationError("duplicate branch-flush template identity")
    stale_branch = sorted(set(existing_branch) - set(expected_branch_by_identity))
    # A changed source window is not proof of a replacement for translator
    # payload. Without an exact retirement relation retain fail-closed
    # behavior; only empty stage-zero obsolete scaffolding may disappear.
    stale_branch_rows = tuple(existing_branch[identity] for identity in stale_branch)
    if any(row.translation != "" or row.stage > 0 for row in stale_branch_rows):
        stale = next(row for row in stale_branch_rows if row.translation != "" or row.stage > 0)
        raise ImportValidationError(
            f"stale branch-flush template has translator payload without replacement proof: "
            f"{stale.relative_path}::{stale.key}"
        )
    branch_rows = tuple(
        draft
        if (existing := existing_branch.get(draft.exact_identity)) is None
        else replace(
            draft,
            translation=existing.translation,
            stage=existing.stage,
        )
        for window, draft in zip(physical_branch_audit.accepted, branch_drafts)
    )
    branch_rows_by_relative: dict[str, list[TranslationRow]] = {}
    for row in branch_rows:
        branch_rows_by_relative.setdefault(row.relative_path, []).append(row)
    branch_review_only_identities = {
        row.exact_identity
        for window, row in zip(physical_branch_audit.accepted, branch_rows)
        if any((window.document, binding.path) in absorbed_branch_leaves
               for binding in branch_flush_leaf_bindings(window))
    }
    review_only_identities = {
        row.exact_identity for row in review_only_rows
    } | branch_review_only_identities
    branch_groups_by_leaf: dict[tuple[str, str, str], set[str]] = {}
    branch_members_by_template: dict[
        tuple[str, str, str],
        tuple[tuple[str, int, tuple[str, str, str]], ...],
    ] = {}
    for window, row in zip(physical_branch_audit.accepted, branch_drafts):
        layout_id = branch_flush_layout_id(window)
        ordered_members: list[tuple[str, int, tuple[str, str, str]]] = []
        slot_sources = []
        for binding in branch_flush_leaf_bindings(window):
            if binding.kind == "literal":
                continue
            assert binding.token is not None and binding.slot is not None
            slot_sources.append((binding.token, binding.path))
            member = branch_leaf_rows.get((window.document, binding.path))
            if member is None:
                if (window.document, binding.path) in absorbed_branch_leaves:
                    # The complete body owner is not a replacement carrier
                    # for this branch token. Keep the branch review row but
                    # do not invent a member identity or split its Chinese.
                    continue
                raise ImportValidationError(
                    f"branch-flush translation leaf is missing: {window.document}{binding.path}"
                )
            groups = branch_groups_by_leaf.setdefault(member.exact_identity, set())
            groups.add(layout_id)
            ordered_members.append(
                (binding.token, binding.slot, member.exact_identity)
            )
            if len(groups) != 1:
                raise ImportValidationError(
                    f"branch-flush translation leaf belongs to overlapping groups: "
                    f"{member.relative_path}::{member.key}"
                )
        branch_members_by_template[row.exact_identity] = tuple(ordered_members)
        row_provenance[row.exact_identity] = RowProvenance(
            source_pointer=window.source_pointer,
            window=window.window,
            owner_key=row.key,
            slot_names=tuple(token for token, _ in slot_sources),
            members=tuple(identity for _, _, identity in ordered_members),
            slot_sources=tuple(slot_sources),
        )
    resolved_by_relative: dict[str, list[_ResolvedRow]] = {}
    for item in resolved:
        resolved_by_relative.setdefault(item.row.relative_path, []).append(item)

    # In the explicit permissive export mode, stale ordinary template rows are
    # retained for translator review.  They never enter ``runtime_snapshot``
    # or a publication group; this side stream is populated only after the
    # current source discovery has failed to prove retirement.
    unresolved_stale_templates_by_relative: dict[str, list[TranslationRow]] = {}

    existing_templates = {
        row.exact_identity: row
        for row in input_snapshot.rows
        if row.key.endswith(".__template__")
        and not _is_branch_flush_template_key(row.key)
        and row.exact_identity not in review_only_identities
    }
    existing_templates_by_key: dict[tuple[str, str], list[TranslationRow]] = {}
    for row in existing_templates.values():
        existing_templates_by_key.setdefault((row.relative_path, row.key), []).append(
            row
        )

    def contextual_value_migration(
        relative: str, template: TemplateSpec
    ) -> tuple[TranslationRow, TranslationRow] | None:
        matches = existing_templates_by_key.get((relative, template.key), ())
        migrated = [
            (row, candidate)
            for row in matches
            if (candidate := _migrate_contextual_value_tokens(row, template)) is not None
        ]
        if len(migrated) > 1:
            raise ImportValidationError(
                f"ambiguous contextual Value template migration: {relative}::{template.key}"
            )
        return migrated[0] if migrated else None
    templates_by_relative: dict[str, tuple[TemplateSpec, ...]] = {}
    discovered_by_relative: dict[str, tuple[TemplateSpec, ...]] = {}
    priority_by_relative: dict[
        str, tuple[tuple[str, int, tuple[str, ...]], ...]
    ] = {}
    all_specs: list[TemplateSpec] = []
    selectable_by_source: dict[
        tuple[str, str], list[tuple[str, TemplateSpec, bool]]
    ] = {}
    legacy_pointer_prefixes = _build_legacy_pointer_prefix_index(
        resolved_by_relative
    )
    from .template_route_workers import discover_template_routes
    route_discovery = {
        relative: (discovered, priority)
        for relative, discovered, priority in discover_template_routes(
            tuple((relative, relative_specs[relative].id, documents[relative_specs[relative].id])
                  for relative in input_snapshot.relative_paths if relative in relative_specs),
            workers=workers,
        )
    }
    for relative in input_snapshot.relative_paths:
        spec = relative_specs.get(relative)
        if spec is None:
            templates_by_relative[relative] = ()
            continue
        document = documents[spec.id]
        discovered, priority = route_discovery[relative]
        discovered_by_relative[relative] = discovered
        priority_by_relative[relative] = priority
        legacy_prefixes = legacy_pointer_prefixes.get(relative, frozenset())
        for template in discovered:
            synthetic_identity = (
                relative,
                template.key,
                template.canonical_original,
            )
            has_legacy_descendant = _legacy_pointer_prefix_index_has_descendant(
                legacy_prefixes, template.source_pointer
            )
            is_exact_template_only = (
                "/FightScenes/" in relative
                and _is_exact_fight_tag_template(document, template)
            )
            has_complete_sentence_candidate = any(
                candidate.original == template.full_source_sentence
                for candidate in existing_templates_by_key.get(
                    (relative, template.key), ()
                )
            )
            if (
                has_legacy_descendant
                or is_exact_template_only
                or synthetic_identity in existing_templates
                or has_complete_sentence_candidate
                or contextual_value_migration(relative, template) is not None
            ):
                selectable_by_source.setdefault(
                    (spec.id, template.source_pointer), []
                ).append((relative, template, has_legacy_descendant))

    selected_layouts: dict[str, set[str]] = {
        relative: set() for relative in input_snapshot.relative_paths
    }
    for source_identity, candidates in selectable_by_source.items():
        existing = [
            candidate
            for candidate in candidates
            if (
                existing_template := (
                    existing_templates.get(
                        (candidate[0], candidate[1].key, candidate[1].canonical_original)
                    )
                    or (
                        migration[1]
                        if (
                            migration := contextual_value_migration(
                                candidate[0], candidate[1]
                            )
                        )
                        is not None
                        else None
                    )
                )
            ) is not None
            and (existing_template.translation != "" or existing_template.stage > 0)
        ]
        descendants = [candidate for candidate in candidates if candidate[2]]
        if len(existing) > 1:
            rendered = ", ".join(
                f"{relative}::{template.key}" for relative, template, _ in existing
            )
            raise ImportValidationError(
                "template source has conflicting existing synthetic identities: "
                f"{source_identity[0]}{source_identity[1]}: {rendered}"
            )
        if len(descendants) > 1:
            rendered = ", ".join(
                f"{relative}::{template.key}" for relative, template, _ in descendants
            )
            raise ImportValidationError(
                "template source has multiple legacy-descendant owners: "
                f"{source_identity[0]}{source_identity[1]}: {rendered}"
            )
        if len(existing) == 1:
            winner = existing[0]
        elif len(descendants) == 1:
            winner = descendants[0]
        elif len(candidates) == 1:
            winner = candidates[0]
        else:
            rendered = ", ".join(
                f"{relative}::{template.key}" for relative, template, _ in candidates
            )
            raise ImportValidationError(
                "template-only source has multiple owners: "
                f"{source_identity[0]}{source_identity[1]}: {rendered}"
            )
        selected_layouts[winner[0]].add(winner[1].layout_id)

    for relative in input_snapshot.relative_paths:
        selected = tuple(
            template
            for template in discovered_by_relative.get(relative, ())
            if template.layout_id in selected_layouts[relative]
            and (
                relative,
                template.key,
                template.canonical_original,
            )
            not in review_only_identities
        )
        if selected:
            # Selection by existing literal carriers is not a source tree:
            # a pure selector parent can have only synthetic children and no
            # ordinary carrier of its own. Close the exact current AST parent
            # chain before materialization/ordering, never detach a child or
            # reinterpret a missing parent as a publication root.
            selected = close_source_template_parent_selection(
                discovered_by_relative[relative], selected,
                documents[relative_specs[relative].id],
            )
            if any((relative, item.key, item.canonical_original)
                   in review_only_identities for item in selected):
                raise ImportValidationError(
                    "required source template parent has a conflicting review-only role: "
                    + relative
                )
        templates_by_relative[relative] = selected
        all_specs.extend(selected)

    specs_by_layout = {spec.layout_id: spec for spec in all_specs}

    migrations: list[MigrationClassification] = list(alias_migrations)
    migrations.extend(
        MigrationClassification(
            "branch-scaffold-complete-parent", old["relative_path"], old["key"], old["original"],
            json.dumps(dict(archive, archived_row=old), ensure_ascii=False, sort_keys=True),
        )
        for _identity, archive in branch_review_projections.values()
        if (old := archive["old_scaffold"])["key"] in {row.key for row in original_input_snapshot.rows}
    )
    migrations.extend(
        MigrationClassification(
            "catalog-route-unbound", row.relative_path, row.key, row.original,
            "opaque catalog passthrough; no discoverable templates; "
            "no source occurrence or runtime owner bound; strict import still required",
        )
        for rows in catalog_passthrough_by_relative.values() for row in rows
    )
    removed_legacy_literals: list[RemovedLegacyLiteral] = []
    fixed_literal_ownership_claims = []
    migrations.extend(
        MigrationClassification(
            "stale-branch-flush-template",
            row.relative_path,
            row.key,
            row.original,
            json.dumps({
                "reason": "obsolete empty branch scaffolding; no translator payload",
                "archived_row": {"relative_path": row.relative_path, "key": row.key,
                    "original": row.original, "translation": row.translation,
                    "stage": row.stage, "context": row.context},
            }, ensure_ascii=False, sort_keys=True),
        )
        for row in stale_branch_rows
    )
    migrations.extend(
        MigrationClassification(
            "branch-flush-absorbed-leaf-review-only", row.relative_path, row.key, row.original,
            json.dumps({
                "reason": "current body owners absorb exact fixed leaf pointers; branch runtime closure unavailable",
                "source_pointer": window.source_pointer, "window": list(window.window),
                "source_fingerprint": window.source_fingerprint,
                "archived_row": {"relative_path": row.relative_path, "key": row.key,
                    "original": row.original, "translation": row.translation,
                    "stage": row.stage, "context": existing_branch.get(row.exact_identity, row).context},
                "absorbed_leaves": [
                    {"source_pointer": binding.path, "source_text": binding.text,
                     "owner_identity": list(absorbed_branch_leaves[(window.document, binding.path)].exact_identity)}
                    for binding in branch_flush_leaf_bindings(window)
                    if (window.document, binding.path) in absorbed_branch_leaves
                ],
            }, ensure_ascii=False, sort_keys=True),
        )
        for window, row in zip(physical_branch_audit.accepted, branch_rows)
        if row.exact_identity in branch_review_only_identities
    )
    for item in resolved:
        row = item.row
        if _is_published_whitespace(row):
            migrations.append(
                MigrationClassification(
                    "published-pure-whitespace",
                    row.relative_path,
                    row.key,
                    row.original,
                )
            )
        if "/FightScenes/" not in row.relative_path or row.stage <= 0:
            continue
        if row.translation == "":
            migrations.append(
                MigrationClassification(
                    "explicit-blank", row.relative_path, row.key, row.original
                )
            )
        if _has_semantic_english(row.original) and not _is_semantic(row.translation):
            migrations.append(
                MigrationClassification(
                    "punctuation-or-blank-risk",
                    row.relative_path,
                    row.key,
                    row.original,
                )
            )
    output_rows: dict[str, list[TranslationRow]] = {}
    ordering_audits: list[OrderingAuditRecord] = []
    ordering_residuals: list[OrderingResidualRecord] = []
    review_only_replacements: dict[tuple[str, str, str], TranslationRow] = {}
    layout_member_identities: dict[str, set[tuple[str, str, str]]] = {}
    template_member_identities: set[tuple[str, str, str]] = set()
    template_identity_by_layout: dict[str, tuple[str, str, str]] = {}
    migrated_template_old_identities: set[tuple[str, str, str]] = set()
    for relative in input_snapshot.relative_paths:
        if relative in catalog_passthrough_by_relative:
            output_rows[relative] = list(catalog_passthrough_by_relative[relative])
            continue
        specs = templates_by_relative[relative]
        resolved_rows = resolved_by_relative.get(relative, [])
        # A draft template is gated by its own row.  Keep legacy leaf stages so
        # exporting a new template cannot withdraw already-published translations.
        active_by_pointer: dict[str, TranslationRow] = {}
        for item in resolved_rows:
            previous = active_by_pointer.get(item.pointer)
            if previous is None or (_l_number(previous.key) is not None and _l_number(item.row.key) is None):
                active_by_pointer[item.pointer] = item.row
        generated: list[TranslationRow] = []
        generation_evidence: dict[str, str] = {}
        document_spec = relative_specs.get(relative)
        document = None if document_spec is None else documents[document_spec.id]
        body_review_by_stem: dict[tuple[str, str], list[TranslationRow]] = {}
        for candidate in review_only_rows:
            parts = candidate.key.split(".")
            if len(parts) >= 2:
                body_review_by_stem.setdefault((candidate.relative_path, ".".join(parts[:2])), []).append(candidate)
        for spec in specs:
            draft = render_template_row(spec)
            existing = existing_templates.get(draft.exact_identity)
            complete_migration: _CompleteTemplateMigration | None = None
            complete_migration_old_identity: tuple[str, str, str] | None = None
            if existing is None:
                # Older ParaTranz exports sometimes kept the complete source
                # sentence as ``original`` on a synthetic row.  Resolve that
                # row by its route/key only after requiring a unique candidate;
                # the source sentence itself is never used as a fuzzy key.
                key_candidates = existing_templates_by_key.get(
                    (relative, spec.key), ()
                )
                if len(key_candidates) == 1:
                    complete_migration_old_identity = key_candidates[0].exact_identity
                    candidate = _migrate_complete_sentence_template(
                        key_candidates[0], spec
                    )
                    if candidate.status != "not-applicable":
                        complete_migration = candidate
                        existing = candidate.row or key_candidates[0]
            # An exact canonical source identity is already a template, not a
            # legacy complete-sentence candidate. It must reach the exact-token
            # gate without being discarded because its Chinese contains '['.
            if complete_migration is not None and complete_migration.status == "conflict":
                conflict_detail = json.dumps(
                    {"reason": complete_migration.detail,
                     "candidate": _row_record(existing)},
                    ensure_ascii=False, sort_keys=True,
                )
                migrations.append(
                    MigrationClassification(
                        "unsafe-complete-sentence-template",
                        relative,
                        spec.key,
                        existing.original,
                        conflict_detail,
                    )
                )
                # Keep the candidate out of the editable template.  The
                # current source draft is emitted below (usually stage 0),
                # while this migration record makes the unsafe input visible
                # to the reviewer instead of silently publishing its English
                # fixed text or treating it as a leaf-only seed.
                if complete_migration_old_identity is not None:
                    migrated_template_old_identities.add(complete_migration_old_identity)
                existing = None
                complete_migration = None
            if complete_migration is not None and complete_migration.status == "migrated":
                assert complete_migration.row is not None
                if complete_migration_old_identity is not None:
                    migrated_template_old_identities.add(complete_migration_old_identity)
                migrations.append(
                    MigrationClassification(
                        "complete-sentence-template-migration",
                        relative,
                        spec.key,
                        complete_migration_old_identity[2]
                        if complete_migration_old_identity is not None
                        else complete_migration.row.original,
                        "fixed literals copied from translated complete sentence",
                    )
                )
            value_migration = (
                None
                if existing is not None
                else contextual_value_migration(relative, spec)
            )
            if value_migration is not None:
                old_existing, existing = value_migration
                migrated_template_old_identities.add(old_existing.exact_identity)
                migrations.append(
                    MigrationClassification(
                        "structured-template-contextual-value-token",
                        relative,
                        spec.key,
                        old_existing.original,
                    )
                )
            if (existing is not None and existing.stage == 0
                    and existing.translation == existing.original
                    and any(
                        (carrier := active_by_pointer.get(pointer)) is not None
                        and (carrier.stage > 0 or carrier.translation != "")
                        and carrier.translation != carrier.original
                        for pointer in _expected_fixed_pointers((spec,), document).get(spec.layout_id, ())
                    )):
                # A copied source seed has no authored translation. Rebuild
                # it from the current exact fixed carriers, including approved
                # empty deletions, rather than freezing an obsolete English seed.
                existing = None
            keep_preview_text = (
                preview_templates and document_spec.adapter == "fight-scenes"
                and template_spec_allows_publication(spec) and existing is not None
                and existing.exact_identity == draft.exact_identity
                and (bool(existing.translation) or existing.stage > 0)
            )
            if existing is not None and not keep_preview_text and not _template_translation_has_exact_tokens(existing, spec):
                normalized = _normalize_source_tag_placeholder(existing, spec, document)
                if normalized is not None:
                    before = existing
                    existing, slot_proof = normalized
                    migrations.append(
                        MigrationClassification(
                            "source-proven-tag-placeholder-normalization",
                            relative, spec.key, before.original,
                            json.dumps(
                                {"before": _row_record(before),
                                 "after": _row_record(existing), "slot": slot_proof},
                                ensure_ascii=False, sort_keys=True,
                            ),
                        )
                    )
            reuse_existing = (
                existing is not None
                and (keep_preview_text or _template_translation_has_exact_tokens(existing, spec))
            )
            if existing is not None and reuse_existing:
                generated.append(
                    replace(
                        draft, translation=existing.translation, stage=existing.stage,
                        context=_current_template_context_with_notes(draft.context, existing.context),
                    )
                )
                generation_evidence[spec.layout_id] = (
                    "existing-template-contextual-value-token"
                    if value_migration is not None
                    else "existing-template-static-bytes"
                )
                continue
            if existing is not None and (
                existing.translation != "" or existing.stage > 0
            ):
                raise ImportValidationError(
                    f"invalid template tokens: {existing.relative_path}::{existing.key}"
                )
            seed_translation, seed_stage, seed_reason = (
                ("", 0, None)
                if document is None
                else _seed_template_from_legacy(spec, document, active_by_pointer)
            )
            if seed_reason is not None:
                migrations.append(
                    MigrationClassification(
                        seed_reason,
                        relative,
                        spec.key,
                        spec.canonical_original,
                    )
                )
            seeded_row = replace(
                draft,
                translation=seed_translation,
                stage=seed_stage,
            )
            generated.append(seeded_row)
            if seed_reason is None:
                generation_evidence[spec.layout_id] = "seed-byte-exact"
        for spec, row in zip(specs, generated):
            layout_member_identities.setdefault(spec.layout_id, set()).add(row.exact_identity)
            template_member_identities.add(row.exact_identity)
            template_identity_by_layout[spec.layout_id] = row.exact_identity
        owned: list[TranslationRow] = []
        owned_assignments: list[
            tuple[TranslationRow, str, int | None, str]
        ] = []
        unowned: list[TranslationRow] = []
        for item in resolved_rows:
            # Source-only/review-only templates remain visible as review rows,
            # but cannot own legacy leaves.  Keeping those leaves unowned
            # avoids silently withdrawing text when no runtime layout exists.
            containing = tuple(
                spec
                for spec in specs
                # Review-only postpositive templates still own their fixed
                # carriers for translator presentation.  Publication policy
                # controls runtime layouts, but must not leave a literal such
                # as ``little girl`` as a standalone ParaTranz row beside its
                # ``⟦Article:01⟧ ... ⟦YouMet:02⟧`` skeleton.
                if (
                    template_spec_allows_publication(spec)
                    or spec.key.endswith(
                        (".__postpositive_template__", ".__body_template__")
                    )
                )
                and item.pointer.startswith(spec.source_pointer + "/")
            )
            if not containing:
                row = item.row
                branch_groups = branch_groups_by_leaf.get(row.exact_identity, set())
                if branch_groups:
                    context = _branch_publication_context(
                        _sanitize_template_context(row.context),
                        tuple(branch_groups),
                    )
                    row = replace(
                        row,
                        context=context,
                    )
                elif row.context is not None:
                    row = replace(row, context=_sanitize_template_context(row.context))
                unowned.append(row)
                continue
            row = item.row
            sanitized_context = _sanitize_template_context(row.context)
            slot = _slot_for_pointer(containing, item.pointer)
            if slot is None:
                context = _append_context(sanitized_context, "模板接管：静态连接文字")
            else:
                context = _replace_obsolete_value_slot_context(sanitized_context, slot)
                context = _append_context(
                    context, f"所属槽位：⟦{slot.name}:{slot.number:02d}⟧"
                )
            annotated = replace(
                    row,
                    context=(
                        _branch_publication_context(
                            context,
                            tuple(branch_groups_by_leaf.get(row.exact_identity, set())),
                        )
                        if branch_groups_by_leaf.get(row.exact_identity)
                        else context
                    ),
            )
            owned.append(annotated)
            owner = max(containing, key=lambda spec: len(spec.source_pointer))
            owner_slot = _slot_for_pointer((owner,), item.pointer)
            owned_assignments.append(
                (
                    annotated,
                    owner.layout_id,
                    None if owner_slot is None else owner_slot.number,
                    item.pointer,
                )
            )

        direct_by_layout: dict[str, list[tuple[TranslationRow, str]]] = {}
        for row, layout_id, slot_number, pointer in owned_assignments:
            if slot_number is None:
                direct_by_layout.setdefault(layout_id, []).append((row, pointer))

        # Body roots are presentation rows whose fixed prose belongs in the
        # source window skeleton.  Before the shared ownership plan runs,
        # materialize that skeleton from exact AST child pointers.  This is
        # deliberately a separate source projection: a body root may span a
        # condition or opaque BuildingBlock, and neither branch descendants
        # nor equal wording elsewhere is eligible for fixed absorption.
        generated_by_layout = {
            spec.layout_id: row for spec, row in zip(specs, generated)
        }
        body_replacements: dict[tuple[str, str, str], TranslationRow] = {}
        if document is not None:
            body_roots = tuple(
                generated_by_layout[spec.layout_id]
                for spec in specs
                if spec.layout_id in generated_by_layout
                and spec.key.endswith(".__body_template__")
            )
            if body_roots:
                body_plan, replacements, _removed = _body_fixed_ownership_for_route(
                    (*owned, *unowned),
                    body_roots,
                    document,
                    {
                        item.row.exact_identity: item.pointer
                        for item in resolved_rows
                    },
                )
                # ``body_plan`` is intentionally not appended here.  The
                # normal plan below is rerun against these replacements so
                # there is one ownership record per root and no duplicate
                # removal claims for the same AST occurrence.
                body_replacements.update(replacements)
                if body_replacements:
                    generated_by_layout = {
                        spec.layout_id: body_replacements.get(
                            row.exact_identity, row
                        )
                        for spec, row in zip(specs, generated)
                    }
                    generated = [
                        generated_by_layout[spec.layout_id]
                        for spec in specs
                    ]

        # One source-AST ownership plan is the removal authority for this
        # route.  It records every direct fixed occurrence, including roots
        # that are preserved or quarantined, so no local text/key heuristic
        # can silently delete a partial group.
        ownership = plan_from_assignments(
            specs,
            generated,
            owned_assignments,
            source_document=document,
            expected_fixed_pointers=(
                _expected_fixed_pointers(specs, document)
                if document is not None
                else None
            ),
        )
        fixed_literal_ownership_claims.extend(ownership.claims)
        removed_exact: set[tuple[str, str, str]] = set()

        generated_by_layout = {
            spec.layout_id: row for spec, row in zip(specs, generated)
        }
        template_layout_by_identity = {
            row.exact_identity: spec.layout_id
            for spec, row in zip(specs, generated)
        }
        for claim in ownership.absorbed:
            layout_id = template_layout_by_identity.get(claim.template)
            template_row = generated_by_layout.get(layout_id) if layout_id is not None else None
            if template_row is None:
                continue
            evidence = generation_evidence.get(
                layout_id, "selected-template-fixed-span"
            )
            rows_by_identity = {
                row.exact_identity: row
                for row, _pointer in direct_by_layout.get(layout_id, ())
            }
            for segment in claim.segments:
                row = rows_by_identity.get(segment.identity)
                if row is None:
                    # The plan can only authorize an identity that was
                    # source-resolved in this export.  Treat a stale segment
                    # as preserved instead of manufacturing a removal row.
                    continue
                removed_exact.add(row.exact_identity)
                removed_legacy_literals.append(
                    _removed_legacy_literal(row, template_row, evidence)
                )

        # Body templates have a stricter presentation contract than legacy
        # runtime templates: fixed prose is part of the root skeleton even
        # when the root is still stage-zero or the branch gate is unresolved.
        # The ownership planner conservatively labels those carriers
        # ``preserved`` in that state, but emitting them as separate rows is
        # exactly the translator-facing corruption we must prevent.  Migrate
        # any usable carrier translation into the root and retire the carrier;
        # an untranslated root still falls back to its source skeleton.
        for spec in specs:
            layout_id = spec.layout_id
            template_row = generated_by_layout.get(layout_id)
            if template_row is None or not template_row.key.endswith(".__body_template__"):
                continue
            rows_by_identity = {
                row.exact_identity: row
                for row, _pointer in direct_by_layout.get(layout_id, ())
            }
            carriers = list(rows_by_identity.values())
            key_parts = template_row.key.split(".")
            if len(key_parts) >= 5 and key_parts[0] == "s2" and key_parts[1] == "stitches" and key_parts[3] == "stitches":
                stem = ".".join((key_parts[2], key_parts[4]))
                carriers.extend(
                    row for row in body_review_by_stem.get((template_row.relative_path, stem), ())
                    if row.exact_identity not in rows_by_identity
                    and not row.key.endswith((".__body_template__", ".__postpositive_template__", ".__template__"))
                )
            # Unowned historical body rows are the common path for review
            # exports.  Recover fixed carriers by exact skeleton/stem; this
            # call uses the cached body index and does not scan other routes.
            carriers.extend(
                row for row in _legacy_fixed_carriers(
                    template_row, review_only_rows
                )
                if row.exact_identity not in rows_by_identity
            )
            if not carriers:
                continue
            usable = [row for row in carriers if _is_usable_literal_translation(row)]
            if usable:
                composed = template_row.translation or template_row.original
                for carrier in sorted(usable, key=lambda row: len(row.original), reverse=True):
                    if carrier.original:
                        composed = _replace_proven_literal(
                            composed, carrier.original, carrier.translation
                        )
                if composed != template_row.translation:
                    template_row = replace(
                        template_row,
                        translation=composed,
                        stage=max(template_row.stage, min(row.stage for row in usable)),
                    )
                    generated_by_layout[layout_id] = template_row
                    review_only_replacements[template_row.exact_identity] = template_row
            for carrier in carriers:
                if carrier.exact_identity in removed_exact:
                    continue
                removed_exact.add(carrier.exact_identity)
                removed_legacy_literals.append(
                    _removed_legacy_literal(
                        carrier, template_row, "body-template-fixed-carrier"
                    )
                )

        # The generated sequence, rather than the lookup map, is passed to the
        # physical writer below.  Publish migrated body roots back into that
        # sequence before filtering the retired fixed carriers.
        generated = [
            generated_by_layout.get(spec.layout_id, row)
            for spec, row in zip(specs, generated)
        ]

        # Legacy postpositive BuildingBlock rows have no source-pointer
        # metadata, so they cannot enter the AST ownership plan above.  They
        # are still safe to absorb when the carrier key is on the exact
        # branch path and its original text is a literal segment of the root
        # skeleton.  A carrier is retired only after the root itself has a
        # usable, token-complete translation; otherwise the carrier remains
        # translator-facing so its existing text cannot be lost.
        # A legacy BB carrier may already be source-resolved and therefore
        # live in ``owned`` rather than ``unowned``.  The exact path/skeleton
        # matcher below distinguishes fixed fragments from dynamic leaves;
        # omitting owned rows is what previously left the first S2 groups
        # split and caused translated fixed text to disappear from the root.
        legacy_carrier_rows = (*owned, *unowned, *review_only_rows)
        for spec, template_row in zip(specs, generated):
            if not spec.key.endswith(".__postpositive_template__"):
                continue
            # A generated postpositive root may still be an unmaterialized
            # source skeleton (stage zero, empty translation).  Retiring its
            # legacy carriers would discard any translated fixed prose they
            # still contain, so require both a usable root translation and an
            # exact, closed slot-token set before deleting carriers.
            if not (
                _is_usable_literal_translation(template_row)
                and _template_translation_has_exact_tokens(template_row, spec)
            ):
                continue
            for carrier in _legacy_fixed_carriers(template_row, legacy_carrier_rows):
                if carrier.exact_identity in removed_exact:
                    continue
                removed_exact.add(carrier.exact_identity)
                removed_legacy_literals.append(
                    _removed_legacy_literal(
                        carrier, template_row, "legacy-postpositive-fixed-carrier"
                    )
                )

        # Roots retained from an earlier export may have no current source
        # spec at all (the unpacked source tree can legitimately omit an old
        # BuildingBlock definition).  Apply the same strict carrier check to
        # those existing postpositive roots so regeneration does not preserve
        # a known fixed row merely because the source adapter cannot rediscover
        # the historical definition.
        for template_row in input_snapshot.rows:
            if not template_row.key.endswith(".__postpositive_template__"):
                continue
            carried = _legacy_fixed_carriers(template_row, legacy_carrier_rows)
            if not carried:
                continue
            valid_root = (
                template_row.stage > 0
                and Counter(_TEMPLATE_TOKEN.findall(template_row.translation))
                == Counter(_TEMPLATE_TOKEN.findall(template_row.original))
            )
            if not valid_root:
                # A legacy root can be an untranslated token skeleton.  Fold
                # every exactly-proven carrier that has a usable translation
                # into its static segment before retiring the carrier.  A
                # missing carrier translation leaves the source literal in the
                # root, which is lossless and still keeps the fixed structure
                # in the translator-facing template row.
                replacements = {
                    carrier.original: carrier
                    for carrier in carried
                    if _is_usable_literal_translation(carrier)
                    and carrier.original
                }
                composed = template_row.original
                # Carriers may omit surrounding markup/whitespace (for
                # example ``You feel `` inside ``<br><br>You feel ``), so
                # replace their exact proven literal wherever it occurs in the
                # root skeleton.  Dynamic alternatives never enter
                # ``carried`` because their normalized skeleton is not a
                # substring of the root fixed text.
                for literal, carrier in sorted(
                    replacements.items(), key=lambda item: len(item[0]), reverse=True
                ):
                    if literal in composed:
                        composed = _replace_proven_literal(
                            composed, literal, carrier.translation
                        )
                if composed != template_row.original:
                    translated_carriers = [
                        carrier for carrier in carried if _is_usable_literal_translation(carrier)
                    ]
                    template_row = replace(
                        template_row,
                        translation=composed,
                        stage=min(carrier.stage for carrier in translated_carriers),
                    )
                    review_only_replacements[template_row.exact_identity] = template_row
            # A previously translated root can still contain an English fixed
            # prefix when an earlier export absorbed only the trailing
            # carrier.  Patch every exact carrier literal that is still
            # present in the current root translation, without touching slot
            # tokens or already translated text.
            if carried and template_row.translation:
                composed_translation = template_row.translation
                for carrier in sorted(
                    (item for item in carried if _is_usable_literal_translation(item) and item.original),
                    key=lambda item: len(item.original), reverse=True,
                ):
                    if carrier.original in composed_translation:
                        composed_translation = _replace_proven_literal(
                            composed_translation,
                            carrier.original,
                            carrier.translation,
                        )
                if composed_translation != template_row.translation:
                    template_row = replace(template_row, translation=composed_translation)
                    review_only_replacements[template_row.exact_identity] = template_row

            for carrier in carried:
                if carrier.exact_identity in removed_exact:
                    continue
                removed_exact.add(carrier.exact_identity)
                removed_legacy_literals.append(
                    _removed_legacy_literal(
                        carrier, template_row, "legacy-postpositive-fixed-carrier"
                    )
                )

        if removed_exact:
            owned_assignments = [
                assignment
                for assignment in owned_assignments
                if assignment[0].exact_identity not in removed_exact
            ]
            # Legacy carriers were not source-resolved and therefore live in
            # ``unowned``.  Remove them from the translator-facing stream at
            # the same final gate as pointer-proven fixed assignments.
            unowned = [
                row for row in unowned if row.exact_identity not in removed_exact
            ]

        for row, layout_id, slot_number, _ in owned_assignments:
            # Direct glue is represented by the template row itself.  It has no
            # runtime capture and therefore cannot keep a group draft after the
            # template translation is approved; only slot-backed rows are part
            # of the stage-closure proof shared with the compiler.
            if slot_number is not None:
                layout_member_identities.setdefault(layout_id, set()).add(row.exact_identity)

        stale_templates: list[TranslationRow] = []
        if document_spec is not None:
            migrations.extend(
                _cross_slot_findings(
                    relative,
                    specs,
                    documents[document_spec.id],
                    active_by_pointer,
                )
            )
        stale_templates = [
            row
            for row in input_snapshot.rows
            if row.relative_path == relative
            and row.key.endswith(".__template__")
            and not _is_branch_flush_template_key(row.key)
            and row.exact_identity not in review_only_identities
            and row.exact_identity
            not in {
                (item.relative_path, item.key, item.canonical_original)
                for item in specs
            }
            and row.exact_identity not in migrated_template_old_identities
        ]
        if stale_templates:
            if not allow_unresolved_templates:
                raise ImportValidationError(f"stale template sentinel in {relative}: {stale_templates[0].key}")
            for row in stale_templates:
                warning = (
                    "审阅警告：unresolved stale template retained as review-only; "
                    "no runtime owner proven"
                )
                retained = replace(
                    row,
                    context=_append_context(_sanitize_template_context(row.context), warning),
                )
                unresolved_stale_templates_by_relative.setdefault(relative, []).append(
                    retained
                )
                migrations.append(
                    MigrationClassification(
                        "unresolved-stale-template",
                        row.relative_path,
                        row.key,
                        row.original,
                        "retained as review-only; no runtime owner proven",
                    )
                )
        relative_branch_rows = branch_rows_by_relative.get(relative, [])
        if relative in body_sequence_by_relative:
            # Review-only roots are fed through the same ordering seam as
            # ordinary rows.  Their exact sequence has already been bound to
            # the current source graph; keeping them here prevents the later
            # review-only insertion pass from reordering them.
            unowned.extend(
                row
                for row in review_only_rows
                if row.relative_path == relative
                and row.key.endswith(_BODY_TEMPLATE_SUFFIXES)
                and row.exact_identity not in removed_exact
            )
        relative_row_source_ordinals = {
            item.row.exact_identity: item.source_ordinal
            for item in resolved_rows
        }
        if body_sequence_by_relative.get(relative):
            body_template_identities = {
                (spec.relative_path, spec.key, spec.canonical_original)
                for spec in specs
                if spec.key.endswith(_BODY_TEMPLATE_SUFFIXES)
            }
            review_body_by_identity = {
                row.exact_identity: row
                for row in review_only_rows
                if row.relative_path == relative
                and row.key.endswith(_BODY_TEMPLATE_SUFFIXES)
            }
            for identity in body_sequence_by_relative[relative][0]:
                if (
                    identity in relative_row_source_ordinals
                    or identity in body_template_identities
                ):
                    continue
                review_row = review_body_by_identity.get(identity)
                source_window = (
                    _body_root_source_window(review_row)
                    if review_row is not None
                    else None
                )
                if source_window is None:
                    raise ImportValidationError(
                        "body physical sequence proof missing: source ordinal"
                    )
                owner, pointer, window, _execution = source_window
                route_document = (
                    body_review_documents.get(owner)
                    if body_review_documents is not None
                    else None
                )
                if route_document is None and relative in relative_specs:
                    route_document = documents.get(relative_specs[relative].id)
                ordinal = (
                    _source_window_ordinal_or_none(route_document, pointer, window)
                    if route_document is not None
                    else None
                )
                if ordinal is None:
                    raise ImportValidationError(
                        "body physical sequence proof missing: source ordinal"
                    )
                relative_row_source_ordinals[identity] = ordinal
        relative_layout_source_ordinals = {
            spec.layout_id: _source_occurrence_ordinal_or_none(
                documents[relative_specs[relative].id], spec.source_pointer
            )
            for spec in specs
        }
        relative_branch_source_ordinals: dict[
            tuple[str, str, str], tuple[int, ...] | None
        ] = {}
        if relative_branch_rows and document_spec is not None:
            # Branch rows are synthetic and therefore have no source pointer
            # of their own.  Bind each one to the exact current AST window
            # that produced its identity.  The joined story document is the
            # preferred source; the route document is an equivalent fallback
            # for callers supplying a synthetic audit in tests.
            route_document = documents.get(document_spec.id)
            for window, branch_row in zip(physical_branch_audit.accepted, branch_rows):
                if branch_row.relative_path != relative:
                    continue
                branch_document = (
                    story_documents.get(window.document)
                    if story_documents is not None
                    else None
                ) or route_document
                relative_branch_source_ordinals[branch_row.exact_identity] = (
                    _source_window_ordinal_or_none(
                        branch_document, window.source_pointer, window.window
                    )
                    if branch_document is not None
                    else None
                )
        # Historical postpositive roots are often present in the review-only
        # input snapshot while the current generated row is built separately.
        # Apply any fixed-literal translation migration to that generated row
        # before physical ordering/writing; recording it only in the review
        # replacement map loses Chinese text from the actual upload file.
        generated = [
            review_only_replacements.get(row.exact_identity, row)
            for row in generated
        ]
        body_sequence = body_sequence_by_relative.get(relative)
        body_sequence_kwargs = {}
        if body_sequence is not None:
            body_sequence_kwargs = {
                "body_physical_sequence": body_sequence[0],
                "body_sequence_components": body_sequence[1],
            }
        (
            output_rows[relative],
            relative_ordering_audits,
            relative_ordering_residuals,
        ) = _order_export_rows(
            specs,
            generated,
            owned_assignments,
            unowned,
            relative_branch_rows,
            branch_members_by_template,
            relative_row_source_ordinals,
            relative_layout_source_ordinals,
            relative_branch_source_ordinals,
            body_provenance=row_provenance,
            source_pointers={item.row.exact_identity: item.pointer for item in resolved_rows},
            row_provenance_out=row_provenance,
            **body_sequence_kwargs,
        )
        ordering_audits.extend(relative_ordering_audits)
        ordering_residuals.extend(relative_ordering_residuals)

    # Review-only rows are source presentation roots, so they must re-enter
    # each route at their exact source window before the runtime members that
    # follow that window.  A tail append loses the parent/child ownership shape
    # and makes historical carriers appear as independent rows.
    review_rows_by_relative: dict[str, list[TranslationRow]] = {}
    for row in review_only_rows:
        if any(
            row.relative_path == removed.relative_path
            and row.key == removed.key
            and row.original == removed.original
            for removed in removed_legacy_literals
        ):
            continue
        review_rows_by_relative.setdefault(row.relative_path, []).append(
            replace(
                review_only_replacements.get(row.exact_identity, row),
                context=sanitize_context(row.context),
            )
        )
    review_documents: dict[str, object] = {}
    if body_review_documents is not None:
        review_documents.update(body_review_documents)
    for document_id, document in documents.items():
        review_documents.setdefault(_canonical_render_document_id(document_id), document)
    for relative, review_rows in review_rows_by_relative.items():
        # Explicit non-body review identities are retained for legacy callers;
        # body/postpositive roots below are the rows whose physical position
        # carries source ownership semantics.
        ordinary_review_rows = [
            row
            for row in review_rows
            if not row.key.endswith((".__body_template__", ".__postpositive_template__"))
        ]
        anchored_review_rows = [
            row
            for row in review_rows
            if row.key.endswith((".__body_template__", ".__postpositive_template__"))
        ]
        if ordinary_review_rows:
            route_rows, remaining = _insert_building_block_review_roots(
                output_rows.setdefault(relative, []), ordinary_review_rows
            )
            output_rows[relative] = route_rows
            output_rows[relative].extend(remaining)
        if not anchored_review_rows:
            continue
        if relative in body_sequence_by_relative:
            # Already emitted by _order_export_rows from the bound source
            # sequence; a second insertion would reorder or duplicate roots.
            continue
        raise ImportValidationError(
            "body physical sequence proof missing: closed sequence"
        )

    # Ordinary unresolved stale templates have no trustworthy source anchor.
    # Append them after the proven route sequence so current source order is
    # unchanged, while preserving each row's exact identity and translation.
    for relative, stale_rows in unresolved_stale_templates_by_relative.items():
        route_rows, remaining = _insert_building_block_review_roots(
            output_rows.setdefault(relative, []), stale_rows
        )
        output_rows[relative] = route_rows
        output_rows[relative].extend(remaining)

    # Final per-route body closure for roots retained only by review snapshots.
    # The source-AST projection below is the sole body fixed-literal authority.
    # Build the exact ordinary-row pointer map once; no body path is inferred
    # from wording or from a shared key prefix.
    source_pointer_by_identity = {
        item.row.exact_identity: item.pointer for item in resolved
    }
    for relative, route_rows in list(output_rows.items()):
        roots = [row for row in route_rows if row.key.endswith(".__body_template__")]
        if not roots:
            continue
        route_documents: dict[str, object] = {}
        for root in roots:
            identity = _body_root_source_window(root)
            if identity is None:
                continue
            owner, _pointer, _window, _execution = identity
            document = None
            if body_review_documents is not None:
                document = body_review_documents.get(owner)
            if document is None:
                for document_id, candidate in documents.items():
                    if _canonical_render_document_id(document_id) == owner:
                        document = candidate
                        break
            if document is not None:
                route_documents[owner] = document
        for owner, document in route_documents.items():
            owner_roots = tuple(
                root
                for root in roots
                if (
                    (identity := _body_root_source_window(root)) is not None
                    and identity[0] == owner
                )
            )
            if not owner_roots:
                continue
            # Review-only body carriers from older snapshots have no exact
            # row pointer metadata and therefore remain unresolved.  A root's
            # source window is proof of the root occurrence only; it cannot
            # bind or retire independently emitted legacy rows.
            source_retirements: dict[tuple[str, str, str], Mapping[str, object]] = {}
            plan, replacements, removed = _body_fixed_ownership_for_route(
                route_rows,
                owner_roots,
                document,
                source_pointer_by_identity,
                source_author_snapshot=source_author_snapshot,
                source_review_sequence=body_sequence_by_relative.get(relative, ((), ()))[0],
                source_review_document_sha256=hashlib.sha256(json.dumps(
                    document, ensure_ascii=False, sort_keys=True, separators=(",", ":"),
                    allow_nan=False).encode("utf-8")).hexdigest(),
                source_retirements_out=source_retirements,
                document_digest_cache=document_digest_cache,
            )
            # Body roots are review rows and therefore do not participate in
            # the ordinary runtime ownership plan.  Keep this exact plan in
            # the result-level audit, while this closure applies only the
            # source-proven replacements/removals to the output stream.
            fixed_literal_ownership_claims.extend(plan.claims)
            route_by_exact = {row.exact_identity: row for row in route_rows}
            already_archived = {(row.relative_path, row.key, row.original) for row in removed_legacy_literals}
            for claim in plan.claims:
                if claim.disposition != "absorbed":
                    continue
                target = replacements.get(claim.template, route_by_exact[claim.template])
                for segment in claim.segments:
                    if segment.identity in removed and segment.identity not in already_archived:
                        removed_legacy_literals.append(_removed_legacy_literal(
                            route_by_exact[segment.identity], target,
                            json.dumps(source_retirements[claim.template], ensure_ascii=False, sort_keys=True)
                            if claim.template in source_retirements else "body-template-exact-ast-fixed-span",
                        ))
                        already_archived.add(segment.identity)
            if replacements:
                output_rows[relative] = [
                    replacements.get(row.exact_identity, row)
                    for row in output_rows[relative]
                ]
            if removed:
                output_rows[relative] = [
                    row
                    for row in output_rows[relative]
                    if row.exact_identity not in removed
                ]

    for relative, rows in list(output_rows.items()):
        if relative in catalog_passthrough_by_relative:
            continue
        output_rows[relative] = _refresh_source_template_contexts(
            rows,
            templates_by_relative.get(relative, ()),
            {row.exact_identity: row_provenance[row.exact_identity]
             if row.exact_identity in row_provenance else RowProvenance(
                 source_pointer=source_pointer_by_identity.get(row.exact_identity))
             for row in rows},
        )

    # The route drafts precede review-root insertion, exact fixed-literal
    # absorption above.  Their physical
    # row numbers are not publication positions.  Rebind every surviving
    # audit reference by exact identity to the same final stream we write;
    # only source-proven absorbed literals may disappear from its members.
    final_ordered_rows = {
        row.exact_identity: (number, row)
        for rows in output_rows.values()
        for number, row in enumerate(rows, start=1)
    }
    absorbed_identities = {
        (row.relative_path, row.key, row.original)
        for row in removed_legacy_literals
    }

    def final_audit_row(identity: tuple[str, str, str]) -> tuple[int, TranslationRow]:
        try:
            return final_ordered_rows[identity]
        except KeyError as exc:
            raise ImportValidationError(
                f"ordering audit identity is missing from final output: {identity!r}"
            ) from exc

    final_ordering_audits: list[OrderingAuditRecord] = []
    for audit in ordering_audits:
        number, row = final_audit_row((audit.relative_path, audit.key, audit.original))
        members: list[OrderingAuditMember] = []
        for member in audit.direct_members:
            identity = (member.relative_path, member.key, member.original)
            if identity not in final_ordered_rows and identity in absorbed_identities:
                continue
            member_number, _ = final_audit_row(identity)
            members.append(replace(member, row_number=member_number))
        final_ordering_audits.append(replace(
            audit, row_number=number, translation=row.translation, stage=row.stage,
            direct_members=tuple(members),
        ))
    ordering_audits = final_ordering_audits
    ordering_residuals = [
        replace(residual, row_number=final_audit_row(identity)[0])
        for residual in ordering_residuals
        if (identity := (residual.relative_path, residual.key, residual.original))
        in final_ordered_rows or identity not in absorbed_identities
    ]

    # Freeze the same source-AST plan that drove legacy-row absorption.  The
    # root-only contract is checked against the complete in-memory result
    # before the first output file is opened, so a future exporter change
    # cannot silently reintroduce a fixed row beside its owning root.
    fixed_literal_ownership = FixedLiteralOwnershipPlan(
        tuple(
            sorted(
                fixed_literal_ownership_claims,
                key=lambda claim: claim.template,
            )
        )
    )
    validate_no_template_fixed_literal_rows(
        tuple(row for rows in output_rows.values() for row in rows),
        fixed_literal_ownership,
    )

    ordering_physical_verified = False
    if write_output:
        for relative, rows in output_rows.items():
            path = output_root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(
                json.dumps([_row_record(row) for row in rows], ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8", newline="\n",
            )
        _verify_physical_ordering(output_root, output_rows)
        ordering_physical_verified = True
        output_snapshot = _translation_snapshot(
            output_root,
            allowlist=effective_translation_paths,
            allow_published_whitespace=True,
        )
        if output_snapshot.relative_paths != effective_translation_paths:
            output_snapshot = TranslationSnapshot(
                output_snapshot.rows,
                effective_translation_paths,
                _snapshot_digest(output_snapshot.rows, effective_translation_paths),
            )
    else:
        output_rows_flat = tuple(sorted(
            (row for rows in output_rows.values() for row in rows),
            key=lambda row: row.exact_identity,
        ))
        output_snapshot = TranslationSnapshot(
            output_rows_flat,
            input_snapshot.relative_paths,
            _snapshot_digest(output_rows_flat, input_snapshot.relative_paths),
        )
    output_rows_by_identity = {
        row.exact_identity: row for row in output_snapshot.rows
    }
    row_provenance = {
        identity: replace(proof, members=tuple(sorted(
            (member for member in proof.members if member in final_ordered_rows),
            key=lambda member: final_ordered_rows[member][0],
        )))
        for identity, proof in row_provenance.items()
        if identity in output_rows_by_identity
    }
    for identity, pointer in source_pointer_by_identity.items():
        if identity in output_rows_by_identity:
            row_provenance.setdefault(identity, RowProvenance(source_pointer=pointer))
    routes, source_documents, selected_by_route = _render_inventory_inputs(
        relative_specs=relative_specs,
        documents=documents,
        templates_by_relative=templates_by_relative,
        relative_paths=input_snapshot.relative_paths,
    )
    group_members: dict[str, set[tuple[str, str, str]]] = {}
    group_templates: dict[str, set[tuple[str, str, str]]] = {}
    for layout_id, spec in specs_by_layout.items():
        group = _root_layout_id(spec, specs_by_layout)
        group_members.setdefault(group, set()).update(
            layout_member_identities.get(layout_id, set())
        )
        template_identity = template_identity_by_layout.get(layout_id)
        if template_identity is not None:
            group_templates.setdefault(group, set()).add(template_identity)

    layout_publications: list[LayoutPublication] = []
    for layout_id, spec in sorted(specs_by_layout.items()):
        if not template_spec_allows_publication(spec):
            # Dynamic-only and opaque source-only specs are review evidence,
            # never runtime publication candidates, regardless of stage or
            # backend evidence.
            continue
        group = _root_layout_id(spec, specs_by_layout)
        root_template = template_identity_by_layout[group]
        members = tuple(
            output_rows_by_identity[identity]
            for identity in sorted(group_members.get(group, set()))
            if identity in output_rows_by_identity
        )
        data_status, data_reason = _publication_status(
            members,
            root_template=root_template,
            template_members=frozenset(group_templates.get(group, set())),
            preview_templates=preview_templates,
        )
        source = relative_specs[spec.relative_path]
        layout_publications.append(
            LayoutPublication(
                layout_id=layout_id,
                publication_group=group,
                data_status=data_status,
                data_reason=data_reason,
                emitted=False,
                document_id=_canonical_render_document_id(source.id),
                source_pointer=spec.source_pointer,
                backend_evidence=backend_evidence_for_layout(
                    "concat-v2", _canonical_render_document_id(source.id),
                    spec.source_pointer, spec.source_fingerprint,
                    spec if preview_templates else None,
                ),
            )
        )

    for window, branch_row in zip(physical_branch_audit.accepted, branch_rows):
        members = [output_rows_by_identity[branch_row.exact_identity]]
        for _, _, identity in branch_members_by_template.get(branch_row.exact_identity, ()):
            member = output_rows_by_identity.get(identity)
            if member is not None:
                members.append(member)
        data_status, data_reason = _publication_status(
            tuple(members),
            root_template=branch_row.exact_identity,
            template_members=frozenset((branch_row.exact_identity,)),
            preview_templates=preview_templates,
        )
        if branch_row.exact_identity in branch_review_only_identities:
            data_status, data_reason = "draft", "branch-leaf-absorbed-review-only"
        layout_id = branch_flush_layout_id(window)
        layout_publications.append(
            LayoutPublication(
                layout_id=layout_id,
                publication_group=layout_id,
                data_status=data_status,
                data_reason=data_reason,
                emitted=False,
                document_id=window.document,
                source_pointer=window.source_pointer,
                window=window.window,
                runtime_probe_status="probe-required",
                backend_evidence=backend_evidence_for_layout(
                    "branch-flush-v1", window.document, window.source_pointer,
                    window.source_fingerprint,
                ),
            )
        )
    publication_by_layout = {item.layout_id: item for item in layout_publications}
    if len(publication_by_layout) != len(layout_publications):
        raise ImportValidationError("duplicate layout publication")
    priority_candidates: list[PriorityCandidate] = []
    selected_by_relative = {
        relative: {spec.source_pointer: spec for spec in specs}
        for relative, specs in templates_by_relative.items()
    }
    safe_by_relative = {
        relative: {spec.source_pointer: spec for spec in specs}
        for relative, specs in discovered_by_relative.items()
    }
    for relative in sorted(priority_by_relative):
        selected_specs = selected_by_relative.get(relative, {})
        safe_specs = safe_by_relative.get(relative, {})
        by_layout = {
            spec.layout_id: spec for spec in templates_by_relative.get(relative, ())
        }
        for pointer, dynamic_count, matched_terms in priority_by_relative[relative]:
            selected_spec = selected_specs.get(pointer)
            if selected_spec is None:
                priority_candidates.append(
                    PriorityCandidate(
                        relative,
                        pointer,
                        matched_terms,
                        dynamic_count,
                        exclusion_reason=(
                            "not-exported-without-legacy-leaf-target"
                            if pointer in safe_specs
                            else "excluded-by-template-safety-boundary"
                        ),
                    )
                )
                continue
            row = output_rows_by_identity[
                (
                    relative,
                    selected_spec.key,
                    selected_spec.canonical_original,
                )
            ]
            priority_candidates.append(
                PriorityCandidate(
                    relative,
                    pointer,
                    matched_terms,
                    dynamic_count,
                    key=selected_spec.key,
                    original=selected_spec.canonical_original,
                    layout_id=selected_spec.layout_id,
                    publication_group=_root_layout_id(selected_spec, by_layout),
                    stage=row.stage,
                )
            )
    discovered_by_route, inventory_owner_decisions = _render_inventory_discovered_inputs(
        relative_specs=relative_specs,
        discovered_by_relative=discovered_by_relative,
        templates_by_relative=templates_by_relative,
        relative_paths=input_snapshot.relative_paths,
    )
    if body_review_documents is not None:
        for document_id in ("s1", "s2"):
            if (
                document_id in source_documents
                and body_review_documents.get(document_id) != source_documents[document_id]
            ):
                raise ImportValidationError(
                    f"branch-flush story document differs from export source: {document_id}"
                )
    render_inventory_inputs = RenderInventoryInputs(
        routes=routes,
        source_documents=source_documents,
        template_specs=selected_by_route,
        branch_audit=branch_audit,
        discovered_template_specs=discovered_by_route,
        owner_decisions=inventory_owner_decisions,
        layout_publications=publication_by_layout,
    )
    render_inventory = build_final_render_inventory(
        render_inventory_inputs, emitted_layouts=None
    )
    return TemplateExportResult(
        input_snapshot=original_input_snapshot,
        output_snapshot=output_snapshot,
        template_specs=tuple(all_specs),
        migrations=tuple(
            sorted(
                migrations,
                key=lambda item: (item.kind, item.relative_path, item.key, item.original),
            )
        ),
        priority_candidates=tuple(priority_candidates),
        active_leaf_targets=active_leaf_targets,
        shadowed_aliases=shadowed_aliases,
        render_inventory=render_inventory,
        layout_publications=tuple(sorted(layout_publications, key=lambda item: item.layout_id)),
        branch_flush_rows=branch_rows,
        branch_review_projections=MappingProxyType(canonical_branch_projections),
        render_inventory_inputs=render_inventory_inputs,
        removed_legacy_literals=tuple(
            sorted(
                removed_legacy_literals,
                key=lambda item: (item.relative_path, item.key, item.original),
            )
        ),
        ordering_audits=tuple(
            sorted(
                ordering_audits,
                key=lambda audit: (audit.relative_path, audit.row_number),
            )
        ),
        ordering_residuals=tuple(
            sorted(
                ordering_residuals,
                key=lambda residual: (residual.relative_path, residual.row_number),
            )
        ),
        ordering_physical_verified=ordering_physical_verified,
        review_only_rows=tuple(row for row in output_snapshot.rows
            if row.exact_identity in review_only_identities
            or row.key.endswith((".__body_template__", ".__postpositive_template__"))),
        body_sequence_by_relative=MappingProxyType(
            {
                relative: (tuple(physical), tuple(tuple(component) for component in components))
                for relative, (physical, components)
                in body_sequence_by_relative.items()
            }
        ),
        fixed_literal_ownership=fixed_literal_ownership,
        physical_rows=tuple(row for rows in output_rows.values() for row in rows),
        row_provenance=MappingProxyType(row_provenance),
        source_documents_by_route=MappingProxyType({
            route: documents[spec.id] for route, spec in relative_specs.items()
        }),
        author_frames=MappingProxyType(author_frames),
    )


def build_template_export_inputs(
    translations_root: Path,
    source_root: Path,
    *,
    branch_audit: BranchFlushAudit | None = None,
    frozen_inventory: Mapping[str, object] | None = None,
    story_documents: Mapping[str, object] | None = None,
    review_only_entries: Sequence[Mapping[str, object]] = (),
    allow_unresolved_templates: bool = False,
    preview_templates: bool = False,
) -> TemplateExportResult:
    """Build authoritative export/compiler inputs without writing an output snapshot."""

    return export_template_snapshot(
        translations_root,
        source_root,
        source_root.parent / ".template-export-in-memory",
        branch_audit=branch_audit,
        frozen_inventory=frozen_inventory,
        story_documents=story_documents,
        review_only_entries=review_only_entries,
        allow_unresolved_templates=allow_unresolved_templates,
        preview_templates=preview_templates,
        write_output=False,
    )


__all__ = (
    "AUTHORITATIVE_TRANSLATION_PATHS",
    "BranchParentContract",
    "BranchScaffoldMigration",
    "build_branch_parent_contract",
    "build_final_render_inventory",
    "build_template_export_inputs",
    "branch_flush_layout_id",
    "branch_flush_leaf_bindings",
    "branch_flush_template_key",
    "branch_flush_template_original",
    "MigrationClassification",
    "OrderingAuditMember",
    "OrderingAuditRecord",
    "OrderingResidualRecord",
    "RemovedLegacyLiteral",
    "PriorityCandidate",
    "RenderInventoryInputs",
    "TemplateExportResult",
    "TranslationSnapshot",
    "export_template_snapshot",
    "render_branch_flush_template_rows",
    "load_translation_snapshot",
    "plan_branch_scaffold_migration",
)


@dataclass(frozen=True)
class BranchParentContract:
    """Complete review skeleton beside, never replacing, the v1 runtime ABI."""

    window: BranchFlushWindow
    parent: BodyTemplateCandidate
    children: tuple[BodyTemplateCandidate, ...]

    def to_record(self) -> dict[str, object]:
        return {
            "parent": asdict(self.parent),
            "children": [asdict(child) for child in self.children],
            "runtime_contract": "branch-flush-v1-unchanged",
            "runtime_publication_claim": False,
        }


def build_branch_parent_contract(
    window: BranchFlushWindow,
    joined_documents: Mapping[str, object],
    source_tree_sha256: str,
) -> BranchParentContract:
    """Produce one fixed/direct-slot parent and its exact nested review owners.

    Only source structure is visited. Literal-only alternatives stay in the
    v1 capture evidence. A branch's terminal divert is excluded from its child
    render window. The conditional producer remains the sole implementation of
    slot names and candidate keys.
    """
    from .conditional_body_coverage import _candidate, _classify_source, _condition_node, _slot_payload
    from .static_body_coverage import _execution_path

    if not isinstance(joined_documents, Mapping):
        raise ImportValidationError("branch parent joined documents are invalid")
    document = joined_documents.get(window.document) if isinstance(window, BranchFlushWindow) else None
    current = reprove_branch_flush_window(window, document)
    if (not isinstance(source_tree_sha256, str)
            or not re.fullmatch(r"[0-9a-f]{64}", source_tree_sha256)
            or source_tree_sha256 == "0" * 64):
        raise ImportValidationError("branch parent source tree hash must be an explicit 64-hex digest")
    descendants: list[BodyTemplateCandidate] = []

    def build(pointer: str, span: tuple[int, int]) -> BodyTemplateCandidate | None:
        source = resolve_pointer(document, pointer)
        if not isinstance(source, list):
            raise ImportValidationError("branch parent source pointer does not address a list")
        source_window = source[span[0]:span[1]]
        identity = BodyWindowIdentity(current.document, pointer, span, _execution_path(document, pointer))
        child_ids: list[BodyWindowIdentity] = []
        for index, node in enumerate(source_window, span[0]):
            if not _condition_node(node):
                continue
            for label in ("then", "otherwise"):
                branch = node.get(label)
                if not isinstance(branch, list) or not branch:
                    continue
                end = len(branch)
                if isinstance(branch[-1], Mapping) and set(branch[-1]) == {"divert"}:
                    end -= 1
                if not end:
                    continue
                branch_pointer = child_pointer(child_pointer(pointer, index), label)
                # Literal-only windows retain their source pointers and terminal captures.
                _, slots = _slot_payload(branch[:end], branch_pointer, 0)
                if not slots:
                    continue
                child = build(branch_pointer, (0, end))
                assert child is not None
                child_ids.append(child.identity)
                descendants.append(child)
        category = _classify_source(source_window, document, identity)[0]
        return _candidate(identity, current.document, category, source_window,
                          source_tree_sha256, tuple(child_ids))

    parent = build(current.source_pointer, current.window)
    if parent is None:
        raise ImportValidationError("branch complete parent has no direct dynamic slot")
    return BranchParentContract(current, parent, tuple(descendants))


@dataclass(frozen=True)
class BranchScaffoldMigration:
    contract: BranchParentContract
    replacement_draft: TranslationRow
    archive: Mapping[str, object]


def plan_branch_scaffold_migration(
    window: BranchFlushWindow,
    joined_documents: Mapping[str, object],
    source_tree_sha256: str,
    scaffold: TranslationRow,
    leaf_rows: Mapping[tuple[str, str], TranslationRow],
    *,
    absorbed_leaf_owners: Mapping[tuple[str, str], TranslationRow] | None = None,
    legacy_branch_captures: Sequence[Mapping[str, object]] | None = None,
) -> BranchScaffoldMigration:
    """Plan a lossless, source-only replacement of an un-authored v1 scaffold.

    This is intentionally not an exporter or an in-place input migration. The
    caller must admit the complete candidate, emit one parent, and persist the
    returned archive before retiring the old exact identity. Authored Chinese,
    reordered scaffolds and partial token edits are outside this narrow rule.
    """
    from packages.packager.branch_bindings import _branch_captures

    contract = build_branch_parent_contract(window, joined_documents, source_tree_sha256)
    expected = (_BRANCH_FLUSH_FILES[window.document], branch_flush_template_key(window),
                branch_flush_template_original(window))
    if not isinstance(scaffold, TranslationRow) or scaffold.exact_identity != expected:
        raise ImportValidationError("branch migration scaffold exact identity differs from current source")
    if scaffold.translation != scaffold.original:
        raise ImportValidationError("branch migration requires an unchanged English scaffold")
    if not isinstance(leaf_rows, Mapping):
        raise ImportValidationError("branch migration leaf index is invalid")
    absorbed = absorbed_leaf_owners or {}
    bindings = branch_flush_leaf_bindings(window)
    missing = {(window.document, binding.path) for binding in bindings
               if binding.kind == "slot" and (window.document, binding.path) not in leaf_rows}
    owners = {owner.exact_identity: owner for identity, owner in absorbed.items() if identity in missing}
    proven = _branch_flush_absorbed_leaf_owners(
        BranchFlushAudit((window,), ()), leaf_rows, tuple(owners.values()), joined_documents
    )
    if set(proven) != missing or any(proven[key] != absorbed.get(key) for key in missing):
        raise ImportValidationError("branch migration absorbed owner differs from current source")
    # Reuse the existing exact context validator, including route/sentinel and
    # absorbed-owner AST proof. Keep the old context verbatim in the archive.
    _branch_flush_provenance_context(
        window, bindings, leaf_rows, absorbed, joined_documents, "", scaffold
    )
    captures = _branch_captures(window)
    if legacy_branch_captures is not None and list(legacy_branch_captures) != captures:
        raise ImportValidationError("branch migration captures differ from current v1 contract")
    preserved = []
    seen_leaf_identities: set[tuple[str, str, str]] = set()
    for binding in bindings:
        if binding.kind != "slot":
            continue
        identity = (window.document, binding.path)
        row = leaf_rows.get(identity)
        if row is None:
            row = absorbed[identity]
            carrier_kind = "existing-complete-child-owner"
        else:
            carrier_kind = "exact-leaf"
            if row.exact_identity in seen_leaf_identities:
                raise ImportValidationError("branch migration reuses one leaf for distinct source occurrences")
            seen_leaf_identities.add(row.exact_identity)
        preserved.append({
            "source_pointer": binding.path, "branch": binding.branch,
            "legacy_token": binding.token, "carrier_kind": carrier_kind,
            "row": asdict(row),
        })
    candidate = contract.parent
    # The real route is the source-bound translation route, not the producer's
    # placeholder body.json route. Export integration can seed fixed Chinese
    # through its normal AST-proven path, but never inherit this scaffold stage.
    contract = replace(contract, parent=replace(candidate, relative_path=scaffold.relative_path))
    draft = TranslationRow(scaffold.relative_path, candidate.key, candidate.original, "", 0)
    archive: dict[str, object] = {
        "schema": "branch-scaffold-migration-v1",
        "reason": "unchanged-English-leaf-scaffold-to-complete-review-parent",
        "old_scaffold": asdict(scaffold),
        "replacement_identity": list(draft.exact_identity),
        "source_identity": canonical_identity_record(candidate.identity),
        "source_fingerprint": candidate.source_fingerprint,
        "window_sha256": candidate.window_sha256,
        "source_tree_sha256": candidate.source_tree_sha256,
        "capture_evidence_scope": "source-reproved-v1-contract",
        "legacy_captures": [asdict(binding) for binding in bindings],
        "legacy_branch_captures": captures,
        "preserved_translation_carriers": preserved,
        "runtime_publication_claim": False,
    }
    return BranchScaffoldMigration(contract, draft, archive)
