"""Deterministic, machine-only inventory of candidate render layouts.

This module is deliberately independent from export.  It merges already
discovered structured templates with the separately audited branch-flush
windows, and records why every surfaced candidate is (or is not) runnable.
"""

from __future__ import annotations

import json
from collections import Counter
from dataclasses import dataclass, replace
from typing import Any, Mapping, Sequence

from .core import _document_for
from .primitives import child_pointer as _child
from .branch_flush import (
    BranchFlushAudit,
    BranchFlushExclusion,
    BranchLeaf,
    BranchTailDivert,
    BranchFlushWindow,
)
from .structured_templates import (
    TemplateSpec,
    canonical_structure_fingerprint,
    template_spec_allows_publication,
)


SCHEMA = "sorcery-render-inventory/v1"
CONCAT_V2_CONTRACT_ID = "sorcery-dynamic-sentence-hook-contract/v1"
BRANCH_FLUSH_V1_CONTRACT_ID = "sorcery-branch-flush-hook-contract/v1"
_CONFIRMED_CONCAT_V2_IDENTITIES = frozenset((
    (
        "s1-fight-manticore",
        "/situationContent/playerDefends/plays/monsterLines/weak/0/0",
        "49ed92d9e445bd30d18be270f5e158901dde085df133d5b705bff0e32562175b",
    ),
    (
        "s1-fight-manticore",
        "/situationContent/playerDefends/plays/monsterLines/weak/0/0/10/then",
        "b686748b87ecc03c8c0c41a981f95dec426cc0a5abffc0752b9aef19cb5e9b85",
    ),
))
_DYNAMIC_KEYS = frozenset(("tag", "cycle", "random", "sequence", "condition"))
_DYNAMIC_SCHEMA_KEYS = {
    "tag": frozenset(("tag",)),
    "cycle": frozenset(("cycle",)),
    "random": frozenset(("random",)),
    "sequence": frozenset(("sequence",)),
    "condition": frozenset(("condition", "then", "otherwise")),
}
_BARRIER_KEYS = frozenset(("action", "doFuncs", "set", "get", "divert", "return", "option"))
_OWNER_DECISION_REASONS = frozenset((
    "legacy-unowned", "duplicate-route-loser", "not-exact-tag-template",
))
_STATES = frozenset((
    "draft", "probe-required", "compiler-emitted", "runtime-runnable",
    "excluded", "single-dynamic-no-layout-value",
))


def backend_evidence_for_layout(
    backend: str, document_id: str, source_pointer: str, source_fingerprint: str,
    preview_spec: TemplateSpec | None = None,
) -> dict[str, str]:
    """Bind an observed path or a developer preview to its selected source layout."""
    if backend == "concat-v2":
        identity = document_id, source_pointer, source_fingerprint
        if identity in _CONFIRMED_CONCAT_V2_IDENTITIES:
            return {
                "backend": backend,
                "contract_id": CONCAT_V2_CONTRACT_ID,
                "status": "supported",
                "reason": "runtime-observed-exact-content-path",
            }
        if preview_spec is not None and template_spec_allows_publication(preview_spec):
            document = _document_for(preview_spec.relative_path)
            if (document.adapter == "fight-scenes" and document.id == document_id
                    and preview_spec.source_pointer == source_pointer
                    and preview_spec.source_fingerprint == source_fingerprint):
                return {
                    "backend": backend,
                    "contract_id": CONCAT_V2_CONTRACT_ID,
                    "status": "supported",
                    "reason": "preview-structurally-validated-fight-scene",
                }
        return {
            "backend": backend,
            "contract_id": CONCAT_V2_CONTRACT_ID,
            "status": "probe-required",
            "reason": "no-exact-runtime-content-path-evidence",
        }
    if backend == "branch-flush-v1":
        return {
            "backend": backend,
            "contract_id": BRANCH_FLUSH_V1_CONTRACT_ID,
            "status": "probe-required",
            "reason": "no-exact-five-hook-runtime-evidence",
        }
    raise ValueError(f"unsupported backend evidence backend: {backend}")


@dataclass(frozen=True)
class RenderRoute:
    """The one translation route allowed to own candidates in a document."""

    name: str
    document_id: str


@dataclass(frozen=True)
class LayoutPublication:
    """Publication closure for one layout, independent from backend evidence."""

    layout_id: str
    publication_group: str
    data_status: str
    data_reason: str
    emitted: bool
    document_id: str
    source_pointer: str
    window: tuple[int, int] | None = None
    runtime_probe_status: str = "not-probed"
    backend_evidence: Mapping[str, str] | None = None

    def report_record(self) -> dict[str, object]:
        evidence = dict(self.backend_evidence or {
            "backend": "unknown",
            "contract_id": "none",
            "status": "probe-required",
            "reason": "backend-evidence-not-supplied",
        })
        runtime_runnable = self.emitted and evidence["status"] == "supported"
        return {
            "layout_id": self.layout_id,
            "publication_group": self.publication_group,
            "data_status": self.data_status,
            "data_reason": self.data_reason,
            "emitted": self.emitted,
            "compiler_emitted": self.emitted,
            "runtime_runnable": runtime_runnable,
            "preliminary": not self.emitted,
            "backend_evidence": evidence,
            "document_id": self.document_id,
            "source_pointer": self.source_pointer,
            **({"window": list(self.window)} if self.window is not None else {}),
        }


@dataclass(frozen=True)
class RenderInventoryCandidate:
    document_id: str
    source_pointer: str
    state: str
    owner: str
    surface: str
    source_expression: str | None
    source_fingerprint: str | None
    data_eligibility: str
    runtime_probe_status: str
    primary_reason: str
    evidence: tuple[str, ...]
    layout_id: str | None = None
    parent: str | None = None
    children: tuple[str, ...] = ()
    window: tuple[int, int] | None = None
    backend: str | None = None
    developer_snapshot: Mapping[str, object] | None = None
    branch_windows: tuple[BranchFlushWindow, ...] = ()
    branch_exclusions: tuple[BranchFlushExclusion, ...] = ()
    layout_publications: tuple[LayoutPublication, ...] = ()

    def identity(self) -> dict[str, object]:
        return {
            "document_id": self.document_id,
            "source_pointer": self.source_pointer,
        }

    def report_record(self) -> dict[str, object]:
        if self.state not in _STATES:
            raise ValueError(f"unsupported render-inventory state: {self.state}")
        record: dict[str, object] = {
            "identity": self.identity(),
            "state": self.state,
            "owner": self.owner,
            "parent": self.parent,
            "children": list(self.children),
            "surface": self.surface,
            "source_expression": self.source_expression,
            "source_fingerprint": self.source_fingerprint,
            "data_eligibility": self.data_eligibility,
            "runtime_probe_status": self.runtime_probe_status,
            "primary_reason": self.primary_reason,
            "evidence": list(self.evidence),
        }
        if self.layout_id is not None:
            record["layout_id"] = self.layout_id
        if self.window is not None:
            record["window"] = list(self.window)
        if self.backend is not None:
            record["backend"] = self.backend
        if self.developer_snapshot is not None or self.backend == "branch-flush-v1" or self.layout_publications:
            developer_snapshot = dict(self.developer_snapshot or {})
            developer_snapshot["branch_windows"] = [
                _branch_window_record(window) for window in self.branch_windows
            ]
            developer_snapshot["exclusions"] = [
                _branch_exclusion_record(exclusion) for exclusion in self.branch_exclusions
            ]
            developer_snapshot["layout_publications"] = [
                publication.report_record()
                for publication in sorted(self.layout_publications, key=lambda item: item.layout_id)
            ]
            record["developer_snapshot"] = developer_snapshot
        return record


@dataclass(frozen=True)
class RenderInventory:
    candidates: tuple[RenderInventoryCandidate, ...]
    publication_finalized: bool = False

    def to_report(self) -> dict[str, object]:
        ordered = tuple(sorted(self.candidates, key=_candidate_sort_key))
        counts = Counter(item.state for item in ordered)
        publications = [
            publication
            for candidate in ordered
            for publication in candidate.layout_publications
        ]
        summary_states = sorted(_STATES if publications else counts)
        report: dict[str, object] = {
            "schema": SCHEMA,
            "summary": {state: counts[state] for state in summary_states},
            "candidates": [item.report_record() for item in ordered],
        }
        if publications:
            report["publication_status"] = (
                "finalized" if self.publication_finalized else "preliminary"
            )
        return report

    def to_json(self) -> str:
        return json.dumps(self.to_report(), ensure_ascii=False, indent=2) + "\n"


@dataclass(frozen=True)
class RenderInventoryInputs:
    """Authoritative in-memory inputs used for preliminary and final inventories."""

    routes: tuple[RenderRoute, ...]
    source_documents: Mapping[str, object]
    template_specs: Mapping[str, tuple[TemplateSpec, ...]]
    branch_audit: BranchFlushAudit
    discovered_template_specs: Mapping[str, tuple[TemplateSpec, ...]]
    owner_decisions: Mapping[str, Mapping[str, str]]
    layout_publications: Mapping[str, LayoutPublication]


def build_final_render_inventory(
    inputs: RenderInventoryInputs,
    emitted_layouts: object,
) -> RenderInventory:
    """Rebuild final inventory from retained source inputs, never a JSON report."""

    return build_render_inventory(
        routes=inputs.routes,
        source_documents=inputs.source_documents,
        template_specs=inputs.template_specs,
        branch_audit=inputs.branch_audit,
        discovered_template_specs=inputs.discovered_template_specs,
        owner_decisions=inputs.owner_decisions,
        layout_publications=inputs.layout_publications,
        emitted_layouts=emitted_layouts,
    )


def _candidate_sort_key(item: RenderInventoryCandidate) -> tuple[object, ...]:
    return (
        item.state,
        item.document_id,
        item.source_pointer,
        "" if item.layout_id is None else item.layout_id,
    )


def _route_index(routes: Sequence[RenderRoute]) -> dict[str, tuple[str, ...]]:
    grouped: dict[str, list[str]] = {}
    for route in routes:
        if (
            not isinstance(route, RenderRoute)
            or not isinstance(route.name, str) or not route.name
            or not isinstance(route.document_id, str) or not route.document_id
        ):
            raise ValueError("render route is invalid")
        grouped.setdefault(route.document_id, []).append(route.name)
    return {document_id: tuple(sorted(set(names))) for document_id, names in grouped.items()}


def _owner(route_names: Mapping[str, tuple[str, ...]], document_id: str) -> str:
    names = route_names.get(document_id, ())
    if len(names) != 1:
        detail = ", ".join(names) or "none"
        raise ValueError(f"render source has multiple route owners: {document_id} ({detail})")
    return names[0]


def _branch_snapshot(window: object) -> dict[str, object]:
    exits_by_branch: dict[str, list[dict[str, str]]] = {
        branch: [] for branch in getattr(window, "branch_paths", ())
    }
    for exit_ in getattr(window, "branch_tail_diverts", ()):
        if exit_.branch not in exits_by_branch:
            # A terminal branch whose only operation is a tail divert has no
            # leaf and is therefore intentionally absent from branch_paths.
            # Keep it in the diagnostic snapshot without turning it into a
            # capturable branch.
            if not _implicit_tail_branch_is_valid(window, exit_.branch):
                raise ValueError("branch-flush tail divert has no declared terminal branch")
            exits_by_branch[exit_.branch] = []
        exits_by_branch.setdefault(exit_.branch, []).append(
            {"path": exit_.path, "destination": exit_.destination}
        )
    return {
        "branches": [
            {"branch": branch, "tail_diverts": sorted(exits_by_branch[branch], key=lambda item: item["path"])}
            for branch in sorted(exits_by_branch)
        ]
    }


def _branch_window_sort_key(window: BranchFlushWindow) -> tuple[object, ...]:
    return (
        window.window,
        window.source_fingerprint,
        tuple((leaf.path, leaf.text, leaf.branch) for leaf in window.leaves),
        window.tail_diverts,
        window.branch_paths,
        tuple((tail.path, tail.destination, tail.branch) for tail in window.branch_tail_diverts),
    )


def _branch_exclusion_sort_key(exclusion: BranchFlushExclusion) -> tuple[object, ...]:
    return exclusion.window, exclusion.reason, "" if exclusion.source_fingerprint is None else exclusion.source_fingerprint


def _branch_window_record(window: BranchFlushWindow) -> dict[str, object]:
    return {
        "window": list(window.window),
        "source_expression": _expression_for_window(window),
        "source_fingerprint": window.source_fingerprint,
        **_branch_snapshot(window),
    }


def _implicit_tail_branch_is_valid(window: BranchFlushWindow, branch: str) -> bool:
    """Accept a real branch which renders no leaf before its tail divert.

    The branch scanner intentionally records only branches containing text in
    ``branch_paths``.  Ink can nevertheless have a legal terminal branch such
    as ``root/then`` whose only operation is ``divert``.  Such a branch must
    not be promoted to a render branch (it has no capture), but it still needs
    to be retained as tail-divert metadata.  Limit this compatibility case to
    the scanner's actual ``root/(then|otherwise)*`` grammar and to a branch
    adjacent to, or enclosing, a declared render branch.
    """

    parts = branch.split("/")
    if len(parts) < 2 or parts[0] != "root" or any(
        part not in {"then", "otherwise"} for part in parts[1:]
    ):
        return False
    if any(
        leaf.branch == branch or leaf.branch.startswith(branch + "/")
        for leaf in window.leaves
    ):
        # A branch containing a leaf should already have been declared by the
        # source scanner; silently accepting a malformed omitted declaration
        # would make branch metadata less trustworthy.
        return False
    declared = set(window.branch_paths)
    parent = "/".join(parts[:-1])
    return parent in declared or any(item.startswith(branch + "/") for item in declared)


def _tail_divert_path_is_valid(window: BranchFlushWindow, path: str) -> bool:
    """Keep tail-divert pointers inside this window's source list."""

    if not path.startswith("/") or not window.source_pointer.startswith("/"):
        return False
    prefix = window.source_pointer.rstrip("/")
    if not path.startswith(prefix + "/"):
        return False
    relative = path[len(prefix) + 1 :].split("/")
    if not relative or not relative[0].isdigit():
        return False
    index = int(relative[0])
    if not window.window[0] <= index < window.window[1]:
        return False
    return True


def _branch_exclusion_record(exclusion: BranchFlushExclusion) -> dict[str, object]:
    return {
        "window": list(exclusion.window),
        "reason": exclusion.reason,
        "source_fingerprint": exclusion.source_fingerprint,
    }


def _validate_inputs(
    routes: Sequence[RenderRoute],
    source_documents: Mapping[str, object],
    template_specs: Mapping[str, Sequence[TemplateSpec]],
    branch_audit: BranchFlushAudit | None,
    discovered_template_specs: Mapping[str, Sequence[TemplateSpec]] | None,
    owner_decisions: Mapping[str, Mapping[str, str]] | None,
    layout_publications: Mapping[str, LayoutPublication] | None,
    emitted_layouts: object | None,
) -> None:
    if isinstance(routes, (str, bytes)) or not isinstance(routes, Sequence):
        raise ValueError("routes must be a sequence")
    if not isinstance(source_documents, Mapping):
        raise ValueError("source_documents must be a mapping")
    if not isinstance(template_specs, Mapping):
        raise ValueError("template_specs must be a mapping")
    if discovered_template_specs is not None and not isinstance(discovered_template_specs, Mapping):
        raise ValueError("discovered_template_specs must be a mapping")
    if owner_decisions is not None and not isinstance(owner_decisions, Mapping):
        raise ValueError("owner_decisions must be a mapping")
    if layout_publications is not None and not isinstance(layout_publications, Mapping):
        raise ValueError("layout_publications must be a mapping")
    if emitted_layouts is not None and not isinstance(getattr(emitted_layouts, "layouts", None), tuple):
        raise ValueError("emitted_layouts must expose tuple layouts or be None")
    if branch_audit is not None and not isinstance(branch_audit, BranchFlushAudit):
        raise ValueError("branch_audit must be a BranchFlushAudit or None")
    for document_id in source_documents:
        if not isinstance(document_id, str) or not document_id:
            raise ValueError("source_documents has an invalid document id")
    for route_name, specs in template_specs.items():
        if not isinstance(route_name, str) or not route_name:
            raise ValueError("template_specs has an invalid route name")
        if isinstance(specs, (str, bytes)) or not isinstance(specs, Sequence):
            raise ValueError("template_specs values must be sequences")
    for route_name, specs in (discovered_template_specs or {}).items():
        if not isinstance(route_name, str) or not route_name:
            raise ValueError("discovered_template_specs has an invalid route name")
        if isinstance(specs, (str, bytes)) or not isinstance(specs, Sequence):
            raise ValueError("discovered_template_specs values must be sequences")
    for route_name, decisions in (owner_decisions or {}).items():
        if not isinstance(route_name, str) or not route_name or not isinstance(decisions, Mapping):
            raise ValueError("owner_decisions has an invalid route decision mapping")
        for layout_id, reason in decisions.items():
            if not isinstance(layout_id, str) or not isinstance(reason, str) or reason not in _OWNER_DECISION_REASONS:
                raise ValueError("owner_decisions has an invalid decision")
    for layout_id, publication in (layout_publications or {}).items():
        if not isinstance(layout_id, str) or not layout_id or not isinstance(publication, LayoutPublication):
            raise ValueError("layout_publications has an invalid publication")
        if publication.layout_id != layout_id:
            raise ValueError("layout_publications key does not match layout id")
        if publication.data_status not in {"draft", "closed"}:
            raise ValueError("layout_publication data status is invalid")
        if publication.runtime_probe_status not in {"runnable", "not-probed", "not-runnable", "probe-required"}:
            raise ValueError("layout_publication runtime probe status is invalid")
        evidence = publication.backend_evidence
        if evidence is not None and (
            not isinstance(evidence, Mapping)
            or set(evidence) != {"backend", "contract_id", "status", "reason"}
            or not all(isinstance(evidence.get(key), str) and evidence[key] for key in evidence)
            or evidence.get("status") not in {"supported", "probe-required"}
        ):
            raise ValueError("layout_publication backend evidence is invalid")
        if (
            not publication.publication_group
            or not publication.data_reason
            or not publication.document_id
            or not publication.source_pointer.startswith("/")
            or not isinstance(publication.emitted, bool)
        ):
            raise ValueError("layout_publication is invalid")
    if emitted_layouts is not None:
        seen_layout_ids: set[str] = set()
        for emitted in emitted_layouts.layouts:
            if (
                not isinstance(getattr(emitted, "layout_id", None), str) or not emitted.layout_id
                or getattr(emitted, "backend", None) not in {"concat-v2", "branch-flush-v1"}
                or not isinstance(getattr(emitted, "document_id", None), str) or not emitted.document_id
                or not isinstance(getattr(emitted, "source_pointer", None), str) or not emitted.source_pointer.startswith("/")
                or not isinstance(getattr(emitted, "runtime_path", None), str) or not emitted.runtime_path
                or not isinstance(getattr(emitted, "source_fingerprint", None), str) or not emitted.source_fingerprint
            ):
                raise ValueError("emitted layout is invalid")
            if emitted.layout_id in seen_layout_ids:
                raise ValueError("duplicate emitted layout identity")
            seen_layout_ids.add(emitted.layout_id)
    if branch_audit is not None:
        if not isinstance(branch_audit.accepted, tuple) or not isinstance(branch_audit.excluded, tuple):
            raise ValueError("branch_audit entries must be tuples")
        for window in branch_audit.accepted:
            _validate_branch_window(window)
        for exclusion in branch_audit.excluded:
            _validate_branch_exclusion(exclusion)


def _validate_branch_window(window: object) -> None:
    if not isinstance(window, BranchFlushWindow):
        raise ValueError("branch_audit accepted entry is invalid")
    if not isinstance(window.document, str) or not window.document:
        raise ValueError("branch_audit accepted document is invalid")
    if not isinstance(window.source_pointer, str):
        raise ValueError("branch_audit accepted source pointer is invalid")
    if (
        not isinstance(window.window, tuple) or len(window.window) != 2
        or any(isinstance(value, bool) or not isinstance(value, int) for value in window.window)
        or window.window[0] < 0 or window.window[1] <= window.window[0]
    ):
        raise ValueError("branch_audit accepted window is invalid")
    if not isinstance(window.source_fingerprint, str) or not window.source_fingerprint:
        raise ValueError("branch_audit accepted fingerprint is invalid")
    if not isinstance(window.leaves, tuple):
        raise ValueError("branch_audit accepted leaves are invalid")
    for leaf in window.leaves:
        if (
            not isinstance(leaf, BranchLeaf)
            or not isinstance(leaf.path, str)
            or not isinstance(leaf.text, str)
            or not isinstance(leaf.branch, str)
        ):
            raise ValueError("branch_audit accepted leaf is invalid")
    if not isinstance(window.tail_diverts, tuple) or any(
        not isinstance(destination, str) for destination in window.tail_diverts
    ):
        raise ValueError("branch_audit accepted tail destinations are invalid")
    if not isinstance(window.branch_paths, tuple) or any(
        not isinstance(branch, str) or not branch for branch in window.branch_paths
    ) or len(window.branch_paths) != len(set(window.branch_paths)):
        raise ValueError("branch_audit accepted branch paths are invalid")
    if not isinstance(window.branch_tail_diverts, tuple):
        raise ValueError("branch_audit accepted tail diverts are invalid")
    for tail_divert in window.branch_tail_diverts:
        if (
            not isinstance(tail_divert, BranchTailDivert)
            or not isinstance(tail_divert.branch, str)
            or (
                tail_divert.branch not in window.branch_paths
                and not _implicit_tail_branch_is_valid(window, tail_divert.branch)
            )
            or not isinstance(tail_divert.path, str)
            or not _tail_divert_path_is_valid(window, tail_divert.path)
            or not isinstance(tail_divert.destination, str)
        ):
            raise ValueError("branch_audit accepted tail divert is invalid")


def _validate_branch_exclusion(exclusion: object) -> None:
    if not isinstance(exclusion, BranchFlushExclusion):
        raise ValueError("branch_audit excluded entry is invalid")
    if not isinstance(exclusion.document, str) or not exclusion.document:
        raise ValueError("branch_audit excluded document is invalid")
    if not isinstance(exclusion.source_pointer, str) or not isinstance(exclusion.reason, str) or not exclusion.reason:
        raise ValueError("branch_audit excluded entry is invalid")
    if (
        not isinstance(exclusion.window, tuple) or len(exclusion.window) != 2
        or any(isinstance(value, bool) or not isinstance(value, int) for value in exclusion.window)
        or exclusion.window[0] < 0 or exclusion.window[1] <= exclusion.window[0]
    ):
        raise ValueError("branch_audit excluded window is invalid")
    if exclusion.source_fingerprint is not None and not isinstance(exclusion.source_fingerprint, str):
        raise ValueError("branch_audit excluded fingerprint is invalid")


def _primary_identity(candidate: RenderInventoryCandidate) -> tuple[str, str]:
    return candidate.document_id, candidate.source_pointer


def _merge_branch_windows(
    existing: tuple[BranchFlushWindow, ...],
    incoming: tuple[BranchFlushWindow, ...],
) -> tuple[BranchFlushWindow, ...]:
    by_window: dict[tuple[int, int], BranchFlushWindow] = {}
    for window in (*existing, *incoming):
        prior = by_window.get(window.window)
        if prior is not None and prior != window:
            raise ValueError("conflicting render candidate primary identity branch window")
        by_window[window.window] = window
    return tuple(sorted(by_window.values(), key=_branch_window_sort_key))


def _merge_branch_exclusions(
    existing: tuple[BranchFlushExclusion, ...],
    incoming: tuple[BranchFlushExclusion, ...],
) -> tuple[BranchFlushExclusion, ...]:
    by_window: dict[tuple[int, int], BranchFlushExclusion] = {}
    for exclusion in (*existing, *incoming):
        prior = by_window.get(exclusion.window)
        if prior is not None and prior != exclusion:
            raise ValueError("conflicting render candidate primary identity branch window")
        by_window[exclusion.window] = exclusion
    return tuple(sorted(by_window.values(), key=_branch_exclusion_sort_key))


def _publication_state(
    publications: tuple[LayoutPublication, ...],
    *,
    require_all: int | None = None,
) -> tuple[str, str, str, str]:
    """Derive public state without conflating closure with backend evidence."""

    if not publications:
        return "draft", "publication-draft", "not-probed", "publication-unavailable-preliminary"
    runtime_status = (
        "runnable" if any(item.runtime_probe_status == "runnable" for item in publications)
        else "not-runnable" if any(item.runtime_probe_status == "not-runnable" for item in publications)
        else "not-probed"
    )
    if require_all is not None and len(publications) != require_all:
        return (
            "draft",
            "publication-draft",
            "not-probed",
            "publication-unavailable-preliminary",
        )
    not_closed = [item for item in publications if item.data_status != "closed"]
    if not_closed:
        return "draft", "publication-draft", "not-probed", not_closed[0].data_reason
    if require_all is not None:
        not_emitted = [item for item in publications if not item.emitted]
        if not_emitted:
            return "draft", "publication-closed", "not-probed", "emission-unverified-preliminary"
    evidence = [dict(item.backend_evidence or {}) for item in publications]
    if any(item.get("status") != "supported" for item in evidence):
        reason = next(
            (item.get("reason") for item in evidence if item.get("status") != "supported"),
            "backend-evidence-not-supplied",
        )
        return "probe-required", "publication-closed", "probe-required", str(reason)
    runnable = [item for item in publications if item.data_status == "closed" and item.emitted]
    if runnable:
        return "runtime-runnable", "publication-closed", "runnable", runnable[0].data_reason
    closed = [item for item in publications if item.data_status == "closed"]
    if closed:
        return "compiler-emitted", "publication-closed", "not-probed", "emission-unverified-preliminary"
    return "draft", "publication-draft", runtime_status, publications[0].data_reason


def _publications_for(
    publications: Mapping[str, LayoutPublication],
    document_id: str,
    source_pointer: str,
    layout_ids: Sequence[str] = (),
    windows: Sequence[tuple[int, int]] = (),
) -> tuple[LayoutPublication, ...]:
    wanted_layouts = set(layout_ids)
    wanted_windows = set(windows)
    result = [
        publication
        for publication in publications.values()
        if publication.document_id == document_id
        and publication.source_pointer == source_pointer
        and (
            publication.layout_id in wanted_layouts
            or publication.window in wanted_windows
        )
    ]
    return tuple(sorted(result, key=lambda item: item.layout_id))


def _branch_candidate(
    document_id: str,
    source_pointer: str,
    owner: str,
    branch_windows: tuple[BranchFlushWindow, ...],
    branch_exclusions: tuple[BranchFlushExclusion, ...],
    publications: Mapping[str, LayoutPublication],
) -> RenderInventoryCandidate:
    overlap = {window.window for window in branch_windows} & {exclusion.window for exclusion in branch_exclusions}
    if overlap:
        raise ValueError("conflicting render candidate primary identity branch window")
    if branch_windows:
        primary = branch_windows[0]
        branch_publications = _publications_for(
            publications, document_id, source_pointer,
            windows=tuple(window.window for window in branch_windows),
        )
        state, data_eligibility, runtime_probe_status, primary_reason = _publication_state(
            branch_publications, require_all=len(branch_windows) if len(branch_windows) > 1 else None,
        )
        return RenderInventoryCandidate(
            document_id, source_pointer, state, owner,
            "story-branch-flush", _expression_for_window(primary), primary.source_fingerprint,
            data_eligibility, runtime_probe_status, primary_reason,
            ("branch-flush audit acceptance",), children=(), window=primary.window,
            backend="branch-flush-v1", developer_snapshot=_branch_snapshot(primary),
            branch_windows=branch_windows, branch_exclusions=branch_exclusions,
            layout_publications=branch_publications,
        )
    if branch_exclusions:
        primary = branch_exclusions[0]
        return RenderInventoryCandidate(
            document_id, source_pointer, "excluded", owner,
            "story-branch-flush", None, primary.source_fingerprint, "barrier",
            "not-runnable", primary.reason, ("branch-flush audit exclusion",),
            window=primary.window, backend="branch-flush-v1",
            branch_windows=branch_windows, branch_exclusions=branch_exclusions,
        )
    raise ValueError("branch render candidate has no records")


def _merge_branch_candidate(
    existing: RenderInventoryCandidate,
    branch: RenderInventoryCandidate,
) -> RenderInventoryCandidate:
    if existing.owner != branch.owner:
        raise ValueError("conflicting render candidate primary identity owners")
    branch_windows = _merge_branch_windows(existing.branch_windows, branch.branch_windows)
    branch_exclusions = _merge_branch_exclusions(existing.branch_exclusions, branch.branch_exclusions)
    primary = _branch_candidate(
        existing.document_id, existing.source_pointer, existing.owner,
        branch_windows, branch_exclusions, {item.layout_id: item for item in (*existing.layout_publications, *branch.layout_publications)},
    )
    if existing.surface == "structured-template":
        return replace(
            existing,
            state=primary.state,
            surface=primary.surface,
            source_expression=primary.source_expression,
            source_fingerprint=primary.source_fingerprint,
            data_eligibility=primary.data_eligibility,
            runtime_probe_status=primary.runtime_probe_status,
            primary_reason=primary.primary_reason,
            evidence=primary.evidence,
            window=primary.window,
            backend=primary.backend,
            developer_snapshot=primary.developer_snapshot,
            branch_windows=branch_windows,
            branch_exclusions=branch_exclusions,
            layout_publications=tuple(sorted((*existing.layout_publications, *primary.layout_publications), key=lambda item: item.layout_id)),
        )
    return primary


def _register_candidate(
    candidates: dict[tuple[str, str], RenderInventoryCandidate],
    candidate: RenderInventoryCandidate,
) -> None:
    key = _primary_identity(candidate)
    existing = candidates.get(key)
    if existing is None:
        candidates[key] = candidate
        return
    if candidate.backend == "branch-flush-v1":
        candidates[key] = _merge_branch_candidate(existing, candidate)
        return
    if existing.backend == "branch-flush-v1" and candidate.surface == "source-ast":
        return
    raise ValueError("conflicting render candidate primary identity")


def _expression_for_window(window: object) -> str:
    return "".join(leaf.text for leaf in getattr(window, "leaves", ()))


def _direct_dynamic_count(value: object) -> int:
    if not isinstance(value, list):
        return 0
    return sum(
        isinstance(item, Mapping) and bool(set(item) & _DYNAMIC_KEYS)
        for item in value
    )


def _direct_barriers(value: object) -> tuple[str, ...]:
    if not isinstance(value, list):
        return ()
    return tuple(sorted({
        key for item in value if isinstance(item, Mapping) for key in item if key in _BARRIER_KEYS
    }))


def _is_render_content(value: object) -> bool:
    return isinstance(value, str) or (
        isinstance(value, Mapping) and bool(set(value) & (_DYNAMIC_KEYS | _BARRIER_KEYS | {"buildingBlock"}))
    )


def _direct_unknown_nodes(value: object) -> tuple[Mapping[str, object], ...]:
    if not isinstance(value, list):
        return ()
    return tuple(
        item for item in value
        if isinstance(item, Mapping)
        and any(
            key in item and not set(item).issubset(_DYNAMIC_SCHEMA_KEYS[key])
            for key in _DYNAMIC_KEYS
        )
    )


def _has_render_boundary_evidence(value: list[object]) -> bool:
    return any(
        (isinstance(item, str) and item != "")
        or (isinstance(item, Mapping) and bool(set(item) & _DYNAMIC_KEYS))
        for item in value
    )


def _building_block_definitions(document: object) -> Mapping[str, object]:
    if not isinstance(document, Mapping):
        return {}
    definitions = document.get("buildingBlocks")
    return definitions if isinstance(definitions, Mapping) else {}


def _building_block_status(definitions: Mapping[str, object], name: str) -> str:
    """Classify an indirect render without treating it as safe to execute."""
    if name not in definitions:
        return "missing"

    def inspect(value: object, stack: frozenset[str]) -> str | None:
        if isinstance(value, list):
            for item in value:
                status = inspect(item, stack)
                if status is not None:
                    return status
            return None
        if not isinstance(value, Mapping):
            return None
        if "buildingBlock" in value:
            target = value.get("buildingBlock")
            if not isinstance(target, str):
                return "impure"
            if target not in definitions:
                return "missing"
            if target in stack:
                return "recursive"
            return inspect(definitions[target], stack | {target})
        if set(value) & _BARRIER_KEYS:
            return "impure"
        for child in value.values():
            status = inspect(child, stack)
            if status is not None:
                return status
        return None

    return inspect(definitions[name], frozenset((name,))) or "exists"


def _building_block_candidate(
    document_id: str,
    pointer: str,
    owner: str,
    node: Mapping[str, object],
    definitions: Mapping[str, object],
) -> RenderInventoryCandidate | None:
    name = node.get("buildingBlock")
    if not isinstance(name, str) or not name:
        return None
    status = _building_block_status(definitions, name)
    return RenderInventoryCandidate(
        document_id, pointer, "excluded", owner, "building-block-invocation",
        json.dumps(node, ensure_ascii=False, separators=(",", ":")),
        canonical_structure_fingerprint(node), "indirect-render", "not-runnable",
        f"building-block-definition-{status}:{name}",
        ("buildingBlock invocation", f"definition-status={status}"),
    )


def _unregistered_document_candidates(
    document_id: str,
    document: object,
    owner: str,
    registered_pointers: set[str],
) -> list[RenderInventoryCandidate]:
    candidates: list[RenderInventoryCandidate] = []
    definitions = _building_block_definitions(document)

    def visit(value: object, pointer: str, parent_is_list: bool = False) -> None:
        if isinstance(value, list):
            dynamic_count = _direct_dynamic_count(value)
            barriers = _direct_barriers(value)
            unknown_nodes = _direct_unknown_nodes(value)
            has_render_boundary = (
                dynamic_count
                or (barriers and any(_is_render_content(item) for item in value))
                or (unknown_nodes and _has_render_boundary_evidence(value))
            )
            if has_render_boundary and pointer not in registered_pointers:
                fingerprint = canonical_structure_fingerprint(value)
                expression = json.dumps(value, ensure_ascii=False, separators=(",", ":"))
                if unknown_nodes and _has_render_boundary_evidence(value):
                    candidates.append(RenderInventoryCandidate(
                        document_id, pointer, "excluded", owner, "source-ast", expression,
                        fingerprint, "barrier", "not-applicable", "barrier-unknown-node",
                        ("unregistered render boundary", "unknown AST node"),
                    ))
                elif barriers:
                    candidates.append(RenderInventoryCandidate(
                        document_id, pointer, "excluded", owner, "source-ast", expression,
                        fingerprint, "barrier", "not-applicable",
                        f"hard-control-boundary:{barriers[0]}",
                        ("unregistered direct dynamic layout", *barriers),
                    ))
                elif dynamic_count == 1:
                    candidates.append(RenderInventoryCandidate(
                        document_id, pointer, "single-dynamic-no-layout-value", owner,
                        "source-ast", expression, fingerprint, "no-layout-value",
                        "not-applicable", "single-direct-dynamic-node",
                        ("one direct dynamic node",),
                    ))
                else:
                    candidates.append(RenderInventoryCandidate(
                        document_id, pointer, "excluded", owner, "source-ast", expression,
                        fingerprint, "not-discovered", "not-applicable",
                        "no-discovered-template-layout",
                        ("multiple direct dynamic nodes",),
                    ))
            for index, child in enumerate(value):
                if isinstance(child, (list, Mapping)):
                    visit(child, _child(pointer, index), True)
            return
        if isinstance(value, Mapping):
            invocation = _building_block_candidate(document_id, pointer, owner, value, definitions)
            if invocation is not None and pointer not in registered_pointers:
                candidates.append(invocation)
            elif (
                not parent_is_list
                and pointer
                and pointer not in registered_pointers
                and bool(set(value) & _DYNAMIC_KEYS)
            ):
                candidates.append(RenderInventoryCandidate(
                    document_id, pointer, "excluded", owner, "source-ast",
                    json.dumps(value, ensure_ascii=False, separators=(",", ":")),
                    canonical_structure_fingerprint(value), "standalone-dynamic", "not-runnable",
                    "standalone-known-dynamic-object", ("known dynamic object outside concat boundary",),
                ))
            for key, child in value.items():
                if isinstance(child, (list, Mapping)):
                    visit(child, _child(pointer, key), False)

    visit(document, "")
    return candidates


def build_render_inventory(
    *,
    routes: Sequence[RenderRoute],
    source_documents: Mapping[str, object],
    template_specs: Mapping[str, Sequence[TemplateSpec]],
    branch_audit: BranchFlushAudit | None = None,
    discovered_template_specs: Mapping[str, Sequence[TemplateSpec]] | None = None,
    owner_decisions: Mapping[str, Mapping[str, str]] | None = None,
    layout_publications: Mapping[str, LayoutPublication] | None = None,
    emitted_layouts: object | None = None,
) -> RenderInventory:
    """Build an exclusive inventory without scanning or exporting any files.

    ``template_specs`` is keyed by route name; every source-bearing route must
    be unique for a document.  That explicit owner check prevents one source
    expression from being silently represented by two translation routes.
    """
    _validate_inputs(
        routes, source_documents, template_specs, branch_audit,
        discovered_template_specs, owner_decisions, layout_publications,
        emitted_layouts,
    )
    _validate_emitted_candidates(routes, template_specs, branch_audit, emitted_layouts)
    layout_publications = _effective_publications(layout_publications or {}, emitted_layouts)
    route_names = _route_index(routes)
    candidates: dict[tuple[str, str], RenderInventoryCandidate] = {}
    registered_by_document: dict[str, set[str]] = {}

    all_by_route = discovered_template_specs if discovered_template_specs is not None else template_specs
    for route_name in sorted(set(template_specs) | set(all_by_route)):
        specs = template_specs.get(route_name, ())
        discovered_specs = all_by_route.get(route_name, ())
        matching = [route for route in routes if route.name == route_name]
        if len(matching) != 1:
            raise ValueError(f"template specs have no unique route: {route_name}")
        document_id = matching[0].document_id
        if document_id not in source_documents:
            raise ValueError(f"template source document is missing: {document_id}")
        owner = _owner(route_names, document_id)
        registered = registered_by_document.setdefault(document_id, set())
        selected_layouts: set[str] = set()
        for spec in specs:
            if not isinstance(spec, TemplateSpec):
                raise ValueError("render inventory template spec is invalid")
            selected_layouts.add(spec.layout_id)
        for spec in discovered_specs:
            if not isinstance(spec, TemplateSpec):
                raise ValueError("render inventory discovered template spec is invalid")
            registered.add(spec.source_pointer)
            if spec.layout_id not in selected_layouts:
                reason = (owner_decisions or {}).get(route_name, {}).get(spec.layout_id, "legacy-unowned")
                _register_candidate(candidates, RenderInventoryCandidate(
                    document_id, spec.source_pointer, "excluded", owner, "structured-template",
                    spec.full_source_sentence, spec.source_fingerprint, "not-selected", "not-applicable",
                    reason, ("TemplateSpec", f"owner-decision={reason}"),
                    layout_id=spec.layout_id, parent=spec.parent_layout_id,
                    children=spec.child_layout_ids, backend="structured-template-v2",
                ))
                continue
            if not template_spec_allows_publication(spec):
                # Keep source-only shapes visible to reviewers, but never join
                # them to a publication map.  This prevents positive-stage or
                # mock-supported evidence from upgrading them to compiler or
                # runtime states.
                _register_candidate(candidates, RenderInventoryCandidate(
                    document_id, spec.source_pointer, "excluded", owner,
                    "structured-template", spec.full_source_sentence,
                    spec.source_fingerprint, "review-only", "not-runnable",
                    "source-only-template",
                    ("TemplateSpec", "publication=review-only"),
                    layout_id=spec.layout_id, parent=spec.parent_layout_id,
                    children=spec.child_layout_ids, backend="structured-template-v2",
                ))
                continue
            publications = _publications_for(
                layout_publications, document_id, spec.source_pointer,
                layout_ids=(spec.layout_id,),
            )
            state, data_eligibility, runtime_probe_status, primary_reason = _publication_state(publications)
            if not publications:
                primary_reason = "discovered-template-layout"
            _register_candidate(candidates, RenderInventoryCandidate(
                document_id, spec.source_pointer, state, owner, "structured-template",
                spec.full_source_sentence, spec.source_fingerprint, data_eligibility, runtime_probe_status,
                primary_reason, ("TemplateSpec", f"execution_mode={spec.execution_mode}"),
                layout_id=spec.layout_id, parent=spec.parent_layout_id,
                children=spec.child_layout_ids, backend="structured-template-v2",
                layout_publications=publications,
            ))

    for document_id in sorted(source_documents):
        owner = _owner(route_names, document_id)
        for candidate in _unregistered_document_candidates(
            document_id, source_documents[document_id], owner,
            registered_by_document.get(document_id, set()),
        ):
            _register_candidate(candidates, candidate)

    if branch_audit is not None:
        for window in branch_audit.accepted:
            if window.document not in source_documents:
                raise ValueError(f"branch source document is missing: {window.document}")
            owner = _owner(route_names, window.document)
            _register_candidate(candidates, _branch_candidate(
                window.document, window.source_pointer, owner, (window,), (), layout_publications,
            ))
        for exclusion in branch_audit.excluded:
            if exclusion.document not in source_documents:
                raise ValueError(f"branch source document is missing: {exclusion.document}")
            owner = _owner(route_names, exclusion.document)
            _register_candidate(candidates, _branch_candidate(
                exclusion.document, exclusion.source_pointer, owner, (), (exclusion,), layout_publications,
            ))

    return RenderInventory(
        tuple(sorted(candidates.values(), key=_candidate_sort_key)),
        publication_finalized=emitted_layouts is not None,
    )


def _effective_publications(
    publications: Mapping[str, LayoutPublication],
    emitted_layouts: object | None,
) -> Mapping[str, LayoutPublication]:
    """Join compiler evidence to exporter closure by complete runtime identity."""

    if emitted_layouts is None:
        return publications
    effective = dict(publications)
    for emitted in emitted_layouts.layouts:
        publication = effective.get(emitted.layout_id)
        if publication is None:
            raise ValueError(f"unknown emitted layout: {emitted.layout_id}")
        if (
            publication.document_id != emitted.document_id
            or publication.source_pointer != emitted.source_pointer
            or publication.window != emitted.window
        ):
            raise ValueError(f"emitted layout identity mismatch: {emitted.layout_id}")
        effective[emitted.layout_id] = replace(publication, emitted=True)
    return effective


def _validate_emitted_candidates(
    routes: Sequence[RenderRoute],
    template_specs: Mapping[str, Sequence[TemplateSpec]],
    branch_audit: BranchFlushAudit | None,
    emitted_layouts: object | None,
) -> None:
    """Require receipt provenance to name a selected concat layout or audited window."""

    if emitted_layouts is None:
        return
    documents_by_route = {route.name: route.document_id for route in routes}
    for emitted in emitted_layouts.layouts:
        if emitted.backend == "concat-v2":
            matches = [
                spec
                for route_name, specs in template_specs.items()
                if documents_by_route.get(route_name) == emitted.document_id
                for spec in specs
                if spec.layout_id == emitted.layout_id
                and spec.source_pointer == emitted.source_pointer
                and spec.source_fingerprint == emitted.source_fingerprint
            ]
            if (
                len(matches) != 1
                or emitted.window is not None
                or not template_spec_allows_publication(matches[0])
            ):
                raise ValueError(f"emitted layout candidate mismatch: {emitted.layout_id}")
            continue
        matches = [
            window
            for window in (() if branch_audit is None else branch_audit.accepted)
            if window.document == emitted.document_id
            and window.source_pointer == emitted.source_pointer
            and window.window == emitted.window
            and window.source_fingerprint == emitted.source_fingerprint
        ]
        if len(matches) != 1:
            raise ValueError(f"emitted layout candidate mismatch: {emitted.layout_id}")


__all__ = (
    "LayoutPublication", "RenderInventory", "RenderInventoryCandidate", "RenderInventoryInputs",
    "RenderRoute", "SCHEMA", "build_final_render_inventory", "build_render_inventory",
    "template_spec_allows_publication",
)
