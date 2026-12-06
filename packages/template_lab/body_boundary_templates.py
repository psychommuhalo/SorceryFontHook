"""Source-only exact-window models for body render boundaries.

The models in this module intentionally stop at authoritative source evidence.
They do not create executable ASTs, runtime routes, or publication artifacts.
"""

from __future__ import annotations

import hashlib
import json
import re
from copy import deepcopy
from dataclasses import dataclass
from typing import Any, Callable, Mapping, Sequence

from packages.packager.ast_schema import is_condition_node, is_render_node
from packages.packager.core import ImportValidationError, _pointer_tokens, canonical_pointer, resolve_pointer
from packages.packager.structured_templates import canonical_structure_fingerprint
from packages.packager.primitives import child_pointer


_HEX64 = re.compile(r"[0-9a-f]{64}\Z")

# Paragraph markup is fixed text, even when stored in a separate AST string.
BODY_SENTENCE_BOUNDARY = "<br><br>"

def _canonical_json_bytes(value: object) -> bytes:
    return json.dumps(
        value,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        allow_nan=False,
    ).encode("utf-8")


def _validate_pointer(pointer: object, *, allow_root: bool = True) -> str:
    if not isinstance(pointer, str):
        raise TypeError("source_pointer must be a string")
    if not allow_root and pointer == "":
        raise ValueError("source_pointer must not be empty")
    _pointer_tokens(pointer)
    return pointer


_EXECUTION_PATH = re.compile(r"root(?:/(?:then|otherwise|tag|cycle|random|sequence|0|[1-9][0-9]*))*\Z")


def _validate_window(window: object) -> tuple[int, int]:
    if not isinstance(window, tuple) or len(window) != 2:
        raise TypeError("window must be a two-item tuple")
    start, end = window
    if isinstance(start, bool) or isinstance(end, bool) or not isinstance(start, int) or not isinstance(end, int):
        raise TypeError("window bounds must be integers")
    if start < 0 or end <= start:
        raise ValueError("window must satisfy start >= 0 and end > start")
    return start, end


def source_member_pointers(document: object, pointer: str, window: tuple[int, int]) -> dict[str, str]:
    """Collect the source string at each visible member pointer in a body window."""
    source = resolve_pointer(document, pointer)
    if not isinstance(source, list):
        raise ImportValidationError("review root source window is not a list")
    start, end = window
    if start < 0 or end > len(source):
        raise ImportValidationError("review root source window is unavailable")
    result: dict[str, str] = {}

    def visit(node: object, path: str) -> None:
        if isinstance(node, str):
            if node:
                result[path] = node
        elif isinstance(node, list):
            for index, value in enumerate(node):
                visit(value, child_pointer(path, index))
        elif isinstance(node, Mapping):
            if "buildingBlock" in node:
                return
            kinds = [key for key in ("condition", "sequence", "cycle", "random") if key in node]
            if len(kinds) != 1:
                raise ImportValidationError("review root source member has ambiguous AST container")
            kind = kinds[0]
            if kind == "condition":
                for branch in ("then", "otherwise"):
                    if branch in node:
                        visit(node[branch], child_pointer(path, branch))
            elif isinstance(node[kind], list):
                visit(node[kind], child_pointer(path, kind))
            else:
                raise ImportValidationError("review root source member alternatives are malformed")
        else:
            raise ImportValidationError("review root source member has unknown AST value")

    for index in range(start, end):
        visit(source[index], child_pointer(pointer, index))
    return result


def is_body_sentence_boundary(value: object) -> bool:
    """Identify standalone paragraph markup, not an AST execution boundary.

    The comparison is intentionally exact.  A literal such as
    ``"Before<br><br>After"`` has one source occurrence and therefore cannot be
    represented by two JSON-list window identities without inventing a
    pointer; callers must keep it as one fixed literal.
    """

    return isinstance(value, str) and value == BODY_SENTENCE_BOUNDARY


def is_body_dynamic_leaf(value: object) -> bool:
    """Return whether ``value`` is one direct dynamic body leaf.

    A paragraph marker is a literal source node even though it contains HTML
    syntax; it is therefore rejected before any mapping/render checks.  The
    predicate only recognizes source shapes whose identity can be addressed
    by a JSON pointer.  It never evaluates alternatives or conditions.
    """

    if not isinstance(value, Mapping):
        return False
    if is_condition_node(value) or is_render_node(value) is not None:
        return True
    return (set(value) == {"buildingBlock", "params"}
            and isinstance(value["buildingBlock"], str))


def body_dynamic_leaf_indices(source_window: Sequence[object]) -> tuple[int, ...]:
    """Return direct dynamic-leaf indexes in ``source_window``.

    Standalone ``<br><br>`` nodes and every other literal remain fixed
    skeleton material.  The indexes are relative to ``source_window`` (the
    caller adds the window start when constructing absolute JSON pointers).
    """

    if isinstance(source_window, (str, bytes, bytearray)) or not isinstance(source_window, Sequence):
        raise TypeError("source_window must be a non-string sequence")
    return tuple(index for index, value in enumerate(source_window) if is_body_dynamic_leaf(value))


def has_body_visible_output(value: object) -> bool:
    """Test visible source shape, never a predicate or selected branch.

    A control-only condition is not a body slot. Selector/BB invocations remain
    opaque visible references even when their alternatives/closure need a
    runtime probe; source-only review must not drop them for that reason.
    """
    if isinstance(value, str):
        return bool(value)
    if isinstance(value, list):
        return any(has_body_visible_output(item) for item in value)
    if not isinstance(value, Mapping):
        return False
    if is_condition_node(value):
        return any(has_body_visible_output(value.get(label)) for label in ("then", "otherwise"))
    return is_body_dynamic_leaf(value)


def render_body_window_skeleton(
    source_window: Sequence[object],
    dynamic_tokens: Mapping[int, str],
) -> str:
    """Render a fixed body skeleton while substituting direct dynamic leaves.

    Literal nodes are copied byte-for-byte, including every standalone
    ``<br><br>`` marker.  ``dynamic_tokens`` is keyed by source-window-relative
    index; missing or extra entries are rejected so a caller cannot silently
    drop a fixed fragment or invent a leaf.
    """

    if isinstance(source_window, (str, bytes, bytearray)) or not isinstance(source_window, Sequence):
        raise TypeError("source_window must be a non-string sequence")
    if not isinstance(dynamic_tokens, Mapping):
        raise TypeError("dynamic_tokens must be a mapping")
    normalized: dict[int, str] = {}
    for index, token in dynamic_tokens.items():
        if isinstance(index, bool) or not isinstance(index, int) or index < 0 or index >= len(source_window):
            raise ValueError("dynamic token index is outside source window")
        if not isinstance(token, str) or not token:
            raise ValueError("dynamic token must be a non-empty string")
        normalized[index] = token
    expected = set(body_dynamic_leaf_indices(source_window))
    if set(normalized) != expected:
        raise ValueError("dynamic token indexes must match source dynamic leaves")
    parts: list[str] = []
    for index, value in enumerate(source_window):
        if index in normalized:
            parts.append(normalized[index])
        elif isinstance(value, str):
            parts.append(value)
        else:
            raise ValueError(f"source window contains an unrecognized non-literal at index {index}")
    return "".join(parts)


def body_boundary_indices(source_window: Sequence[object]) -> tuple[int, ...]:
    """Return source-list indexes containing standalone paragraph breaks.

    These indexes describe markup only; they do not divide template ownership.
    """

    if isinstance(source_window, (str, bytes, bytearray)) or not isinstance(source_window, Sequence):
        raise TypeError("source_window must be a non-string sequence")
    return tuple(index for index, value in enumerate(source_window) if is_body_sentence_boundary(value))


def split_body_window_ranges(source_window: Sequence[object]) -> tuple[tuple[int, int], ...]:
    """Keep an already bounded render window whole, including HTML literals."""

    if isinstance(source_window, (str, bytes, bytearray)) or not isinstance(source_window, Sequence):
        raise TypeError("source_window must be a non-string sequence")
    return ((0, len(source_window)),) if source_window else ()


@dataclass(frozen=True)
class BodyWindowIdentity:
    document_id: str
    source_pointer: str
    window: tuple[int, int]
    execution_path: str

    def __post_init__(self) -> None:
        if not isinstance(self.document_id, str) or not self.document_id:
            raise ValueError("document_id must be a non-empty string")
        _validate_pointer(self.source_pointer)
        _validate_window(self.window)
        if not isinstance(self.execution_path, str) or not _EXECUTION_PATH.fullmatch(self.execution_path):
            raise ValueError("execution_path has unstable syntax")

    @property
    def canonical_record(self) -> dict[str, object]:
        return canonical_identity_record(self)

    @property
    def canonical_bytes(self) -> bytes:
        return canonical_identity_bytes(self)

    @property
    def canonical_sha256(self) -> str:
        return canonical_identity_sha256(self)


def canonical_identity_record(identity: BodyWindowIdentity) -> dict[str, object]:
    """Return the four-field canonical identity record.

    ``boundary_kind`` and all descriptive metadata are deliberately excluded.
    """

    if not isinstance(identity, BodyWindowIdentity):
        raise TypeError("identity must be BodyWindowIdentity")
    start, end = identity.window
    return {
        "document_id": identity.document_id,
        "source_pointer": identity.source_pointer,
        "window": [start, end],
        "execution_path": identity.execution_path,
    }


def canonical_identity_bytes(identity: BodyWindowIdentity) -> bytes:
    return _canonical_json_bytes(canonical_identity_record(identity))


def canonical_identity_sha256(identity: BodyWindowIdentity) -> str:
    return hashlib.sha256(canonical_identity_bytes(identity)).hexdigest()


@dataclass(frozen=True)
class BodySlot:
    number: int
    token: str
    absolute_pointer: str
    behavior: str
    nullable: bool
    source_expression: str

    def __post_init__(self) -> None:
        if isinstance(self.number, bool) or not isinstance(self.number, int) or self.number < 1:
            raise ValueError("slot number must be a positive integer")
        if not isinstance(self.token, str) or not self.token:
            raise ValueError("slot token must be a non-empty string")
        _validate_pointer(self.absolute_pointer)
        if not isinstance(self.behavior, str) or not self.behavior:
            raise ValueError("slot behavior must be a non-empty string")
        if not isinstance(self.nullable, bool):
            raise TypeError("slot nullable must be a boolean")
        if not isinstance(self.source_expression, str):
            raise TypeError("slot source_expression must be a string")


@dataclass(frozen=True)
class BodyTemplateCandidate:
    identity: BodyWindowIdentity
    boundary_kind: str
    category: str
    owner: str
    relative_path: str
    key: str
    original: str
    source_expression: str
    source_fingerprint: str
    window_sha256: str
    source_tree_sha256: str
    slots: tuple[BodySlot, ...] = ()
    child_identities: tuple[BodyWindowIdentity, ...] = ()
    source_ordinal: tuple[int, ...] = ()
    evidence_scope: str = "source-only"
    runtime_probe_evidence_bound: bool = False
    runtime_publication_claim: bool = False
    emitted: bool = False
    runtime_runnable: bool = False
    source_only: bool = True
    publication: str = "review-only"
    runtime_probe_status: str = "not-probed"
    source_guards: tuple[Mapping[str, object], ...] = ()

    def __post_init__(self) -> None:
        if not isinstance(self.identity, BodyWindowIdentity):
            raise TypeError("identity must be BodyWindowIdentity")
        if self.identity.document_id not in {"s1", "s2"}:
            raise ValueError("identity document_id must be s1 or s2")
        for field in ("boundary_kind", "category"):
            value = getattr(self, field)
            if not isinstance(value, str) or not value:
                raise ValueError(f"{field} must be a non-empty string")
        if self.owner not in {"s1", "s2"}:
            raise ValueError("owner must be s1 or s2")
        if self.owner != self.identity.document_id:
            raise ValueError("owner must match identity document_id")
        for field in ("relative_path", "key"):
            value = getattr(self, field)
            if not isinstance(value, str) or not value:
                raise ValueError(f"{field} must be a non-empty string")
        if not isinstance(self.original, str) or not isinstance(self.source_expression, str):
            raise TypeError("candidate text fields must be strings")
        for field in ("source_fingerprint", "window_sha256", "source_tree_sha256"):
            value = getattr(self, field)
            if not isinstance(value, str) or not _HEX64.fullmatch(value):
                raise ValueError(f"{field} must be a lowercase SHA-256 hex digest")
        if not isinstance(self.slots, tuple) or not all(isinstance(slot, BodySlot) for slot in self.slots):
            raise TypeError("slots must be a tuple of BodySlot")
        if not self.slots:
            raise ValueError("slots must be non-empty")
        if len({slot.number for slot in self.slots}) != len(self.slots):
            raise ValueError("slot numbers must be unique")
        if len({slot.token for slot in self.slots}) != len(self.slots):
            raise ValueError("slot tokens must be unique")
        if len({slot.absolute_pointer for slot in self.slots}) != len(self.slots):
            raise ValueError("slot absolute pointers must be unique")
        if not isinstance(self.child_identities, tuple) or not all(isinstance(item, BodyWindowIdentity) for item in self.child_identities):
            raise TypeError("child_identities must be a tuple of BodyWindowIdentity")
        if not isinstance(self.source_ordinal, tuple) or not all(type(item) is int and item >= 0 for item in self.source_ordinal):
            raise TypeError("source_ordinal must be a tuple of non-negative integers")
        if (not isinstance(self.source_guards, tuple) or len(self.source_guards) > 1
                or not all(isinstance(guard, Mapping) and type(guard.get("source_index")) is int
                           and isinstance(guard.get("source_pointer"), str) for guard in self.source_guards)):
            raise ValueError("source guards must contain at most one source guard record")
        if self.evidence_scope != "source-only":
            raise ValueError("body candidates are source-only")
        for field in ("runtime_probe_evidence_bound", "runtime_publication_claim", "emitted", "runtime_runnable"):
            if getattr(self, field) is not False:
                raise ValueError(f"{field} is forbidden for source-only candidates")
        if self.source_only is not True:
            raise ValueError("source_only must be true")
        if self.publication != "review-only" or self.runtime_probe_status != "not-probed":
            raise ValueError("body candidates cannot claim publication or runtime probing")

    @property
    def source_only_flags(self) -> dict[str, object]:
        """Stable publication-gate flags for source-only consumers."""
        return {
            "evidence_scope": self.evidence_scope,
            "runtime_probe_evidence_bound": self.runtime_probe_evidence_bound,
            "runtime_publication_claim": self.runtime_publication_claim,
            "emitted": self.emitted,
            "runtime_runnable": self.runtime_runnable,
            "source_only": self.source_only,
            "publication": self.publication,
            "runtime_probe_status": self.runtime_probe_status,
        }


def _canonical_hash(value: object) -> str:
    return hashlib.sha256(_canonical_json_bytes(value)).hexdigest()


def reproof_body_window(
    identity: BodyWindowIdentity,
    joined_documents: Mapping[str, object],
    strict_record: Mapping[str, object],
    validator: Callable[[BodyWindowIdentity, object, object], bool],
) -> dict[str, object]:
    """Re-resolve and strictly reprove exactly ``identity.window``."""

    if not isinstance(identity, BodyWindowIdentity):
        raise TypeError("identity must be BodyWindowIdentity")
    if not isinstance(strict_record, Mapping):
        raise TypeError("strict_record must be a mapping")
    if not callable(validator):
        raise TypeError("validator must be callable")
    if not isinstance(joined_documents, Mapping) or identity.document_id not in joined_documents:
        raise ValueError(f"unknown authoritative document: {identity.document_id}")
    document = joined_documents[identity.document_id]
    try:
        content = resolve_pointer(document, identity.source_pointer)
    except (ImportValidationError, KeyError, IndexError, TypeError, ValueError) as exc:
        raise ValueError(f"source pointer is stale: {identity.source_pointer}") from exc
    if not isinstance(content, list):
        raise ValueError("source pointer must resolve to a list")
    start, end = identity.window
    if end > len(content):
        raise ValueError("source window is stale")
    source_window = tuple(deepcopy(content[start:end]))
    window_sha = _canonical_hash(list(source_window))
    structure_fp = canonical_structure_fingerprint(list(source_window))
    _validate_strict_record(strict_record, identity, window_sha, structure_fp)
    try:
        accepted = validator(identity, document, deepcopy(source_window))
    except Exception as exc:
        raise ValueError("body window validator rejected source") from exc
    if accepted is not True:
        raise ValueError("body window validator must return True")
    source_tree_sha = strict_record["source_tree_sha256"]
    proof: dict[str, object] = {
        "identity": canonical_identity_record(identity),
        "source_window": deepcopy(source_window),
        "window": deepcopy(source_window),
        "window_canonical_sha256": window_sha,
        "window_structure_fingerprint": structure_fp,
        "source_tree_sha256": source_tree_sha,
    }
    return proof


def _validate_strict_record(
    strict_record: Mapping[str, object],
    identity: BodyWindowIdentity,
    window_sha: str,
    structure_fp: str,
) -> None:
    required = {
        "identity", "window_canonical_sha256", "window_structure_fingerprint", "source_tree_sha256",
        "evidence_scope", "runtime_probe_evidence_bound", "runtime_publication_claim", "emitted",
        "runtime_runnable", "source_only", "publication", "runtime_probe_status",
    }
    for field in required:
        if field not in strict_record:
            raise ValueError(f"strict record missing {field}")
    expected_identity = strict_record["identity"]
    if not isinstance(expected_identity, Mapping) or dict(expected_identity) != canonical_identity_record(identity):
        raise ValueError("strict record identity mismatch")
    for field, actual in (("window_canonical_sha256", window_sha), ("window_structure_fingerprint", structure_fp)):
        expected = strict_record[field]
        if not isinstance(expected, str) or not _HEX64.fullmatch(expected):
            raise ValueError(f"strict record {field} must be a lowercase SHA-256 hex digest")
        if expected != actual:
            raise ValueError(f"strict record {field} mismatch")
    source_tree = strict_record["source_tree_sha256"]
    if not isinstance(source_tree, str) or not _HEX64.fullmatch(source_tree):
        raise ValueError("strict record source_tree_sha256 must be a lowercase SHA-256 hex digest")
    fixed = {
        "evidence_scope": "source-only",
        "runtime_probe_evidence_bound": False,
        "runtime_publication_claim": False,
        "emitted": False,
        "runtime_runnable": False,
        "source_only": True,
        "publication": "review-only",
        "runtime_probe_status": "not-probed",
    }
    for field, expected in fixed.items():
        actual = strict_record[field]
        if type(actual) is not type(expected) or actual != expected:
            raise ValueError(f"strict record {field} is not source-only")


__all__ = (
    "BODY_SENTENCE_BOUNDARY",
    "BodyWindowIdentity",
    "BodySlot",
    "BodyTemplateCandidate",
    "body_boundary_indices",
    "body_dynamic_leaf_indices",
    "canonical_identity_record",
    "canonical_identity_bytes",
    "canonical_identity_sha256",
    "has_body_visible_output",
    "is_body_sentence_boundary",
    "is_body_dynamic_leaf",
    "reproof_body_window",
    "render_body_window_skeleton",
    "split_body_window_ranges",
)
