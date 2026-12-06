"""Pure presentation of source context for translators.

The caller supplies fallback context only after matching the complete row
identity. Machine provenance belongs to its sidecar; explicit template/slot
ownership remains translator-facing display context.
"""

from __future__ import annotations

import json
import re
from collections.abc import Mapping, Sequence
from dataclasses import dataclass

from packages.packager.primitives import ExactIdentity

from .context_sanitize import (
    CONTEXT_MACHINE_HEADERS,
    CONTEXT_WARNING_FIELDS,
    _choice_arms,
    _matching_brace,
    _normalize_choices,
    _remove_cjk_payload,
)


@dataclass(frozen=True, slots=True)
class RowProvenance:
    """Source occurrence, with exact members and slot pointers for roots."""

    source_pointer: str | None = None
    window: tuple[int, int] | None = None
    owner_key: str = ""
    slot_names: tuple[str, ...] = ()
    members: tuple[ExactIdentity, ...] = ()
    slot_sources: tuple[tuple[str, str], ...] = ()


def nearest_template_owners(
    members_by_root: Mapping[ExactIdentity, Sequence[ExactIdentity]],
) -> dict[ExactIdentity, tuple[ExactIdentity, ...]]:
    """Drop ancestor claims when an exact descendant also owns the member."""
    owners: dict[ExactIdentity, list[ExactIdentity]] = {}
    for root, members in members_by_root.items():
        for member in members:
            owners.setdefault(member, []).append(root)

    reachability: dict[ExactIdentity, set[ExactIdentity]] = {}

    def descendants(root: ExactIdentity) -> set[ExactIdentity]:
        if root not in reachability:
            pending = list(members_by_root[root])
            reached: set[ExactIdentity] = set()
            while pending:
                child = pending.pop()
                if child in members_by_root and child not in reached:
                    reached.add(child)
                    pending.extend(members_by_root[child])
            reachability[root] = reached
        return reachability[root]

    return {
        member: tuple(root for root in roots if not any(
            other != root and other in descendants(root) for other in roots
        ))
        for member, roots in owners.items()
    }


_LABELS = {
    "例句": "example", "example": "example",
    "空值例句": "empty", "empty example": "empty",
    "完整句子": "full", "完整句段": "full", "完整句": "full", "complete sentence": "full",
    "上文": "before", "before": "before",
    "下文": "after", "after": "after",
    "source expression": "expression",
    "包含叶子": "slots", "包含块": "slots", "包含槽位": "slots", "slots": "slots",
    "buildingblocks": "slots",
    **{label.lower(): field for label, field in CONTEXT_WARNING_FIELDS.items()},
}
_OWNERSHIP = ("所属模板", "所属槽位")
_HEADER = re.compile(
    r"^[ \t]*(?P<label>" + "|".join(re.escape(x) for x in (*_LABELS, *CONTEXT_MACHINE_HEADERS, *_OWNERSHIP))
    + r")[ \t]*[:：](?P<value>.*)$", re.IGNORECASE,
)
_ASSIGNMENT = re.compile(r"^[ \t]*(⟦[^⟦⟧]+⟧)[ \t]*(=>|->|=|:)[ \t]?(.*)$")
_TOKEN = re.compile(r"⟦[^⟦⟧]+⟧")
_POINTER_SUFFIX = re.compile(r"[ \t]+@[ \t]+/[^\r\n]*$")
_WARNING_LABELS = frozenset(label.lower() for label in CONTEXT_WARNING_FIELDS)
_SENTENCE_BOUNDARY = re.compile(r"[{}]|<br\s*/?>\s*<br\s*/?>|\n+|(?<=[.!?])(?:[\"'”’)]*)(?=\s|$)\s+|(?<=[。！？])\s*", re.I)


def _field(row: object, name: str) -> str:
    value = row.get(name, "") if isinstance(row, Mapping) else getattr(row, name, "")
    return value if isinstance(value, str) else ""


def _parse(context: str) -> tuple[dict[str, str], dict[str, str], list[str], list[str]]:
    fields: dict[str, list[tuple[str, str]]] = {}
    slots: dict[str, list[tuple[str, str]]] = {}
    loose: list[str] = []
    ownership: list[str] = []
    parts = re.split(r"(\r\n|\r|\n)", context)
    lines, endings = parts[::2], [*parts[1::2], ""]

    def value_of(block: list[tuple[str, str]]) -> str:
        return "".join(value + ending for value, ending in block[:-1]) + block[-1][0]

    section: str | None = None
    token: str | None = None
    index = 0
    while index < len(lines):
        line, ending = lines[index], endings[index]
        match = _HEADER.match(line)
        if match:
            label, value = match.group("label"), match.group("value")
            normalized_label = label.lower()
            if normalized_label in _OWNERSHIP:
                # Ownership is translator-facing provenance.  Keep the full
                # block, including wrapped continuation lines, while machine
                # headers encountered afterwards still terminate the block.
                block = [(line, ending)]
                index += 1
                while index < len(lines) and not _HEADER.match(lines[index]):
                    block.append((lines[index], endings[index]))
                    index += 1
                ownership.append(value_of(block))
                section = "ownership"
                token = None
                continue
            section = _LABELS.get(normalized_label)
            token = None
            if normalized_label in _WARNING_LABELS:
                # Writer diagnostics can occur before metadata or after Slots.
                # They are scalar evidence, never a continuation of a source
                # sentence/slot, and must survive either writer layout.
                fields[section] = [(value.removeprefix(" "), ending)]
                section = None
                index += 1
                continue
            if section is None:
                # Pretty-printed identity JSON is a whole block. Consume its
                # exact JSON span, then resume at any real English suffix.
                raw = value
                if not value.strip() or value.lstrip().startswith(("[", "{")):
                    raw = "\n".join([value, *lines[index + 1:]])
                stripped = raw.lstrip()
                if stripped.startswith(("[", "{")):
                    try:
                        _, end = json.JSONDecoder().raw_decode(stripped)
                    except ValueError:
                        # A damaged identity block must not expose its AST.
                        index += 1
                        while index < len(lines) and not _HEADER.match(lines[index]):
                            index += 1
                        continue
                    consumed = len(raw) - len(stripped) + end
                    index += raw[:consumed].count("\n") + 1
                else:
                    index += 1
                    # Wrapped scalar metadata uses indentation. Unindented
                    # source suffixes remain display content.
                    while index < len(lines) and lines[index][:1].isspace() and not _HEADER.match(lines[index]):
                        index += 1
                continue
            if section != "slots":
                if label.isascii() and value.startswith(" "):
                    value = value[1:]
                fields[section] = [(value, ending)]
            index += 1
            continue
        assignment = _ASSIGNMENT.match(line)
        if section == "slots" and assignment:
            token, operator, value = assignment.groups()
            if token in slots and operator in ("->", "=>"):
                token = None
            else:
                if operator in ("->", "=>"):
                    value = _POINTER_SUFFIX.sub("", value)
                slots[token] = [(value, ending)]
        elif section == "slots" and token:
            slots[token].append((line, ending))
        elif section and section != "slots":
            fields[section].append((line, ending))
        elif line.strip():
            loose.append(line)
        index += 1
    return (
        {key: value_of(value) for key, value in fields.items()},
        {key: value_of(value) for key, value in slots.items()},
        loose,
        ownership,
    )


def _representative(expression: str) -> str:
    """Select a readable choice arm; this is not a runtime branch proof.

    structured_templates renders representatives from AST nodes/SlotSpec,
    whereas this boundary receives only exported balanced source expressions.
    Keep this scanner limited to that display grammar.
    """
    if "{" not in expression:
        return expression.replace("∅", "")
    result: list[str] = []
    index = 0
    while index < len(expression):
        character = expression[index]
        if character != "{":
            if character != "∅":
                result.append(character)
            index += 1
            continue
        closing = _matching_brace(expression, index)
        if closing is None:
            result.append(expression[index:])
            break
        body = expression[index + 1:closing]
        if body.startswith("BuildingBlock:") and "{" not in body:
            result.append("[" + body.removeprefix("BuildingBlock:") + "]")
        else:
            arms = _choice_arms(body)
            if len(arms) == 1:
                result.append("{" + _representative(body) + "}")
            else:
                values = (_representative(arm) for arm in arms)
                result.append(next((value for value in values if value.strip()), ""))
        index = closing + 1
    return "".join(result)


def _contract_slots(contract: Mapping | None) -> dict[str, str]:
    """Read only explicit slot expressions from a sidecar contract."""

    if not isinstance(contract, Mapping):
        return {}
    records: list[object] = []
    for field in ("slots", "slot_sources"):
        value = contract.get(field)
        if isinstance(value, list):
            records.extend(value)
    result: dict[str, str] = {}
    for record in records:
        if not isinstance(record, Mapping):
            continue
        token = record.get("token")
        expression = record.get("source_expression", record.get("expression"))
        if not isinstance(token, str) or not _TOKEN.fullmatch(token):
            continue
        if not isinstance(expression, str) or not expression or _remove_cjk_payload(expression) != expression:
            continue
        result.setdefault(token, expression)
    return result


def _clean_parts(
    context: str | None,
) -> tuple[dict[str, str], dict[str, str], list[str], dict[str, bool], dict[str, bool], dict[str, str]]:
    """Parse a context after cleanup and retain contamination markers.

    Cleanup may leave a structurally valid but empty fragment.  Keep that
    distinction so an exact source fallback can replace the fragment rather
    than being hidden by it, while still preserving the cleaned fragment when
    no fallback exists.
    """

    raw_fields, raw_slots, _, ownership = _parse(context or "")
    fields: dict[str, str] = {}
    contaminated_fields: dict[str, bool] = {}
    for name, value in raw_fields.items():
        fields[name] = _remove_cjk_payload(value)
        contaminated_fields[name] = fields[name] != value

    slots: dict[str, str] = {}
    contaminated_slots: dict[str, bool] = {}
    for token, value in raw_slots.items():
        slots[token] = _remove_cjk_payload(value)
        contaminated_slots[token] = slots[token] != value
    return fields, slots, ownership, contaminated_fields, contaminated_slots, raw_fields


def _choose_fragment(
    current: str,
    fallback: str,
    contaminated: bool,
) -> str:
    """Prefer exact fallback over a contaminated current fragment."""

    if current and not contaminated:
        return current
    return fallback or current


def _slot_content_present(value: str, expression: str) -> bool:
    """Check explicit source content without inventing a slot binding."""

    expression = expression.strip()
    if not expression or expression == "∅":
        return True
    candidates = {expression, _representative(expression)}
    if expression.startswith("{"):
        closing = _matching_brace(expression, 0)
        if closing == len(expression) - 1:
            arms = _choice_arms(expression[1:-1])
            if any(not arm.strip() or arm.strip() == "∅" for arm in arms):
                return True
            candidates.update(arm.strip() for arm in arms if arm.strip())
            candidates.update(_representative(arm).strip() for arm in arms if arm.strip())
    return any(candidate and candidate != "∅" and candidate in value for candidate in candidates)


def _source_fragment_complete(value: str, slots: Mapping[str, str]) -> bool:
    """Require each supplied source slot to leave evidence in the fragment."""

    return all(
        token in value or _slot_content_present(value, expression)
        for token, expression in slots.items()
    )


def _readable_expression(value: str) -> str:
    """Keep source choices, but show opaque invocation names rather than AST JSON."""
    if "{" not in value:
        return value
    decoder = json.JSONDecoder()
    output, cursor = [], 0
    while cursor < len(value):
        opening = value.find("{", cursor)
        if opening < 0:
            output.append(value[cursor:])
            break
        output.append(value[cursor:opening])
        try:
            node, end = decoder.raw_decode(value, opening)
        except ValueError:
            output.append("{")
            cursor = opening + 1
            continue
        if isinstance(node, dict):
            name = node.get("buildingBlock")
            output.append(name + ("(…)" if node.get("params") else "()")
                          if isinstance(name, str) else "〔动态片段〕")
        else:
            output.append(value[opening:end])
        cursor = end
    return _normalize_choices("".join(output))


def _nearest_sentence(value: str, *, before: bool) -> str:
    value = _readable_expression(value).strip()
    sentences = []
    start = depth = 0
    for match in _SENTENCE_BOUNDARY.finditer(value):
        if match.group() == "{":
            depth += 1
        elif match.group() == "}":
            depth = max(0, depth - 1)
        elif depth == 0:
            boundary = match.start()
            if not match.group().startswith("<"):
                boundary += len(match.group().rstrip())
            if sentence := value[start:boundary].strip():
                sentences.append(sentence)
            start = match.end()
    if tail := value[start:].strip():
        sentences.append(tail)
    if not sentences:
        return ""
    sentence = sentences[-1 if before else 0]
    if len(sentence) <= 100:
        return sentence
    return "…" + sentence[-99:] if before else sentence[:99] + "…"


def ownership_lines(route: str, owners: Sequence[RowProvenance]) -> list[str]:
    slots_by_label: dict[str, set[tuple[str, ...]]] = {}
    for owner in owners:
        label = f"{route}::{owner.owner_key}" if route else owner.owner_key
        label = label.replace("\r", "\\r").replace("\n", "\\n")
        slots_by_label.setdefault(label, set()).add(owner.slot_names)

    lines = []
    for label, bindings in slots_by_label.items():
        lines.append("所属模板：" + label)
        if len(bindings) == 1:
            tokens, = bindings
            if len(tokens) == 1:
                lines.append("所属槽位：" + tokens[0])
    return lines


def translator_context(
    row: object,
    *,
    fallback_context: str | None = None,
    contract: Mapping | None = None,
    owners: Sequence[RowProvenance] | None = None,
    include_slots: bool = True,
) -> str:
    """Render one row with its exact source contract and ownership evidence.

    ``fallback_context`` must come from the same exact identity (or from
    source members whose relationship the caller has already verified).
    Missing neighbours stay empty; this function performs no row lookup.
    """
    current, slots, current_ownership, current_contaminated, slot_contaminated, raw_current = _clean_parts(
        _field(row, "context")
    )
    fallback, fallback_slots, fallback_ownership, _, _, raw_fallback = _clean_parts(fallback_context)
    # A current exact row is authoritative.  Baseline context only supplies
    # ownership when the current row has none, avoiding stale owners leaking
    # back after the current membership projection has removed them.
    if owners is None:
        ownership = current_ownership or fallback_ownership
    else:
        route = _field(row, "relative_path") or _field(contract, "relative_path")
        ownership = ownership_lines(route, owners)
    # Older sanitizer output lost the Chinese neighbour labels, leaving the
    # exact source suffix stuck to Complete sentence. Match only the supplied
    # authoritative suffix, never infer adjacency from similar English text.
    neighbours = [fallback[key] for key in ("before", "after") if key in fallback]
    suffix = "\n" + "\n".join(neighbours)
    if any(neighbours):
        for name in ("full", "expression"):
            value = current.get(name, "")
            if value.endswith(suffix):
                current[name] = value.removesuffix(suffix)
    contract_slots = _contract_slots(contract)
    merged_slots = dict(fallback_slots)
    merged_slots.update({token: value for token, value in slots.items()
                         if not slot_contaminated[token] or token not in merged_slots})
    merged_slots.update(contract_slots)
    slots = merged_slots
    original = _field(row, "original")
    expression = _choose_fragment(
        current.get("expression", ""),
        fallback.get("expression", ""),
        current_contaminated.get("expression", False),
    )
    complete = _choose_fragment(
        current.get("full", ""),
        fallback.get("full", ""),
        current_contaminated.get("full", False),
    )
    proved_expression = _field(contract, "source_expression")
    if _remove_cjk_payload(proved_expression) != proved_expression:
        proved_expression = ""
    if proved_expression and not expression.startswith(proved_expression + "\n"):
        expression = proved_expression
    full = complete or expression or original
    # Completeness is a source-proof question, not a baseline display spelling
    # question. Historical contexts may escape a literal tutorial tag while
    # the current source contract retains it verbatim. Never let that spelling
    # replace current slot evidence and falsely demote a complete current
    # frame to its historical fallback. This does not decode HTML or equate
    # markup with literal tags; slots absent from the contract still require
    # the exact fallback evidence, and genuinely partial frames still fall back.
    source_slots = dict(fallback_slots)
    source_slots.update(contract_slots)
    fallback_source = fallback.get("expression") or fallback.get("full", "")
    if (
        full
        and fallback_source
        and source_slots
        and not _source_fragment_complete(full, source_slots)
    ):
        full = fallback_source
    before = _choose_fragment(current.get("before", ""), fallback.get("before", ""),
                              current_contaminated.get("before", False))
    after = _choose_fragment(current.get("after", ""), fallback.get("after", ""),
                             current_contaminated.get("after", False))
    is_template = bool(contract and "source_window" in contract) or _field(row, "key").endswith(
        (".__template__", ".__body_template__", ".__postpositive_template__"))
    if slots and not (complete and full == complete):
        full = _TOKEN.sub(lambda match: slots.get(match.group(), match.group()), full)
    raw_full = raw_current.get("full", raw_current.get("expression",
                       raw_fallback.get("full", raw_fallback.get("expression", original))))
    has_branch = "|" in original and ("{" in original or "[" in original)
    show_full = is_template or bool(ownership or slots or _TOKEN.search(original)) or has_branch or raw_full != original or full != original
    lines = []
    if show_full:
        lines.append("完整句子：" + full)
    lines.extend(("上文：" + _nearest_sentence(before, before=True),
                  "下文：" + _nearest_sentence(after, before=False)))
    for block in ownership:
        label, separator, value = block.partition("：")
        if not separator:
            label, separator, value = block.partition(":")
        lines.append(label.strip() + "：" + value)
    for name in CONTEXT_WARNING_FIELDS:
        field = CONTEXT_WARNING_FIELDS[name]
        if value := current.get(field) or fallback.get(field):
            lines.append(name + ": " + value)
    if include_slots and (is_template or slots):
        lines.append("包含槽位：")
        lines.extend(token + " = " + value for token, value in slots.items())
    return "\n".join(lines)


__all__ = ["RowProvenance", "translator_context"]
