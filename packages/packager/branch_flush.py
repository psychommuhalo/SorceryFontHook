"""Source-driven scanner for body branch-flush windows.

This scanner proves windows from the current joined story AST and records
control flow as metadata. A supplied inventory selects accepted identities
whose source proof is refreshed during the scan.
"""

from __future__ import annotations

import hashlib
import json
from dataclasses import dataclass
from pathlib import Path
from typing import Mapping, Sequence

from .ast_schema import (
    BARRIER_KEYS,
    is_condition_node,
    is_read_only_condition as _read_only_condition_expression,
    is_read_only_expr as _read_only_expression,
    slot_token_name,
)
from .primitives import child_pointer as _child
from .story_io import join_story
from .core import ImportValidationError, resolve_pointer
from .structured_templates import canonical_structure_fingerprint


_HARD_BOUNDARIES = BARRIER_KEYS - {"divert", "get", "func"}
_CANDIDATE_CONTROLS = frozenset({"action", "divert", "doFuncs", "return"})


@dataclass(frozen=True)
class BranchLeaf:
    path: str
    text: str
    branch: str


@dataclass(frozen=True)
class BranchTailDivert:
    path: str
    destination: str
    branch: str


@dataclass(frozen=True)
class BranchFlushWindow:
    document: str
    source_pointer: str
    window: tuple[int, int]
    source_fingerprint: str
    leaves: tuple[BranchLeaf, ...]
    tail_diverts: tuple[str, ...]
    branch_paths: tuple[str, ...]
    branch_tail_diverts: tuple[BranchTailDivert, ...] = ()


@dataclass(frozen=True)
class BranchFlushExclusion:
    document: str
    source_pointer: str
    window: tuple[int, int]
    reason: str
    source_fingerprint: str | None = None


@dataclass(frozen=True)
class BranchFlushAudit:
    accepted: tuple[BranchFlushWindow, ...]
    excluded: tuple[BranchFlushExclusion, ...]
    inventory_drift: tuple[str, ...] = ()
    # The current-source inventory is always rebuilt from ``documents``.  Keep
    # both digests on the audit so callers can distinguish that diagnostic
    # value from the persisted/frozen inventory used as provenance.  The
    # latter is deliberately optional because source-only callers may not
    # provide a frozen inventory at all.
    current_inventory_digest: str = ""
    frozen_inventory_digest: str | None = None

    # Short aliases make the diagnostic names convenient for report builders
    # while retaining the unambiguous inventory-qualified fields above.
    @property
    def current_digest(self) -> str:
        return self.current_inventory_digest

    @property
    def frozen_digest(self) -> str | None:
        return self.frozen_inventory_digest

    @property
    def inventory_diagnostic(self) -> dict[str, object]:
        """Return explicit current/frozen digest evidence for reports.

        This is intentionally a diagnostic view; it does not turn a stale
        frozen inventory into an accepted runtime source.  Consumers that
        publish records must still bind each identity to the frozen rows.
        """

        return {
            "current_digest": self.current_inventory_digest,
            "frozen_digest": self.frozen_inventory_digest,
            # ``None`` means no frozen provenance was supplied; it is not a
            # source/inventory mismatch.
            "matched": (
                None
                if self.frozen_inventory_digest is None
                else self.current_inventory_digest == self.frozen_inventory_digest
            ),
        }

    @property
    def verification_status(self) -> str:
        """Return the strict status of the current/frozen inventory comparison."""

        return (
            "verified"
            if (
                self.frozen_inventory_digest is not None
                and self.current_inventory_digest == self.frozen_inventory_digest
                and not self.inventory_drift
            )
            else "unresolved"
        )

    @property
    def verification_passed(self) -> bool:
        """Return whether every frozen inventory diagnostic comparison passed."""

        return self.verification_status == "verified"

    @property
    def coverage(self) -> dict[str, int]:
        return {"accepted": len(self.accepted), "excluded": len(self.excluded)}


@dataclass(frozen=True)
class BranchFlushCandidate:
    document: str
    source_pointer: str
    window: tuple[int, int]
    source_fingerprint: str


@dataclass(frozen=True)
class BranchFlushTemplate:
    original: str
    leaf_tokens: tuple[tuple[BranchLeaf, str], ...]


def _collect_render(
    value: object,
    pointer: str,
    branch: str,
    blocks: Mapping[str, object],
    index_offset: int = 0,
) -> tuple[
    tuple[BranchLeaf, ...],
    tuple[BranchTailDivert, ...],
    tuple[str, ...],
    str | None,
]:
    if isinstance(value, str):
        if value == "":
            # An empty source string carries branch presence but no text
            # identity.  Keeping it out of ``leaves`` prevents downstream
            # template/registry code from inventing a slot for no output.
            return (), (), (branch,), None
        return (BranchLeaf(pointer, value, branch),), (), (branch,), None
    if not isinstance(value, list):
        return (), (), (), "non-render-node"
    if not value:
        # Explicitly empty ``then``/``otherwise`` arrays are real execution
        # branches.  Preserve their path even though they have no leaves or
        # tail divert metadata.
        return (), (), (branch,), None
    leaves: list[BranchLeaf] = []
    exits: list[BranchTailDivert] = []
    branches: list[str] = []
    for index, item in enumerate(value):
        item_pointer = _child(pointer, index + index_offset)
        if isinstance(item, str):
            if item == "":
                # Keep the execution branch visible while withholding an
                # empty string from the leaf/slot identity stream.
                branches.append(branch)
                continue
            leaves.append(BranchLeaf(item_pointer, item, branch))
            branches.append(branch)
            continue
        if not isinstance(item, dict):
            return (), (), (), "non-render-node"
        keys = set(item)
        if keys & _HARD_BOUNDARIES:
            return (), (), (), f"hard-control-boundary:{sorted(keys & _HARD_BOUNDARIES)[0]}"
        if "divert" in item:
            if keys != {"divert"} or not isinstance(item["divert"], str):
                return (), (), (), "invalid-divert"
            if index != len(value) - 1:
                return (), (), (), "non-tail-divert"
            # A terminal divert is a real branch frontier even when this
            # execution path rendered no text.  Keep that branch in the
            # frontier metadata so capture/registry consumers can represent
            # the locked exit without fabricating a leaf token.
            branches.append(branch)
            exits.append(BranchTailDivert(item_pointer, item["divert"], branch))
            continue
        if not is_condition_node(item):
            return (), (), (), "unsupported-control-node"
        if not _read_only_condition_expression(item["condition"], blocks):
            return (), (), (), "non-read-only-condition"
        for label in ("then", "otherwise"):
            if label not in item:
                continue
            child_leaves, child_exits, child_branches, error = _collect_render(
                item[label], _child(item_pointer, label), f"{branch}/{label}", blocks
            )
            if error is not None:
                return (), (), (), error
            leaves.extend(child_leaves)
            exits.extend(child_exits)
            branches.extend(child_branches)
        # A nested branch may terminate one of its paths with a tail divert.
        # Once that happens, any sibling after this condition is only reached
        # on a different execution path.  Keeping it in this list would make
        # the source window cross an unexecuted branch/divert.  A condition at
        # the end of the list is safe: its terminal exits remain metadata for
        # the branch-flush router and no later source text is absorbed.
        if exits and index != len(value) - 1:
            # Keep the historical hard-boundary classification for an outer
            # condition whose branch already exits through a divert.
            return (), (), (), "hard-control-boundary:divert"
    return tuple(leaves), tuple(exits), tuple(sorted(set(branches))), None


def _record(raw: object, label: str) -> tuple[str, str, tuple[int, int], str | None, str | None]:
    if not isinstance(raw, Mapping):
        raise ImportValidationError(f"branch-flush {label} entry must be an object")
    document = raw.get("document")
    pointer = raw.get("source_pointer")
    window = raw.get("window")
    if not isinstance(document, str) or not isinstance(pointer, str) or not isinstance(window, list) or len(window) != 2:
        raise ImportValidationError(f"branch-flush {label} entry is invalid")
    start, end = window
    if isinstance(start, bool) or isinstance(end, bool) or not isinstance(start, int) or not isinstance(end, int) or start < 0 or end <= start:
        raise ImportValidationError(f"branch-flush {label} window is invalid")
    fingerprint = raw.get("source_fingerprint")
    reason = raw.get("reason")
    if fingerprint is not None and not isinstance(fingerprint, str):
        raise ImportValidationError(f"branch-flush {label} fingerprint is invalid")
    if reason is not None and not isinstance(reason, str):
        raise ImportValidationError(f"branch-flush {label} reason is invalid")
    return document, pointer, (start, end), fingerprint, reason


def load_story_documents(source_root: Path) -> dict[str, object]:
    """Join the two authoritative split story files below ``source_root``.

    Branch-window verification intentionally has no Reference.json or sibling
    unpack fallback: the configured build source is the authority being
    audited and later published.
    """

    root = Path(source_root).resolve(strict=True)
    documents: dict[str, object] = {}
    for number in (1, 2):
        tree = root / f"s{number}_stub"
        main_path = tree / f"Sorcery{number}.json"
        ink_path = tree / f"Sorcery{number}.inkcontent"
        if not main_path.is_file():
            raise ImportValidationError(f"missing authoritative story source: {main_path}")
        if not ink_path.is_file():
            raise ImportValidationError(f"missing authoritative story source: {ink_path}")
        try:
            main = json.loads(main_path.read_text(encoding="utf-8"))
            indexed = main.get("indexed-content") if isinstance(main, Mapping) else None
            if not isinstance(indexed, Mapping) or indexed.get("filename") != ink_path.name:
                raise ImportValidationError(f"invalid indexed-content in {main_path}")
            documents[f"s{number}"] = join_story(main, ink_path.read_bytes())
        except ImportValidationError:
            raise
        except (OSError, UnicodeError, json.JSONDecodeError, ValueError) as exc:
            raise ImportValidationError(f"invalid authoritative story source: {main_path}") from exc
    return documents


def _contains_candidate_control(value: object) -> bool:
    if isinstance(value, Mapping):
        return bool(set(value) & _CANDIDATE_CONTROLS) or any(
            _contains_candidate_control(child) for child in value.values()
        )
    if isinstance(value, list):
        return any(_contains_candidate_control(child) for child in value)
    return False


def _is_candidate_prefix(value: object) -> bool:
    return isinstance(value, str) and bool(value.replace("<br>", "").strip())


def scan_branch_flush_candidates(
    documents: Mapping[str, object],
) -> tuple[BranchFlushCandidate, ...]:
    """Reproduce the complete v1 candidate universe from joined story ASTs."""
    return _scan_branch_candidates(documents, require_flush_control=True)


def scan_branch_body_candidates(documents: Mapping[str, object]) -> tuple[BranchFlushCandidate, ...]:
    """Find review windows for every condition following visible source text."""
    return _scan_branch_candidates(documents, require_flush_control=False)


def _scan_branch_candidates(
    documents: Mapping[str, object], *, require_flush_control: bool,
) -> tuple[BranchFlushCandidate, ...]:
    candidates: list[BranchFlushCandidate] = []

    def visit(document_id: str, value: object, pointer: str) -> None:
        if isinstance(value, list):
            for index, item in enumerate(value):
                if (
                    index > 0
                    and isinstance(item, Mapping)
                    and "condition" in item
                    and _is_candidate_prefix(value[index - 1])
                    and (not require_flush_control or _contains_candidate_control(item))
                ):
                    start = index - 1
                    while start > 0 and isinstance(value[start - 1], str):
                        start -= 1
                    window = (start, index + 1)
                    candidates.append(BranchFlushCandidate(
                        document_id,
                        pointer,
                        window,
                        canonical_structure_fingerprint(value[start : index + 1]),
                    ))
                visit(document_id, item, _child(pointer, index))
            return
        if isinstance(value, Mapping):
            for key, child in value.items():
                visit(document_id, child, _child(pointer, key))

    for document_id, document in documents.items():
        if not isinstance(document_id, str) or not isinstance(document, Mapping):
            raise ImportValidationError("branch-flush story document is invalid")
        stitches = document.get("stitches")
        if not isinstance(stitches, Mapping):
            raise ImportValidationError(f"branch-flush document has no joined stitches: {document_id}")
        visit(document_id, stitches, "/stitches")
    ordered = sorted(candidates, key=lambda item: (item.document, item.source_pointer, item.window))
    identities = [(item.document, item.source_pointer, item.window) for item in ordered]
    if len(identities) != len(set(identities)):
        raise ImportValidationError("duplicate branch-flush scanned candidate")
    return tuple(ordered)


def _inspect_window(
    document_id: str,
    document: Mapping[str, object],
    source_pointer: str,
    window: tuple[int, int],
) -> tuple[BranchFlushWindow | None, str | None]:
    try:
        content = resolve_pointer(document, source_pointer)
    except (KeyError, IndexError, TypeError, ValueError) as exc:
        raise ImportValidationError(
            f"branch-flush source pointer is missing: {document_id}{source_pointer}"
        ) from exc
    if not isinstance(content, list) or window[1] > len(content):
        raise ImportValidationError(f"branch-flush window is stale: {document_id}{source_pointer}")
    node = content[window[0] : window[1]]
    fingerprint = canonical_structure_fingerprint(node)
    blocks = document.get("buildingBlocks", {})
    leaves, exits, branches, error = _collect_render(
        node,
        source_pointer,
        "root",
        blocks if isinstance(blocks, Mapping) else {},
        window[0],
    )
    if error is not None or not leaves:
        return None, error or "no-continuous-text-window"
    return BranchFlushWindow(
        document_id,
        source_pointer,
        window,
        fingerprint,
        leaves,
        tuple(exit.destination for exit in exits),
        branches,
        exits,
    ), None


def build_branch_flush_inventory(
    documents: Mapping[str, object], frozen_inventory: Mapping[str, object] | None = None,
) -> dict[str, object]:
    """Refresh source details for the supplied inventory, or scan source-only candidates."""
    accepted_identities: set[tuple[str, str, tuple[int, int]]] = set()
    if isinstance(frozen_inventory, Mapping):
        records = frozen_inventory.get("accepted", ())
        if isinstance(records, Sequence) and not isinstance(records, (str, bytes)):
            accepted_identities = {_record(raw, "accepted")[:3] for raw in records}
    accepted: list[dict[str, object]] = []
    excluded: list[dict[str, object]] = []
    seen_accepted: set[tuple[str, str, tuple[int, int]]] = set()
    for candidate in scan_branch_flush_candidates(documents):
        document = documents[candidate.document]
        proved, reason = _inspect_window(
            candidate.document, document, candidate.source_pointer, candidate.window
        )
        record: dict[str, object] = {
            "document": candidate.document,
            "source_pointer": candidate.source_pointer,
            "window": list(candidate.window),
            "source_fingerprint": candidate.source_fingerprint,
        }
        identity = (candidate.document, candidate.source_pointer, candidate.window)
        admitted = proved is not None if frozen_inventory is None else identity in accepted_identities
        if admitted:
            if reason is not None or proved is None:
                raise ImportValidationError(
                    f"frozen branch-flush accepted window is unsafe: {candidate.document}{candidate.source_pointer}: {reason}"
                )
            seen_accepted.add(identity)
            accepted.append(record)
        else:
            # Keep the source-derived reason for diagnostics; the frozen
            # boundary decides eligibility independently of that reason.
            record["reason"] = reason or "abi-not-proven"
            excluded.append(record)
    if accepted_identities - seen_accepted:
        raise ImportValidationError("frozen branch-flush accepted candidate is missing")
    return {
        "schema_version": 1,
        "summary": {"accepted": len(accepted), "excluded": len(excluded)},
        "accepted": accepted,
        "excluded": excluded,
    }


def _inventory_drift(
    inventory: object,
    current: Mapping[str, object],
) -> tuple[str, ...]:
    """Summarize persisted-inventory drift without rejecting current source."""
    if not isinstance(inventory, Mapping):
        return ("inventory-unavailable",)
    old: dict[tuple[str, str, tuple[int, int]], tuple[str, str | None, str | None]] = {}
    drift: list[str] = []
    for label in ("accepted", "excluded"):
        records = inventory.get(label)
        if not isinstance(records, Sequence) or isinstance(records, (str, bytes)):
            drift.append(f"invalid-{label}")
            continue
        for raw in records:
            try:
                document, pointer, window, fingerprint, reason = _record(raw, label)
            except ImportValidationError:
                drift.append(f"invalid-{label}-record")
                continue
            identity = (document, pointer, window)
            if identity in old:
                drift.append("duplicate-record")
                continue
            old[identity] = (label, fingerprint, reason)
    fresh: dict[tuple[str, str, tuple[int, int]], tuple[str, str | None, str | None]] = {}
    for label in ("accepted", "excluded"):
        for raw in current[label]:
            identity = (raw["document"], raw["source_pointer"], tuple(raw["window"]))
            fresh[identity] = (label, raw.get("source_fingerprint"), raw.get("reason"))
    missing = fresh.keys() - old.keys()
    extra = old.keys() - fresh.keys()
    changed_classification = 0
    changed_fingerprint = 0
    changed_reason = 0
    for identity in fresh.keys() & old.keys():
        old_label, old_fingerprint, old_reason = old[identity]
        label, fingerprint, reason = fresh[identity]
        changed_classification += old_label != label
        changed_fingerprint += old_fingerprint != fingerprint
        changed_reason += old_reason != reason
    if missing:
        drift.append(f"missing:{len(missing)}")
    if extra:
        drift.append(f"extra:{len(extra)}")
    if changed_classification:
        drift.append(f"classification:{changed_classification}")
    if changed_fingerprint:
        drift.append(f"fingerprint:{changed_fingerprint}")
    if changed_reason:
        drift.append(f"reason:{changed_reason}")
    if inventory.get("summary") != current["summary"]:
        drift.append("summary")
    if inventory.get("schema_version") != current.get("schema_version"):
        drift.append("schema")
    # Identity/classification drift is useful detail, but callers also need a
    # single explicit signal that the persisted inventory is not byte-for-byte
    # the canonical current-source inventory.  Keep this diagnostic separate
    # from the fail-closed provenance checks performed by consumers that bind
    # records back to the frozen rows.
    frozen_digest = _safe_inventory_digest(inventory)
    if frozen_digest is None:
        drift.append("digest-unavailable")
    elif frozen_digest != inventory_digest(current):
        drift.append("digest")
    return tuple(sorted(set(drift)))


def audit_branch_flush(document: object, frozen_inventory: Mapping[str, object] | None = None) -> BranchFlushAudit:
    """Classify current windows and report drift against the supplied inventory."""
    documents = (
        {"document": document}
        if isinstance(document, Mapping) and ("stitches" in document or "buildingBlocks" in document)
        else document
        if isinstance(document, Mapping) and all(isinstance(key, str) for key in document)
        else {"document": document}
    )
    current = build_branch_flush_inventory(documents, frozen_inventory)
    accepted: list[BranchFlushWindow] = []
    for raw in current["accepted"]:
        document_id, pointer, window, _, _ = _record(raw, "accepted")
        source = documents.get(document_id)
        proved, reason = _inspect_window(document_id, source, pointer, window)
        if reason is not None or proved is None:
            raise ImportValidationError(f"branch-flush current classification is inconsistent: {document_id}{pointer}")
        accepted.append(proved)
    excluded: list[BranchFlushExclusion] = []
    for raw in current["excluded"]:
        document_id, pointer, window, fingerprint, reason = _record(raw, "excluded")
        excluded.append(BranchFlushExclusion(document_id, pointer, window, reason or "unsupported-control-node", fingerprint))
    current_digest = inventory_digest(current)
    frozen_digest = _safe_inventory_digest(frozen_inventory)
    return BranchFlushAudit(
        tuple(accepted),
        tuple(excluded),
        _inventory_drift(frozen_inventory, current),
        current_digest,
        frozen_digest,
    )


def classify_branch_flush_window(
    document: Mapping[str, object], source_pointer: str, window: Sequence[int]
) -> BranchFlushWindow:
    """Classify one candidate for tests and inventory-generation tooling."""
    if (
        len(window) != 2
        or isinstance(window[0], bool)
        or isinstance(window[1], bool)
        or not isinstance(window[0], int)
        or not isinstance(window[1], int)
        or window[0] < 0
        or window[1] <= window[0]
    ):
        raise ImportValidationError("branch-flush window is invalid")
    proved, reason = _inspect_window(
        "document", document, source_pointer, (window[0], window[1])
    )
    if reason is not None or proved is None:
        raise ImportValidationError(
            f"branch-flush accepted window is unsafe: document{source_pointer}: {reason}"
        )
    return proved


def reprove_branch_flush_window(
    window: BranchFlushWindow, document: Mapping[str, object]
) -> BranchFlushWindow:
    """Bind an observation to its exact current AST, without executing it.

    Runtime v1 leaf/capture fields are an independent contract from complete
    review-parent slots.  A caller cannot authorize their migration using only
    a matching pointer or the old scaffold's English text.
    """
    if not isinstance(window, BranchFlushWindow) or not isinstance(document, Mapping):
        raise ImportValidationError("branch-flush source proof is invalid")
    current, reason = _inspect_window(
        window.document, document, window.source_pointer, window.window
    )
    if reason is not None or current is None or current != window:
        raise ImportValidationError("branch-flush source proof differs from current AST")
    return current


def _leaf_name(text: str) -> str:
    words = [word for word in text.replace("<br>", " ").split() if any(char.isalnum() for char in word)]
    cleaned = ["".join(char for char in word if char.isalnum()) for word in words]
    words = [word for word in cleaned if word][:4]
    return "".join(word[:1].upper() + word[1:] for word in words) or "ReadableLeaf"


def branch_flush_template(window: BranchFlushWindow) -> BranchFlushTemplate:
    """Make the ParaTranz sentinel from leaves only, with deterministic names."""
    tokens: list[tuple[BranchLeaf, str]] = []
    for number, leaf in enumerate(window.leaves, 1):
        tokens.append((leaf, f"⟦{_leaf_name(leaf.text)}:{number:02d}⟧"))
    return BranchFlushTemplate("".join(token for _, token in tokens), tuple(tokens))


def inventory_digest(inventory: Mapping[str, object]) -> str:
    return hashlib.sha256(json.dumps(inventory, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode("utf-8")).hexdigest()


def _safe_inventory_digest(inventory: object) -> str | None:
    """Return a canonical digest when a diagnostic input is serializable."""

    if not isinstance(inventory, Mapping):
        return None
    try:
        return inventory_digest(inventory)
    except (TypeError, ValueError, UnicodeError):
        # Inventory shape/record validation is reported independently by
        # ``_inventory_drift``.  A malformed diagnostic payload must not hide
        # the current-source audit behind a JSON serialization exception.
        return None


__all__ = (
    "BranchFlushAudit", "BranchFlushCandidate", "BranchFlushExclusion", "BranchFlushTemplate",
    "BranchFlushWindow", "BranchLeaf", "BranchTailDivert",
    "audit_branch_flush", "branch_flush_template", "build_branch_flush_inventory",
    "classify_branch_flush_window", "inventory_digest",
    "load_story_documents", "reprove_branch_flush_window", "scan_branch_body_candidates", "scan_branch_flush_candidates",
)


def _readonly(value: object, blocks: Mapping[str, object], visiting: set[str]) -> bool:
    return _read_only_expression(value, blocks, visiting, mode="body")


def _building_block_slot_name(target: object) -> str:
    return slot_token_name(target, style="building-block")


