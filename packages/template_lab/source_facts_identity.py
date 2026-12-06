"""Small, source-only identity boundary for Layer 1 facts.

The source-facts producer owns AST traversal and source reproof.  This module
only normalizes the identity it supplies: RFC 6901 pointer spelling, a
non-empty half-open list window, and a stable execution path.  It has no source
document input and never resolves or walks an AST.
"""

from __future__ import annotations

import re

from .body_boundary_templates import BodyWindowIdentity
from packages.packager.core import ImportValidationError, _pointer_tokens


class SourceFactsIdentityError(ImportValidationError):
    """Raised when source identity is malformed or duplicated."""


_EXECUTION_SEGMENT = re.compile(
    r"(?:then|otherwise|tag|cycle|random|sequence|0|[1-9][0-9]*)\Z"
)

# ``source_facts_types`` retains this canonical name for its identity field.
# The implementation is the existing body-window identity; no second four-field
# dataclass or compatibility representation is needed.
SourceOccurrenceIdentity = BodyWindowIdentity


def _invalid(label: str, value: object, detail: str) -> SourceFactsIdentityError:
    return SourceFactsIdentityError(f"invalid {label}: {detail}: {value!r}")


def normalize_source_pointer(pointer: object) -> str:
    """Validate and return a canonical RFC 6901 pointer.

    This is syntax-only.  Whether the pointer exists in the current source is
    deliberately left to the source observer.
    """

    if not isinstance(pointer, str):
        raise _invalid("source pointer", pointer, "must be a string")
    try:
        _pointer_tokens(pointer)
    except (ImportValidationError, TypeError, ValueError) as exc:
        raise _invalid("source pointer", pointer, "invalid RFC 6901 spelling") from exc
    return pointer


def normalize_source_window(window: object) -> tuple[int, int]:
    """Normalize a strict, non-empty half-open ``[start, end)`` window."""

    if not isinstance(window, (tuple, list)) or len(window) != 2:
        raise _invalid("source window", window, "must be a two-item sequence")
    start, end = window
    if (
        isinstance(start, bool)
        or isinstance(end, bool)
        or type(start) is not int
        or type(end) is not int
    ):
        raise _invalid("source window", window, "bounds must be integers")
    if start < 0 or end <= start:
        raise _invalid("source window", window, "must satisfy 0 <= start < end")
    return start, end


def normalize_execution_path(path: object) -> str:
    """Validate a canonical execution path rooted at ``root``.

    Numeric segments are canonical decimal indexes.  Ordering belongs to the
    source-facts consumer, which has the document context needed to order
    occurrences correctly.
    """

    if not isinstance(path, str):
        raise _invalid("execution path", path, "must be a string")
    pieces = path.split("/")
    if not pieces or pieces[0] != "root" or any(
        not piece or _EXECUTION_SEGMENT.fullmatch(piece) is None
        for piece in pieces[1:]
    ):
        raise _invalid("execution path", path, "unsupported or empty segment")
    return path


def normalize_source_occurrence_identity(value: object) -> BodyWindowIdentity:
    """Accept one already validated, immutable source-window identity."""

    if not isinstance(value, BodyWindowIdentity):
        raise _invalid(
            "source occurrence identity",
            value,
            "must be BodyWindowIdentity",
        )
    if "\x00" in value.document_id:
        raise _invalid("source document id", value.document_id, "must not contain NUL")
    return value


__all__ = (
    "SourceFactsIdentityError",
    "SourceOccurrenceIdentity",
    "normalize_execution_path",
    "normalize_source_occurrence_identity",
    "normalize_source_pointer",
    "normalize_source_window",
)
