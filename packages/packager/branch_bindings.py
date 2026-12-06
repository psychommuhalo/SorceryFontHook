from __future__ import annotations

from dataclasses import dataclass

from .branch_flush import branch_flush_template
from packages.packager.structured_templates import contextual_visible_token_name
from .primitives import ImportValidationError, _canonical_sha256


_BRANCH_FLUSH_FILES = {
    "s1": "Sorcery1/Sorcery1_Localization.csv.json",
    "s2": "Sorcery2/Sorcery2.csv.json",
}


_BRANCH_FLUSH_KEY_PREFIX = "__branch_flush_v1__."


@dataclass(frozen=True)
class BranchFlushLeafBinding:
    path: str
    text: str
    branch: str
    kind: str
    slot: int | None = None
    token: str | None = None


def _branch_flush_digest(window: object) -> str:
    return _canonical_sha256([window.document, window.source_pointer, window.window])


def branch_flush_layout_id(window: object) -> str:
    return f"branch-flush-v1:{window.document}:{_branch_flush_digest(window)}"


def branch_flush_template_key(window: object) -> str:
    return f"{_BRANCH_FLUSH_KEY_PREFIX}{_branch_flush_digest(window)}.__template__"


def _is_branch_flush_template_key(key: str) -> bool:
    return key.startswith(_BRANCH_FLUSH_KEY_PREFIX) and key.endswith(".__template__")


def _terminal_branch_paths(branch_paths: tuple[str, ...]) -> tuple[str, ...]:
    return tuple(
        branch
        for branch in branch_paths
        if not any(
            other != branch and other.startswith(branch + "/")
            for other in branch_paths
        )
    )


def _is_branch_flush_literal(text: str) -> bool:
    # Branch windows frequently use a whitespace-only string immediately
    # before a tail divert (for example ``then: [" ", {"divert": ...}]``).
    # It is layout glue, not a translator-owned leaf.  Treat it like the
    # existing ``<br>`` glue so branch export does not require a fabricated
    # ParaTranz row for a space that has no independent translation identity.
    return bool(text) and (not text.strip() or text.replace("<br>", "") == "")


def branch_flush_leaf_bindings(window: object) -> tuple[BranchFlushLeafBinding, ...]:
    scanner_template = branch_flush_template(window)
    bindings: list[BranchFlushLeafBinding] = []
    next_slot = 1
    preceding_visible: object = ""
    for leaf, _scanner_token in scanner_template.leaf_tokens:
        if _is_branch_flush_literal(leaf.text):
            bindings.append(
                BranchFlushLeafBinding(
                    leaf.path, leaf.text, leaf.branch, "literal"
                )
            )
            continue
        name = contextual_visible_token_name(
            leaf.text,
            preceding_visible=preceding_visible,
        )
        token = f"⟦{name}:{next_slot:02d}⟧"
        bindings.append(
            BranchFlushLeafBinding(
                leaf.path,
                leaf.text,
                leaf.branch,
                "slot",
                next_slot,
                token,
            )
        )
        next_slot += 1
        preceding_visible = leaf.text
    return tuple(bindings)


def branch_flush_template_original(window: object) -> str:
    return "".join(
        binding.token if binding.kind == "slot" else binding.text
        for binding in branch_flush_leaf_bindings(window)
    )

def _branch_captures(window: object) -> list[dict[str, object]]:
    result = []
    for branch in _terminal_branch_paths(window.branch_paths):
        captures = []
        for binding in branch_flush_leaf_bindings(window):
            if not (
                branch == binding.branch
                or branch.startswith(binding.branch + "/")
            ):
                continue
            capture: dict[str, object] = {
                "kind": binding.kind,
                "path": binding.path,
                "occurrences": 1,
            }
            if binding.kind == "slot":
                capture["slot"] = binding.slot
            else:
                capture["value"] = binding.text
            captures.append(capture)
        if not captures:
            raise ImportValidationError("branch-flush branch has no capture")
        matching_exits = [
            exit
            for exit in window.branch_tail_diverts
            if branch == exit.branch or branch.startswith(exit.branch + "/")
        ]
        if matching_exits:
            deepest = max(exit.branch.count("/") for exit in matching_exits)
            matching_exits = [
                exit
                for exit in matching_exits
                if exit.branch.count("/") == deepest
            ]
        if len(matching_exits) > 1:
            raise ImportValidationError(
                "branch-flush terminal branch has ambiguous tail diverts"
            )
        result.append(
            {
                "branch": branch,
                "captures": captures,
                "tail_diverts": [
                    {"path": exit.path, "destination": exit.destination}
                    for exit in matching_exits
                ],
            }
        )
    return result
