"""Small immutable value types for source-derived localization facts.

This module deliberately contains no source-tree traversal and no localization
policy.  It only gives the source observation layer stable, immutable values
for node occurrences, literal source segments, and bounded source windows.
Dynamic nodes use ``SourceOccurrence`` directly.  Translation, registry, audit,
and publication state belong to later projections.
"""

from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass

from .source_facts_identity import (
    SourceFactsIdentityError,
    SourceOccurrenceIdentity,
    normalize_execution_path,
    normalize_source_occurrence_identity,
    normalize_source_pointer,
    normalize_source_window,
)


def _kind(value: object) -> str:
    if not isinstance(value, str):
        raise TypeError("kind must be a string")
    if not value:
        raise ValueError("kind must be non-empty")
    return value


def _ordinal(value: object) -> tuple[int, ...]:
    if isinstance(value, (str, bytes, bytearray)) or not isinstance(value, Sequence):
        raise TypeError("ordinal must be a sequence of non-negative integers")
    result = tuple(value)
    if any(isinstance(item, bool) or not isinstance(item, int) for item in result):
        raise TypeError("ordinal must contain only integers")
    if any(item < 0 for item in result):
        raise ValueError("ordinal values must be non-negative")
    return result


def _require_identity_coherence(
    *,
    pointer: str,
    execution_path: str,
    identity: SourceOccurrenceIdentity,
    window: tuple[int, int] | None = None,
) -> None:
    """Reject a fact whose duplicated source coordinates disagree.

    The value objects intentionally expose convenient source fields as well as
    the canonical four-field identity.  They must describe one occurrence;
    otherwise a downstream consumer could sort by one pointer while proving
    ownership with another.  Document identity is supplied only by the
    canonical identity, which is validated by ``normalize_source_occurrence_identity``.
    """

    mismatches: list[str] = []
    if pointer != identity.source_pointer:
        mismatches.append("pointer/source_pointer")
    if execution_path != identity.execution_path:
        mismatches.append("execution_path/identity.execution_path")
    if window is not None and window != identity.window:
        mismatches.append("window/identity.window")
    if mismatches:
        raise SourceFactsIdentityError(
            "source fact identity mismatch: " + ", ".join(mismatches)
        )


@dataclass(frozen=True, slots=True)
class SourceOccurrence:
    """One source node occurrence identified independently of translated text."""

    pointer: str
    kind: str
    execution_path: str
    ordinal: tuple[int, ...]
    identity: SourceOccurrenceIdentity

    def __post_init__(self) -> None:
        object.__setattr__(self, "pointer", normalize_source_pointer(self.pointer))
        object.__setattr__(self, "kind", _kind(self.kind))
        object.__setattr__(
            self, "execution_path", normalize_execution_path(self.execution_path)
        )
        object.__setattr__(self, "ordinal", _ordinal(self.ordinal))
        identity = normalize_source_occurrence_identity(self.identity)
        _require_identity_coherence(
            pointer=self.pointer,
            execution_path=self.execution_path,
            identity=identity,
        )
        object.__setattr__(self, "identity", identity)


@dataclass(frozen=True, slots=True)
class LiteralSegment:
    """One literal string at its exact source pointer."""

    pointer: str
    text: str

    def __post_init__(self) -> None:
        object.__setattr__(self, "pointer", normalize_source_pointer(self.pointer))
        if not isinstance(self.text, str):
            raise TypeError("literal text must be a string")


@dataclass(frozen=True, slots=True)
class SourceWindowFact:
    """A bounded source list window and its source-derived identity."""

    pointer: str
    kind: str
    execution_path: str
    window: tuple[int, int]
    ordinal: tuple[int, ...]
    identity: SourceOccurrenceIdentity

    def __post_init__(self) -> None:
        object.__setattr__(self, "pointer", normalize_source_pointer(self.pointer))
        object.__setattr__(self, "kind", _kind(self.kind))
        object.__setattr__(
            self, "execution_path", normalize_execution_path(self.execution_path)
        )
        object.__setattr__(self, "window", normalize_source_window(self.window))
        object.__setattr__(self, "ordinal", _ordinal(self.ordinal))
        identity = normalize_source_occurrence_identity(self.identity)
        _require_identity_coherence(
            pointer=self.pointer,
            execution_path=self.execution_path,
            window=self.window,
            identity=identity,
        )
        object.__setattr__(self, "identity", identity)


__all__ = [
    "LiteralSegment",
    "SourceOccurrence",
    "SourceWindowFact",
]
