from __future__ import annotations

import re
from collections.abc import Sequence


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
    if re.search(r"~(?![01])", pointer):
        raise ImportValidationError(f"invalid JSON pointer escape: {pointer!r}")
    return tuple(token.replace("~1", "/").replace("~0", "~") for token in pointer[1:].split("/"))
