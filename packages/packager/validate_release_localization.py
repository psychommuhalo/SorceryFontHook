"""Validate the final release localization snapshot against its registry."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path, PurePosixPath
from typing import TYPE_CHECKING, Any

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from packages.packager.review_only import (
    validate_exact_identity,
    validate_review_only_count,
    validate_review_only_entry,
)
from packages.packager.release_inputs import TEMPLATE_DIRECTORY, load_release_inputs

if TYPE_CHECKING:
    from packages.packager.core import TranslationSnapshot


_CATEGORIES = (
    "entries",
    "template_owned",
    "shadowed_entries",
    "review_only_entries",
    "fixed_templates",
)


class ValidationError(ValueError):
    pass


def _reject_constant(value: str) -> None:
    raise ValidationError(f"non-finite JSON number is not allowed: {value}")


def _unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValidationError(f"duplicate JSON object member: {key}")
        result[key] = value
    return result


def _read_json(path: Path, label: str) -> Any:
    try:
        raw = path.read_bytes()
    except OSError as exc:
        raise ValidationError(f"cannot read {label}: {path}: {exc}") from exc
    if raw.startswith(b"\xef\xbb\xbf"):
        raise ValidationError(f"UTF-8 BOM is not allowed in {label}: {path}")
    try:
        return json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=_unique_object,
            parse_constant=_reject_constant,
        )
    except ValidationError:
        raise
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValidationError(f"invalid {label}: {path}: {exc}") from exc


def _safe_route(value: object) -> str:
    if not isinstance(value, str) or not value or "\\" in value:
        raise ValidationError(f"unsafe registry translation path: {value!r}")
    path = PurePosixPath(value)
    if (
        path.is_absolute()
        or value.startswith("/")
        or value.endswith("/")
        or "//" in value
        or any(part in ("", ".", "..") for part in path.parts)
        or not value.endswith(".json")
    ):
        raise ValidationError(f"unsafe registry translation path: {value!r}")
    return value


def _registry_identity(entry: object, category: str) -> tuple[str, str, str]:
    if not isinstance(entry, dict):
        raise ValidationError(f"registry {category} entry must be an object")
    try:
        return validate_exact_identity(entry, ValidationError)
    except ValidationError as exc:
        raise ValidationError(f"registry {category} entry has invalid exact identity: {exc}") from exc


def validate_release_localization(
    localization_root: Path, registry_path: Path,
) -> TranslationSnapshot | None:
    registry = _read_json(registry_path, "registry JSON")
    if not isinstance(registry, dict):
        raise ValidationError("registry root must be an object")

    raw_routes = registry.get("translation_paths")
    if not isinstance(raw_routes, list):
        raise ValidationError("registry translation_paths must be an array")
    routes = tuple(_safe_route(route) for route in raw_routes)
    if len(set(routes)) != len(routes) or len({route.casefold() for route in routes}) != len(routes):
        raise ValidationError("registry translation_paths contains duplicate or case-colliding routes")

    root = localization_root.resolve(strict=True)
    snapshot = None
    if (root / TEMPLATE_DIRECTORY).is_dir():
        try:
            snapshot = load_release_inputs(root, registry=registry).templates
        except ValueError as exc:
            raise ValidationError(str(exc)) from exc
    actual_routes = snapshot.relative_paths if snapshot is not None else tuple(
        sorted(path.relative_to(root).as_posix() for path in root.rglob("*.json")))
    actual_routes = tuple(route for route in actual_routes if route != "common/native_ui.json")
    if actual_routes != tuple(sorted(routes)):
        raise ValidationError("final Localization JSON route set differs from registry")

    row_identities: set[tuple[str, str, str]] = set()
    if snapshot is not None:
        row_identities.update(row.exact_identity for row in snapshot.rows
                              if row.relative_path != "common/native_ui.json")
    else:
        for relative in routes:
            document = _read_json(root.joinpath(*PurePosixPath(relative).parts), "translation JSON")
            if not isinstance(document, list):
                raise ValidationError(f"translation root must be an array: {relative}")
            for index, row in enumerate(document):
                if not isinstance(row, dict):
                    raise ValidationError(f"translation row must be an object: {relative}[{index}]")
                key = row.get("key")
                original = row.get("original")
                if not isinstance(key, str) or not isinstance(original, str):
                    raise ValidationError(f"translation row exact identity is invalid: {relative}[{index}]")
                identity = (relative, key, original)
                if identity in row_identities:
                    raise ValidationError(f"duplicate translation exact identity: {relative}::{key}")
                row_identities.add(identity)

    review_only_entries_for_count = registry.get("review_only_entries", [])
    classified: dict[tuple[str, str, str], str] = {}
    for category in _CATEGORIES:
        entries = registry.get(category)
        if category in ("template_owned", "review_only_entries", "fixed_templates") and category not in registry:
            entries = []
        if not isinstance(entries, list):
            raise ValidationError(f"registry {category} must be an array")
        for entry in entries:
            identity = _registry_identity(entry, category)
            previous = classified.get(identity)
            if previous is not None:
                raise ValidationError(
                    f"exact identity occurs in multiple registry categories: {previous}, {category}"
                )
            classified[identity] = category
            if category == "review_only_entries":
                assert isinstance(entry, dict)
                validate_review_only_entry(entry, ValidationError)
    assert isinstance(review_only_entries_for_count, list)
    validate_review_only_count(registry, review_only_entries_for_count, ValidationError)

    registry_identities = set(classified)
    if registry_identities != row_identities:
        missing = len(row_identities - registry_identities)
        extra = len(registry_identities - row_identities)
        raise ValidationError(
            f"final Localization and registry exact triple closure differs: missing={missing} extra={extra}"
        )
    return snapshot

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--localization-root", required=True, type=Path)
    parser.add_argument("--registry", required=True, type=Path)
    arguments = parser.parse_args(argv)
    try:
        validate_release_localization(arguments.localization_root, arguments.registry)
    except (OSError, ValidationError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    print("OK release localization exact closure")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
