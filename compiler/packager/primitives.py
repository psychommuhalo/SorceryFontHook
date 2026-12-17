from __future__ import annotations

import hashlib
import json
import re
from collections.abc import Mapping, Sequence
from typing import Any

ExactIdentity = tuple[str, str, str]


class ImportValidationError(ValueError):
    pass


def child_pointer(pointer: str, token: str | int) -> str:
    return pointer + "/" + str(token).replace("~", "~0").replace("/", "~1")


def canonical_pointer(tokens: Sequence[str | int]) -> str:
    return "".join(child_pointer("", token) for token in tokens)


def _pointer_tokens(pointer: str) -> tuple[str, ...]:
    if pointer == "":
        return ()
    if not isinstance(pointer, str) or not pointer.startswith("/"):
        raise ImportValidationError(f"non-canonical JSON pointer: {pointer!r}")
    if "~" in pointer and re.search(r"~(?![01])", pointer):
        raise ImportValidationError(f"invalid JSON pointer escape: {pointer!r}")
    return tuple(token.replace("~1", "/").replace("~0", "~") for token in pointer[1:].split("/"))


def resolve_pointer(document: Any, pointer: str) -> Any:
    current = document
    for token in _pointer_tokens(pointer):
        if isinstance(current, list):
            if token == "-" or not re.fullmatch(r"0|[1-9][0-9]*", token):
                raise ImportValidationError(f"non-canonical array index in pointer: {pointer}")
            index = int(token)
            if index >= len(current):
                raise ImportValidationError(f"array index out of range in pointer: {pointer}")
            current = current[index]
        elif isinstance(current, dict):
            if token not in current:
                raise ImportValidationError(f"missing object member in pointer: {pointer}")
            current = current[token]
        else:
            raise ImportValidationError(f"pointer traverses a scalar: {pointer}")
    return current


def _sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha_text(text: str) -> str:
    return _sha_bytes(text.encode("utf-8"))


def exact_identity(value: object) -> ExactIdentity:
    """Decode the route/key/original identity used by every plan record."""

    if isinstance(value, Mapping):
        route = value.get("translation_file", value.get("relative_path"))
        key = value.get("key")
        original = value.get("original")
        if original is None and isinstance(value.get("original_sentinel"), Mapping):
            original = value["original_sentinel"].get("value")  # type: ignore[index]
        if original is None and isinstance(value.get("exact_identity"), Sequence):
            return exact_identity(value["exact_identity"])  # type: ignore[index]
        value = (route, key, original)
    if not isinstance(value, (tuple, list)) or len(value) != 3:
        raise ValueError("exact identity must contain route, key, and original")
    if any(type(item) is not str for item in value):
        raise ValueError("exact identity fields must be strings")
    return value[0], value[1], value[2]


def canonical_json(value: object) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False)


def _canonical_sha256(value: object) -> str:
    return _sha_text(canonical_json(value))


class SourceDocumentDigestCache:
    """Canonical document digests for one frozen source run, never across edits."""

    def __init__(self) -> None:
        self._documents: dict[int, tuple[object, str]] = {}

    def digest(self, document: object) -> str:
        entry = self._documents.get(id(document))
        if entry is not None and entry[0] is document:
            return entry[1]
        digest = _canonical_sha256(document)
        self._documents[id(document)] = (document, digest)
        return digest


__all__ = (
    "ExactIdentity",
    "ImportValidationError",
    "SourceDocumentDigestCache",
    "child_pointer",
    "canonical_pointer",
    "exact_identity",
    "resolve_pointer",
)
