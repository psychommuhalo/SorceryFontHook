"""Shared registry schema, layout ancestry and fixed-literal ownership contracts."""

from __future__ import annotations

import re
from .core import TranslationRow
from .primitives import _pointer_tokens

from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from typing import TYPE_CHECKING, Any

from .primitives import ImportValidationError, exact_identity

if TYPE_CHECKING:
    from .structured_templates import TemplateSpec

ExactIdentity = tuple[str, str, str]
SCHEMA_V3 = "sorcery-localization-import-manifest/v3"


def template_relations(
    specs: Sequence[TemplateSpec],
) -> tuple[dict[str, str | None], dict[str, tuple[str, ...]], dict[str, str]]:
    """Infer lexical layout ancestry through non-template rendering wrappers."""
    parents: dict[str, str | None] = {}
    children = {spec.layout_id: [] for spec in specs}
    for child in specs:
        candidates = (
            (len(slot.source_pointer), parent.layout_id)
            for parent in specs
            if parent.layout_id != child.layout_id and parent.relative_path == child.relative_path
            for slot in parent.slots
            if child.source_pointer.startswith(slot.source_pointer + "/")
        )
        _, parent_id = max(candidates, default=(0, None))
        parents[child.layout_id] = parent_id
        if parent_id is not None:
            children[parent_id].append(child.layout_id)
    roots = {}
    for layout_id in parents:
        root = layout_id
        seen = set()
        while parents[root] is not None:
            if root in seen:
                raise ImportValidationError("template relation cycle")
            seen.add(root)
            root = parents[root]
        roots[layout_id] = root
    return parents, {key: tuple(sorted(values)) for key, values in children.items()}, roots


def root_only_closure_report(ownership: object) -> dict[str, object]:
    """Return truthful ownership closure data for callers and reports.

    Keeping this adapter here gives export/regeneration/reporting one public
    contract without requiring callers to know the concrete plan class.
    """

    method = getattr(ownership, "root_only_closure_report", None)
    if not callable(method):
        raise TypeError("ownership does not expose root-only closure report")
    value = method()
    if not isinstance(value, dict):
        raise TypeError("root-only closure report must be an object")
    return value


def _identity(value: object, label: str) -> ExactIdentity:
    exact = getattr(value, "exact_identity", None)
    if isinstance(exact, tuple) and len(exact) == 3:
        value = exact
    try:
        return exact_identity(value)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"{label} exact identity is invalid: {exc}") from exc


@dataclass(frozen=True)
class TemplateFixedLiteralViolation:
    """A fixed legacy row that escaped into output beside its template root."""

    template: ExactIdentity
    fixed_literal: ExactIdentity


def _owned_mapping(
    owned_fixed_literals: object,
) -> Mapping[object, Sequence[object]]:
    """Normalize a serialized mapping or a source-AST ownership plan.

    The plan is the only production authority.  Only ``absorbed`` claims are
    exposed here: preserved, ambiguous, excluded, and post-positive claims
    intentionally do not assert that a legacy carrier may be removed.
    """

    if isinstance(owned_fixed_literals, Mapping):
        return owned_fixed_literals
    claims = getattr(owned_fixed_literals, "claims", None)
    if claims is None:
        raise TypeError("ownership must be a mapping or FixedLiteralOwnershipPlan")
    result: dict[object, tuple[object, ...]] = {}
    for claim in claims:
        if getattr(claim, "disposition", None) != "absorbed":
            continue
        template = getattr(claim, "template", None)
        segments = getattr(claim, "segments", ())
        identities = tuple(
            getattr(segment, "identity")
            for segment in segments
            if isinstance(getattr(segment, "identity", None), tuple)
        )
        if template is not None and identities:
            result[template] = identities
    return result


def find_template_fixed_literal_violations(
    rows: Sequence[object],
    owned_fixed_literals: object,
) -> tuple[TemplateFixedLiteralViolation, ...]:
    """Find fixed rows that coexist with the root that owns them.

    ``owned_fixed_literals`` is deliberately explicit ownership metadata.  It
    must come from the source-window/ordering contract; this checker never
    guesses ownership from English text, prefixes, row position, or a
    translated string.  Dynamic leaves and shared BuildingBlock definitions
    therefore remain outside this rule unless the caller explicitly classifies
    them as fixed literals.
    """

    present = {_identity(row, "row") for row in rows}
    owned_fixed_literals = _owned_mapping(owned_fixed_literals)
    violations: list[TemplateFixedLiteralViolation] = []
    for raw_template, raw_literals in owned_fixed_literals.items():
        template = _identity(raw_template, "template")
        if template not in present:
            continue
        if not isinstance(raw_literals, Sequence) or isinstance(raw_literals, (str, bytes, bytearray)):
            raise ValueError("owned fixed literals must be a sequence")
        seen: set[ExactIdentity] = set()
        for index, raw_literal in enumerate(raw_literals):
            literal = _identity(raw_literal, f"owned fixed literal {index}")
            if literal in seen:
                raise ValueError(f"duplicate owned fixed literal identity: {literal!r}")
            seen.add(literal)
            if literal in present:
                violations.append(TemplateFixedLiteralViolation(template, literal))
    return tuple(violations)


def validate_no_template_fixed_literal_rows(
    rows: Sequence[object],
    owned_fixed_literals: object,
) -> None:
    """Raise when a template root and one of its fixed rows are both present."""

    violations = find_template_fixed_literal_violations(rows, owned_fixed_literals)
    if violations:
        first = violations[0]
        raise ValueError(
            "template root and fixed literal are emitted as independent rows: "
            f"template={first.template!r} fixed_literal={first.fixed_literal!r}"
        )


__all__ = (
    "ExactIdentity",
    "SCHEMA_V3",
    "TemplateFixedLiteralViolation",
    "find_template_fixed_literal_violations",
    "root_only_closure_report",
    "template_relations",
    "validate_no_template_fixed_literal_rows",
)


_BODY_ROOT_KEY_PART = re.compile(r"^(?P<start>\d+)-(?P<end>\d+)$")


_BODY_TOKEN = re.compile(r"⟦(?P<name>[A-Za-z0-9][A-Za-z0-9_]*):(?P<number>\d{2})⟧")


_BODY_EXECUTION_SEGMENT = frozenset(
    ("then", "otherwise", "tag", "cycle", "random", "sequence")
)


_BODY_EXECUTION_COMPONENT = re.compile(
    r"root(?:-(?:then|otherwise|tag|cycle|random|sequence|[0-9]+))*\Z"
)


_BODY_ROUTE_PREFIX = {"s1": "Sorcery1/", "s2": "Sorcery2/"}


_BODY_ROOT_SUFFIXES = (".__body_template__", ".__postpositive_template__")


def _body_parse_tokens(text: object) -> tuple[str, ...] | None:
    """Parse the reserved body-token grammar with contiguous unique numbers."""

    if not isinstance(text, str):
        return None
    matches = tuple(_BODY_TOKEN.finditer(text))
    if text.count("⟦") != len(matches) or text.count("⟧") != len(matches):
        return None
    tokens = tuple(match.group(0) for match in matches)
    if len(set(tokens)) != len(tokens):
        return None
    if any(int(match.group("number")) != index for index, match in enumerate(matches, 1)):
        return None
    return tokens


def _body_canonical_pointer(pointer: object) -> str | None:
    """Validate a non-empty, canonical body pointer without empty segments."""

    if not isinstance(pointer, str) or not pointer or "//" in pointer or pointer.endswith("/"):
        return None
    try:
        _pointer_tokens(pointer)
    except ImportValidationError:
        return None
    return pointer


def _body_execution_from_key(value: object) -> str | None:
    if not isinstance(value, str) or not _BODY_EXECUTION_COMPONENT.fullmatch(value):
        return None
    return value.replace("-", "/")


def _body_execution_matches_pointer(pointer: str, execution: str) -> bool:
    """Ensure every non-root execution component occurs in pointer order."""

    tokens = pointer.strip("/").split("/")
    components = execution.split("/")[1:]
    cursor = 0
    for component in components:
        try:
            cursor = tokens.index(component, cursor) + 1
        except ValueError:
            # The pointer may identify an already-selected branch list while
            # the execution path records the caller's inherited branch.
            cursor = len(tokens)
    # A branch/control marker in the pointer is part of the execution identity;
    # a root window cannot silently claim one of its branch lists.
    # ``then`` and ``otherwise`` are also valid ordinary JSON object keys.
    # A branch marker in a story pointer follows an array index; treating
    # every matching spelling as execution metadata would reject paths such
    # as ``/stitches/demo/then/otherwise/content``.
    markers = [
        token
        for index, token in enumerate(tokens)
        if index > 0
        and token in _BODY_EXECUTION_SEGMENT
        and tokens[index - 1].isdecimal()
    ]
    expected = [token for token in components if token in _BODY_EXECUTION_SEGMENT]
    # A pointer may already identify an inherited branch list while the
    # window's local execution path is ``root``.  When both sides carry an
    # explicit control path, however, their order must agree.
    return not expected or not markers or markers == expected


def _body_route_matches_owner(root: TranslationRow, owner: str) -> bool:
    prefix = _BODY_ROUTE_PREFIX.get(owner)
    return bool(prefix and isinstance(root.relative_path, str) and root.relative_path.startswith(prefix))


def _body_root_source_window(
    root: TranslationRow,
) -> tuple[str, str, tuple[int, int], str] | None:
    """Decode one body root's source identity from metadata or its key.

    Current body review rows carry the four-field source identity in context.
    Older snapshots only have the deterministic synthetic key.  That key is
    still an exact occurrence identity: its ``content`` path and window are
    generated from the source AST, so decoding it does not inspect wording or
    translated text.  Rows outside the body key grammar are deliberately
    ignored.
    """

    key_parts = root.key.split(".")
    if len(key_parts) < 6 or key_parts[0] not in {"s1", "s2"}:
        return None
    owner = key_parts[0]
    namespace = key_parts[1]
    if namespace not in {"stitches", "buildingBlocks"}:
        return None
    suffix = next((item for item in _BODY_ROOT_SUFFIXES if root.key.endswith(item)), None)
    if suffix is None:
        return None
    suffix_parts = 2 if suffix == ".__body_template__" else 2
    # The final three key components are always ``span.execution.suffix``.
    if len(key_parts) < 2 + suffix_parts + 1:
        return None
    span_index = len(key_parts) - 3
    span_match = _BODY_ROOT_KEY_PART.fullmatch(key_parts[span_index])
    if span_match is None:
        return None
    start, end = int(span_match.group("start")), int(span_match.group("end"))
    if end <= start:
        return None
    key_execution = _body_execution_from_key(key_parts[span_index + 1])
    if key_execution is None:
        return None
    path_parts = key_parts[2:span_index]
    if not path_parts or any(part == "" for part in path_parts):
        return None
    raw_pointer = "/" + "/".join((namespace, *path_parts))
    # One historical short-key writer appended the container name after an
    # already branch-qualified pointer (``.../then.content``).  Accept that
    # spelling only when the explicit source metadata proves the shorter
    # pointer; an absent or conflicting assertion remains invalid.
    context_pointer_hint: str | None = None
    if isinstance(root.context, str):
        for line in root.context.splitlines():
            if line.casefold().startswith("source pointer:"):
                if context_pointer_hint is not None:
                    return None
                context_pointer_hint = line.split(":", 1)[1].strip()
    if context_pointer_hint is not None:
        # Very early body exports included the source namespace twice when a
        # short key was assembled from an already namespace-qualified path.
        # Keep this compatibility spelling narrow: it is accepted only when
        # the complete context pointer is present and the only extra key
        # component is the historical terminal ``content`` marker.
        duplicated_namespace = f"/{namespace}{context_pointer_hint}"
        if raw_pointer == duplicated_namespace + "/content":
            raw_pointer = context_pointer_hint
        elif raw_pointer == context_pointer_hint + "/content":
            raw_pointer = context_pointer_hint
    pointer = raw_pointer
    pointer = _body_canonical_pointer(pointer)
    if pointer is None or not _body_execution_matches_pointer(pointer, key_execution):
        return None
    if not _body_route_matches_owner(root, owner):
        return None
    key_window = (start, end)

    # Metadata is optional for old snapshots, but once one identity field is
    # present it is a complete, unique assertion.  In particular, do not let a
    # duplicate or reordered pointer line redirect a root to another window.
    metadata: dict[str, str] = {}
    if isinstance(root.context, str):
        labels = {
            "source owner": "owner",
            "source pointer": "pointer",
            "source window": "window",
            "source execution path": "execution",
        }
        for line in root.context.splitlines():
            if ":" not in line:
                continue
            label, value = line.split(":", 1)
            normalized = labels.get(label.strip().casefold())
            if normalized is None:
                continue
            if normalized in metadata:
                return None
            metadata[normalized] = value.strip()
    if metadata:
        if set(metadata) != {"owner", "pointer", "window", "execution"}:
            return None
        if metadata["owner"] != owner:
            return None
        metadata_pointer = _body_canonical_pointer(metadata["pointer"])
        if metadata_pointer != pointer:
            return None
        match = re.fullmatch(r"\[\s*(\d+)\s*,\s*(\d+)\s*\]", metadata["window"])
        if match is None or (int(match.group(1)), int(match.group(2))) != key_window:
            return None
        metadata_execution = _body_execution_from_key(
            metadata["execution"].replace("/", "-")
        )
        if metadata_execution != key_execution:
            return None
    return owner, pointer, key_window, key_execution
