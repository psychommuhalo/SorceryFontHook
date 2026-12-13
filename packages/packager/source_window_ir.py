"""Read-only coordinates and traversal for joined Sorcery source documents."""

from __future__ import annotations

from collections.abc import Callable, Iterable, Iterator, Mapping
from dataclasses import dataclass

from .ast_schema import BARRIER_KEYS, CONDITION_BRANCHES, is_condition_node, is_render_node
from .primitives import ImportValidationError, _pointer_tokens, canonical_pointer, child_pointer, resolve_pointer


SourcePath = tuple[str | int, ...]
ChildItems = Callable[[object], Iterable[tuple[str | int, object]]]
OpaqueText = Callable[[object, SourcePath], str | None]


def source_children(value: object) -> Iterable[tuple[str | int, object]]:
    if isinstance(value, list):
        return enumerate(value)
    if isinstance(value, Mapping):
        return value.items()
    return ()


@dataclass(frozen=True, slots=True)
class SourceNode:
    path: SourcePath
    ordinal: tuple[int, ...]
    value: object

    @property
    def json_pointer(self) -> str:
        return canonical_pointer(self.path)


def walk_source(
    value: object, path: SourcePath = (), *, children: ChildItems = source_children,
) -> Iterator[SourceNode]:
    """Visit source nodes depth-first, numbering the children exposed by the traversal."""
    pending = [SourceNode(path, (), value)]
    while pending:
        node = pending.pop()
        yield node
        child_nodes = (
            SourceNode((*node.path, key), (*node.ordinal, position), child)
            for position, (key, child) in enumerate(children(node.value))
            if not isinstance(node.value, Mapping) or isinstance(key, str)
        )
        pending.extend(reversed(tuple(child_nodes)))


def render_children(
    value: object, *, condition_before_controls: bool = False,
) -> Iterable[tuple[str | int, object]]:
    """Walk visible branches through older shapes without walking invocation parameters."""
    if not isinstance(value, Mapping):
        return source_children(value)
    if "buildingBlock" in value and (
        not condition_before_controls or isinstance(value["buildingBlock"], str)
    ):
        return ()
    has_control = not BARRIER_KEYS.isdisjoint(value)
    if "condition" in value and (condition_before_controls or not has_control):
        return ((label, value[label]) for label in CONDITION_BRANCHES if label in value)
    if has_control:
        return ()
    return ((str(key), child) for key, child in value.items() if key != "params")


def window_bounds(window: object) -> tuple[int, int]:
    if (
        not isinstance(window, (tuple, list)) or len(window) != 2
        or any(isinstance(bound, bool) or not isinstance(bound, int) for bound in window)
        or not 0 <= window[0] < window[1]
    ):
        raise ImportValidationError(f"invalid source window: {window}")
    return window[0], window[1]


@dataclass(frozen=True, slots=True)
class SourceWindowItem:
    index: int
    json_pointer: str
    value: object


@dataclass(frozen=True, slots=True)
class SourceWindowIR:
    """A half-open slice of one source array, retaining absolute child pointers."""

    json_pointer: str
    window: tuple[int, int]
    items: tuple[SourceWindowItem, ...]

    @classmethod
    def from_document(cls, document: object, json_pointer: str, window: object) -> SourceWindowIR:
        return cls.from_list(resolve_pointer(document, json_pointer), json_pointer, window)

    @classmethod
    def from_list(cls, source: object, json_pointer: str, window: object) -> SourceWindowIR:
        start, end = window_bounds(window)
        if not isinstance(source, list) or end > len(source):
            raise ImportValidationError(f"source window is stale: {json_pointer}")
        items = tuple(
            SourceWindowItem(index, child_pointer(json_pointer, index), source[index])
            for index in range(start, end)
        )
        return cls(json_pointer, (start, end), items)

    @property
    def values(self) -> list[object]:
        return [item.value for item in self.items]

    @property
    def literal_segments(self) -> tuple[tuple[SourceWindowItem, ...], ...]:
        """Return literal runs before, between and after the direct nonliteral nodes."""
        segments: list[list[SourceWindowItem]] = [[]]
        for item in self.items:
            if isinstance(item.value, str):
                segments[-1].append(item)
            else:
                segments.append([])
        return tuple(tuple(segment) for segment in segments)


def pointer_sort_key(pointer: str, *, ascii_indices: bool = False) -> tuple[tuple[int, int | str], ...]:
    """Sort pointer descendants by numeric index, branch order, then name."""
    result: list[tuple[int, int | str]] = []
    for token in _pointer_tokens(pointer):
        if token.isdecimal() and (not ascii_indices or token.isascii()):
            result.append((0, int(token)))
        elif token in CONDITION_BRANCHES:
            result.append((1, CONDITION_BRANCHES.index(token)))
        else:
            result.append((2, token))
    return tuple(result)


def execution_path(document: object, pointer: str) -> str:
    """Derive selector and condition coordinates from source pointer ancestry."""
    current = document
    path = ["root"]
    pending_render: str | None = None
    for token in _pointer_tokens(pointer):
        if isinstance(current, Mapping) and token in current:
            if is_condition_node(current) and token in CONDITION_BRANCHES:
                path.append(token)
            if is_render_node(current) == token:
                pending_render = token
            current = current[token]
        elif isinstance(current, list) and token.isascii() and token.isdecimal() and (
            token == "0" or not token.startswith("0")
        ) and int(token) < len(current):
            if pending_render is not None:
                path.extend((pending_render, token))
                pending_render = None
            current = current[int(token)]
        else:
            raise ImportValidationError(f"source pointer is stale: {pointer}")
    return "/".join(path)


def visible_expression(
    value: object, path: SourcePath = (), *, empty_condition_arm: str = "",
    expression_conditions: bool = True, opaque_text: OpaqueText | None = None,
    representative: bool = False,
) -> str:
    """Render source syntax for review without evaluating the AST."""
    def render(node: object, node_path: SourcePath) -> str:
        if isinstance(node, str):
            return node
        if isinstance(node, list):
            return "".join(render(child, (*node_path, index)) for index, child in enumerate(node))
        if opaque_text is not None and (text := opaque_text(node, node_path)) is not None:
            return text
        if not isinstance(node, Mapping):
            return ""
        if is_condition_node(node) and (expression_conditions or isinstance(node["condition"], str)):
            then = render(node["then"], (*node_path, "then"))
            if representative and then:
                return then
            otherwise = render(node.get("otherwise", ""), (*node_path, "otherwise"))
            if representative:
                return otherwise
            return f"{{{then or empty_condition_arm}|{otherwise or empty_condition_arm}}}"
        selector = is_render_node(node)
        if selector is None:
            return ""
        alternatives = (render(child, (*node_path, selector, index))
                        for index, child in enumerate(node[selector]))
        if representative:
            text = next((alternative for alternative in alternatives if alternative), "")
            return f"[{text}]" if text and selector == "tag" else text
        inner = "|".join(alternative or "∅" for alternative in alternatives)
        return f"[{inner}]" if selector == "tag" else f"{{{inner}}}"

    return render(value, path)
