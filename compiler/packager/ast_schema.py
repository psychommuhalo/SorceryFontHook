"""Shared shape and token vocabulary for the Sorcery source AST."""

from __future__ import annotations

import re
from collections.abc import Callable, Mapping
from typing import Literal


BARRIER_KEYS = frozenset({"action", "doFuncs", "set", "get", "divert", "return", "option", "func"})
RENDER_KEYS = frozenset({"tag", "cycle", "random", "sequence"})
DYNAMIC_KEYS = RENDER_KEYS | {"condition"}
CONDITION_BRANCHES = ("then", "otherwise")
CONDITION_FIELDS = frozenset(("condition", *CONDITION_BRANCHES))
PURE_EXPRESSION_FUNCS = frozenset({
    "Add", "And", "Divide", "Equals", "FlagIsNotSet", "FlagIsSet",
    "GreaterThan", "GreaterThanOrEqualTo", "HasNotRead", "HasRead",
    "LessThan", "LessThanOrEqualTo", "Mod", "Multiply", "Not", "NotEquals", "Or",
    "Subtract",
})
WORD = re.compile(r"[A-Za-z0-9]+")
VISIBLE_WORD = re.compile(r"[A-Za-z0-9]+(?:['\u2019][A-Za-z0-9]+)*")
ReadOnlyMode = Literal["expression", "body", "definition", "probe"]


def is_condition_node(value: object) -> bool:
    return (
        isinstance(value, Mapping)
        and "condition" in value
        and "then" in value
        and set(value).issubset(CONDITION_FIELDS)
    )


def is_render_node(value: object) -> str | None:
    """Return the selector key of a render wrapper with list alternatives."""
    if not isinstance(value, Mapping) or len(value) != 1:
        return None
    key = next(iter(value))
    return key if key in RENDER_KEYS and isinstance(value[key], list) else None


def is_structured_render_node(value: object) -> bool:
    """Recognize structured slots before the caller proves their purity."""
    if not isinstance(value, Mapping) or not BARRIER_KEYS.isdisjoint(value):
        return False
    if "condition" in value:
        return is_condition_node(value) and isinstance(value["condition"], str)
    return len(value) == 1 and next(iter(value)) in RENDER_KEYS


def is_control_node(value: object, path: tuple[str | int, ...]) -> bool:
    """Recognize controls while allowing named containers to use control keywords."""
    return (
        isinstance(value, Mapping)
        and (not path or path[-1] not in {"stitches", "buildingBlocks"})
        and "buildingBlock" not in value
        and not BARRIER_KEYS.isdisjoint(value)
    )


def pure_return_body(value: object) -> object | None:
    if (isinstance(value, list) and len(value) == 1
            and isinstance(value[0], Mapping) and set(value[0]) == {"return"}):
        return value[0]["return"]
    return None


def is_read_only_expr(
    value: object, blocks: Mapping[str, object], visiting: set[str] | None = None, *,
    mode: ReadOnlyMode = "expression",
) -> bool:
    """Prove a predicate without evaluating it.

    Expression permits bare return mappings. Body parses function params as
    a single expression. Definition checks call arguments in the caller's
    context. Probe also accepts non-mutating selectors.
    """
    return _read_only(value, blocks, set() if visiting is None else visiting, mode)


def is_read_only_condition(
    value: object, blocks: Mapping[str, object], visiting: set[str] | None = None, *,
    mode: ReadOnlyMode = "expression",
) -> bool:
    """Require a non-empty predicate mapping and prove its expression read-only."""
    return isinstance(value, Mapping) and bool(value) and is_read_only_expr(value, blocks, visiting, mode=mode)


def _read_only(value: object, blocks: Mapping[str, object], visiting: set[str], mode: ReadOnlyMode) -> bool:
    if value is None or isinstance(value, (str, int, float, bool)):
        return True
    if isinstance(value, list):
        return all(_read_only(item, blocks, visiting, mode) for item in value)
    if not isinstance(value, Mapping):
        return False
    if not value:
        return mode in {"expression", "probe"}
    keys = set(value)
    if keys == {"get"}:
        return _read_only(value["get"], blocks, visiting, mode)
    if "func" in value:
        name = value["func"]
        if not isinstance(name, str) or name not in PURE_EXPRESSION_FUNCS or keys - {"func", "params"}:
            return False
        params = value.get("params", [])
        if mode == "body":
            return _read_only(params, blocks, visiting, mode)
        if isinstance(params, Mapping):
            params = params.values()
        elif not isinstance(params, list):
            return False
        return all(_read_only(item, blocks, visiting, mode) for item in params)
    if mode == "probe" and (selector := is_render_node(value)) is not None:
        return _read_only(value[selector], blocks, visiting, mode)
    if "buildingBlock" in value:
        target = value["buildingBlock"]
        if (keys - {"buildingBlock", "params"} or not isinstance(target, str)
                or target in visiting or target not in blocks):
            return False
        next_visiting = visiting | {target}
        params = value.get("params", {})
        argument_path = visiting if mode == "definition" else next_visiting
        if not isinstance(params, Mapping) or not all(
            _read_only(item, blocks, argument_path, mode) for item in params.values()
        ):
            return False
        definition = blocks[target]
        if mode != "expression":
            body = pure_return_body(definition)
            return body is not None and _read_only(body, blocks, next_visiting, mode)
        if isinstance(definition, list) and len(definition) == 1:
            definition = definition[0]
        return (isinstance(definition, Mapping) and set(definition) == {"return"}
                and _read_only(definition["return"], blocks, next_visiting, mode))
    return False


def is_nullable_node(
    value: object, *, condition: Callable[[object], bool] = is_condition_node,
    silent: Callable[[object], bool] | None = None,
) -> bool:
    """Check whether a source branch can render empty."""
    if isinstance(value, str):
        return value == ""
    if isinstance(value, list):
        return all(is_nullable_node(item, condition=condition, silent=silent) for item in value)
    if not isinstance(value, Mapping):
        return False
    if silent is not None and silent(value):
        return True
    if condition(value):
        return any(is_nullable_node(value.get(key, ""), condition=condition, silent=silent)
                   for key in CONDITION_BRANCHES)
    selector = is_render_node(value)
    return selector is not None and any(
        is_nullable_node(item, condition=condition, silent=silent) for item in value[selector]
    )


def slot_token_name(
    representative: object, *, style: Literal["body", "structured", "building-block"] = "body",
) -> str:
    """Derive names using the spelling already persisted by each producer."""
    if style == "building-block":
        words = WORD.findall(representative) if isinstance(representative, str) else []
        return "".join(word[:1].upper() + word[1:] for word in words) or "BuildingBlock"
    if not isinstance(representative, str):
        return "Value"
    text = re.sub(r"<[^>]*>", " ", representative)
    if style == "structured":
        if representative == "I'll":
            return "Ill"
        return "".join(word[:1].upper() + word[1:] for word in WORD.findall(text)[:4]) or "Value"

    words = [word.replace("'", "").replace("\u2019", "") for word in VISIBLE_WORD.findall(text)[:4]]
    if words and not words[0][0].isalpha():
        words = WORD.findall(text)
        first_alpha = next((i for i, word in enumerate(words) if word[0].isalpha()), len(words))
        words = words[first_alpha:first_alpha + 4]
    name = "".join(word[:1].upper() + word[1:] for word in words) or "Value"
    return "OrText" if name == "Or" else name
