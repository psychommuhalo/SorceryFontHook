"""Narrow route adapter for body-candidate exact identities.

``BodyWindowIdentity`` is the only source-occurrence value object in the body
pipeline. This module adds the route that owns a candidate and validates the
small boundary between a typed ``BodyTemplateCandidate`` and a collection of
candidate identities. It deliberately does not parse JSON pointers, accept
serialized identity shapes, or infer identity from text, keys, or aliases.
"""

from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass, replace
from pathlib import PurePosixPath, PureWindowsPath

from .body_boundary_templates import (
    BodyTemplateCandidate,
    BodyWindowIdentity,
    canonical_identity_record,
)


def _normalize_route(value: object) -> str | None:
    """Return one safe relative route, or ``None`` for an invalid route."""

    if not isinstance(value, str) or not value or "\x00" in value:
        return None
    windows = PureWindowsPath(value)
    if "\\" in value or windows.drive or windows.is_absolute() or PurePosixPath(value).is_absolute():
        return None
    if any(part in {"", ".", ".."} for part in value.split("/")):
        return None
    return value


def _conflict(
    code: str,
    message: str,
    *,
    field: str | None = None,
    expected: object = None,
    actual: object = None,
    candidate_indices: tuple[int, ...] = (),
    route: str | None = None,
) -> "CandidateIdentityConflict":
    return CandidateIdentityConflict(code, message, field, expected, actual, candidate_indices, route)


@dataclass(frozen=True)
class BodyCandidateIdentity:
    """A route plus the canonical source identity owned by that route."""

    route: str
    identity: BodyWindowIdentity

    def __post_init__(self) -> None:
        if _normalize_route(self.route) != self.route:
            raise ValueError("route must be a safe relative path")
        if not isinstance(self.identity, BodyWindowIdentity):
            raise TypeError("identity must be BodyWindowIdentity")

    @property
    def document_id(self) -> str:
        return self.identity.document_id

    @property
    def source_pointer(self) -> str:
        return self.identity.source_pointer

    @property
    def window(self) -> tuple[int, int]:
        return self.identity.window

    @property
    def execution_path(self) -> str:
        return self.identity.execution_path

    @property
    def occurrence_key(self) -> tuple[str, str, tuple[int, int], str]:
        return (
            self.identity.document_id,
            self.identity.source_pointer,
            self.identity.window,
            self.identity.execution_path,
        )

    def to_dict(self) -> dict[str, object]:
        """Serialize route plus one canonical four-field occurrence record."""

        return {"route": self.route, **canonical_identity_record(self.identity)}


@dataclass(frozen=True)
class CandidateIdentityConflict:
    """One fail-closed identity rejection with stable diagnostic fields."""

    code: str
    message: str
    field: str | None = None
    expected: object = None
    actual: object = None
    candidate_indices: tuple[int, ...] = ()
    route: str | None = None

    def to_dict(self) -> dict[str, object]:
        return {
            "status": "conflict",
            "code": self.code,
            "reason_code": self.code,
            "message": self.message,
            "field": self.field,
            "expected": self.expected,
            "actual": self.actual,
            "candidate_indices": list(self.candidate_indices),
            "route": self.route,
        }


@dataclass(frozen=True)
class CandidateIdentityValidation:
    """Accepted route identities or structured fail-closed conflicts."""

    status: str
    identity: BodyCandidateIdentity | None = None
    conflicts: tuple[CandidateIdentityConflict, ...] = ()
    identities: tuple[BodyCandidateIdentity, ...] = ()

    @property
    def ok(self) -> bool:
        return self.status == "accepted" and not self.conflicts

    def __bool__(self) -> bool:
        return self.ok

    def to_dict(self) -> dict[str, object]:
        return {
            "status": self.status,
            "ok": self.ok,
            "identity": self.identity.to_dict() if self.identity else None,
            "identities": [item.to_dict() for item in self.identities],
            "conflicts": [item.to_dict() for item in self.conflicts],
        }


def _first_identity_difference(
    candidate: BodyWindowIdentity,
    expected: BodyWindowIdentity,
) -> tuple[str, object, object] | None:
    """Return the first differing canonical field without reparsing it."""

    for field in ("document_id", "source_pointer", "window", "execution_path"):
        candidate_value = getattr(candidate, field)
        expected_value = getattr(expected, field)
        if candidate_value != expected_value:
            return field, candidate_value, expected_value
    return None


def _candidate_identity(
    candidate: object,
) -> tuple[BodyCandidateIdentity | None, list[CandidateIdentityConflict]]:
    """Adapt exactly one typed candidate; never infer from a serialized shape."""

    if not isinstance(candidate, BodyTemplateCandidate):
        return None, [
            _conflict(
                "unsupported-candidate-type",
                "candidate must be BodyTemplateCandidate",
                field="candidate",
                actual=type(candidate).__name__,
            )
        ]

    route = _normalize_route(candidate.relative_path)
    if route is None:
        return None, [
            _conflict(
                "invalid-route",
                "candidate relative_path is invalid",
                field="route",
                actual=candidate.relative_path,
            )
        ]

    return BodyCandidateIdentity(route, candidate.identity), []


def validate_body_candidate(
    candidate: object,
    *,
    expected_route: str | None = None,
    expected_identity: BodyWindowIdentity | None = None,
) -> CandidateIdentityValidation:
    """Validate one typed candidate against optional canonical expectations."""

    identity, conflicts = _candidate_identity(candidate)
    if identity is not None:
        if expected_route is not None:
            normalized_expected_route = _normalize_route(expected_route)
            if normalized_expected_route is None:
                conflicts.append(
                    _conflict(
                        "invalid-expected-route",
                        "expected_route is invalid",
                        field="route",
                        actual=expected_route,
                    )
                )
            elif normalized_expected_route != identity.route:
                conflicts.append(
                    _conflict(
                        "route-mismatch",
                        "candidate route does not match expected route",
                        field="route",
                        expected=normalized_expected_route,
                        actual=identity.route,
                        route=identity.route,
                    )
                )

        if expected_identity is not None:
            if not isinstance(expected_identity, BodyWindowIdentity):
                conflicts.append(
                    _conflict(
                        "invalid-expected-identity",
                        "expected_identity must be BodyWindowIdentity",
                        field="occurrence_identity",
                        actual=type(expected_identity).__name__,
                        route=identity.route,
                    )
                )
            else:
                difference = _first_identity_difference(identity.identity, expected_identity)
                if difference is not None:
                    field, candidate_value, expected_value = difference
                    conflicts.append(
                        _conflict(
                            "occurrence-identity-mismatch",
                            "candidate identity does not match expected occurrence identity",
                            field=field,
                            expected=candidate_value,
                            actual=expected_value,
                            route=identity.route,
                        )
                    )

    return CandidateIdentityValidation(
        "conflict" if conflicts else "accepted",
        identity,
        tuple(conflicts),
        (identity,) if identity is not None else (),
    )


def _with_index(
    conflict: CandidateIdentityConflict,
    index: int,
) -> CandidateIdentityConflict:
    if conflict.candidate_indices:
        return conflict
    return replace(conflict, candidate_indices=(index,))


def validate_body_candidates(
    candidates: Sequence[BodyTemplateCandidate],
) -> CandidateIdentityValidation:
    """Validate a concrete candidate sequence and reject exact duplicates."""

    if isinstance(candidates, (str, bytes, bytearray)) or not isinstance(candidates, Sequence):
        conflict = _conflict(
            "unsupported-candidate-collection",
            "candidates must be a sequence of BodyTemplateCandidate",
            field="candidates",
            actual=type(candidates).__name__,
        )
        return CandidateIdentityValidation("conflict", conflicts=(conflict,))

    conflicts: list[CandidateIdentityConflict] = []
    accepted: list[tuple[int, BodyCandidateIdentity]] = []
    for index, candidate in enumerate(candidates):
        result = validate_body_candidate(candidate)
        conflicts.extend(_with_index(item, index) for item in result.conflicts)
        if result.identity is not None:
            accepted.append((index, result.identity))

    by_occurrence: dict[
        tuple[str, str, tuple[int, int], str],
        list[tuple[int, BodyCandidateIdentity]],
    ] = {}
    for index, identity in accepted:
        by_occurrence.setdefault(identity.occurrence_key, []).append((index, identity))

    for occurrence, records in by_occurrence.items():
        if len(records) < 2:
            continue
        routes = tuple(dict.fromkeys(identity.route for _, identity in records))
        indices = tuple(index for index, _ in records)
        if len(routes) > 1:
            conflicts.append(
                _conflict(
                    "cross-route-occurrence",
                    "one exact occurrence is claimed by multiple routes",
                    field="route",
                    expected=routes[0],
                    actual=routes[1],
                    candidate_indices=indices,
                )
            )
        else:
            conflicts.append(
                _conflict(
                    "duplicate-occurrence",
                    "one exact occurrence is claimed more than once",
                    field="occurrence_identity",
                    expected=occurrence,
                    actual=occurrence,
                    candidate_indices=indices,
                    route=routes[0],
                )
            )

    identities = tuple(identity for _, identity in accepted)
    return CandidateIdentityValidation(
        "conflict" if conflicts else "accepted",
        identities[0] if len(identities) == 1 else None,
        tuple(conflicts),
        identities,
    )


__all__ = (
    "BodyCandidateIdentity",
    "CandidateIdentityConflict",
    "CandidateIdentityValidation",
    "validate_body_candidate",
    "validate_body_candidates",
)
