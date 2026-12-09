"""Compile runtime layout JSON v2/v3 to the little-endian RLB01 format."""

from __future__ import annotations

import re
import struct
from typing import Any

_BRANCH_CONTRACT = "sorcery-branch-flush-hook-contract/v1"
_MAX_FILE = 16 * 1024 * 1024
_MAX_OUTPUT = 1024 * 1024


def _varuint(value: int) -> bytes:
    result = bytearray()
    while value >= 128:
        result.append((value & 127) | 128)
        value >>= 7
    result.append(value)
    return bytes(result)


def _text(value: Any) -> bytes:
    if not isinstance(value, str):
        raise ValueError("expected a string")
    return value.encode("utf-8")


def _identity(value: Any) -> bytes:
    text = _text(value)
    if not text or len(text) > 16 * 1024 or b"\0" in text:
        raise ValueError("invalid layout identity")
    return text


def _number(value: Any, lower: int, upper: int) -> int:
    if type(value) != int or not lower <= value <= upper:
        raise ValueError("layout integer out of range")
    return value


def _array(value: Any, lower: int, upper: int) -> list:
    if not isinstance(value, list) or not lower <= len(value) <= upper:
        raise ValueError("layout array size out of range")
    return value


class _Strings:
    def __init__(self) -> None:
        self.indices: dict[bytes, int] = {}
        self.data = bytearray()
        self.offsets = bytearray(b"\0\0\0")

    def index(self, value: bytes) -> int:
        if value not in self.indices:
            if len(self.indices) == 65536 or len(self.data) + len(value) >= _MAX_FILE:
                raise ValueError("RLB string pool is too large")
            self.indices[value] = len(self.indices)
            self.data.extend(value)
            self.offsets.extend(len(self.data).to_bytes(3, "little"))
        return self.indices[value]

    def ref(self, value: bytes) -> bytes:
        return _varuint(self.index(value))

    def path(self, value: bytes, parent: bytes) -> bytes:
        relative = value.startswith(parent + b"/")
        suffix = value[len(parent):] if relative else value
        return _varuint(self.index(suffix) * 2 + relative)


def _literal(value: Any) -> bytes:
    text = _text(value)
    if not text or len(text) > _MAX_OUTPUT:
        raise ValueError("invalid literal operation")
    return text


def _concat(row: dict, parent: bytes, strings: _Strings) -> bytes:
    captures = _array(row["captures"], 0, 64)
    operations = _array(row["operations"], 1, 256)
    output = bytearray(_varuint(len(captures)) + _varuint(len(operations)))
    paths = set()
    for slot, capture in enumerate(captures, 1):
        _number(capture["slot"], slot, slot)
        path = _identity(capture["runtime_path"])
        if path in paths:
            raise ValueError("duplicate capture path")
        paths.add(path)
        output.extend(strings.path(path, parent))

    used = set()
    literal_bytes = 0
    for operation in operations:
        kind = operation["kind"]
        if kind == "literal":
            text = _literal(operation["text"])
            literal_bytes += len(text)
            output.extend(b"\0" + strings.ref(text))
        elif kind == "slot":
            slot = _number(operation["slot"], 1, len(captures))
            if slot in used:
                raise ValueError("duplicate slot operation")
            used.add(slot)
            output.append(slot)
        else:
            raise ValueError("unknown concat operation")
    if len(used) != len(captures) or literal_bytes > _MAX_OUTPUT:
        raise ValueError("invalid concat output")
    return output


def _branch(row: dict, strings: _Strings) -> bytes:
    if row["hook_contract_id"] != _BRANCH_CONTRACT:
        raise ValueError("unknown branch hook contract")
    begin, end = _array(row["window"], 2, 2)
    _number(begin, 0, 0xFFFFFFFF)
    _number(end, begin + 1, 0xFFFFFFFF)
    captures = _array(row["captures"], 1, 256)
    branches = _array(row["branches"], 1, 64)
    output = bytearray(_varuint(begin) + _varuint(end) + strings.ref(_identity(row["layout_id"])))
    output.extend(_varuint(len(captures)) + _varuint(len(branches)))
    capture_indices = {}
    capture_slots = []
    capture_sizes = []
    for capture in captures:
        path = _identity(capture["path"])
        if path != _identity(capture["id"]) or path in capture_indices:
            raise ValueError("invalid branch capture identity")
        kind = capture["kind"]
        if kind not in ("slot", "literal"):
            raise ValueError("unknown branch capture kind")
        slot = _number(capture["slot"], 1, 64) if kind == "slot" else 0
        text = _text(capture["expected_text"])
        if len(text) > _MAX_OUTPUT:
            raise ValueError("branch capture exceeds output limit")
        capture_indices[path] = len(capture_slots)
        capture_slots.append(slot)
        capture_sizes.append(len(text))
        output.extend(strings.ref(path) + bytes([slot]) + strings.ref(text))

    previous_id = b""
    signatures = set()
    all_required = set()
    for branch in branches:
        identity = _identity(branch["id"])
        if identity <= previous_id:
            raise ValueError("branch IDs must be strictly ordered")
        previous_id = identity
        required = tuple(capture_indices[_identity(path)] for path in
                         _array(branch["required_captures"], 1, len(captures)))
        required_set = set(required)
        if list(required) != sorted(required_set) or required in signatures:
            raise ValueError("invalid branch capture signature")
        signatures.add(required)
        all_required.update(required)
        operations = _array(branch["operations"], 1, 256)
        diverts = _array(branch["tail_diverts"], 0, 64)
        output.extend(strings.ref(identity) + _varuint(len(required)) + bytes(required))
        output.extend(_varuint(len(operations)))
        used = set()
        output_size = 0
        for operation in operations:
            kind = operation["kind"]
            if kind == "literal":
                text = _literal(operation["text"])
                output_size += len(text)
                output.extend(b"\0" + strings.ref(text))
            elif kind == "slot":
                index = capture_indices[_identity(operation["capture"])]
                if index not in required_set or not capture_slots[index] or index in used:
                    raise ValueError("invalid branch slot operation")
                used.add(index)
                output_size += capture_sizes[index]
                output.extend(bytes([1, index]))
            else:
                raise ValueError("unknown branch operation")
        if output_size > _MAX_OUTPUT:
            raise ValueError("branch output exceeds output limit")
        output.extend(_varuint(len(diverts)))
        paths = set()
        destinations = set()
        for divert in diverts:
            path, destination = _identity(divert["path"]), _identity(divert["destination"])
            if path in paths or destination in destinations:
                raise ValueError("duplicate tail divert")
            paths.add(path)
            destinations.add(destination)
            output.extend(strings.ref(path) + strings.ref(destination))
    if len(all_required) != len(captures):
        raise ValueError("unused branch capture")
    return output


def _validate_dependencies(concat: list) -> None:
    dependencies = {
        _identity(row["layout_id"]): [
            _identity(dep) for dep in _array(row["dependencies"], 0, len(concat))
        ]
        for _, row in concat
    }
    depths: dict[bytes, int] = {}
    active = set()

    def visit(identity: bytes, level: int) -> int:
        if identity in active or identity not in dependencies:
            raise ValueError("cyclic or unknown layout dependency")
        if level > 16:
            raise ValueError("layout dependency depth exceeded")
        if identity not in depths:
            active.add(identity)
            children = dependencies[identity]
            if len(children) != len(set(children)):
                raise ValueError("duplicate layout dependency")
            depths[identity] = 1 + max((visit(child, level + 1) for child in children), default=0)
            active.remove(identity)
        if level + depths[identity] - 1 > 16:
            raise ValueError("layout dependency depth exceeded")
        return depths[identity]

    for identity in dependencies:
        visit(identity, 1)


def compile_rlb(document: dict) -> bytes:
    """Return deterministic RLB01, with concat provenance and graph edges compiled out."""
    try:
        return _compile_rlb(document)
    except (IndexError, KeyError, TypeError, OverflowError, struct.error) as error:
        raise ValueError("invalid runtime layout document") from error


def _compile_rlb(document: dict) -> bytes:
    schema = _number(document["schema_version"], 2, 3)
    registry = _text(document["registry_sha256"])
    if not re.fullmatch(rb"[0-9a-f]{64}", registry):
        raise ValueError("invalid layout registry digest")
    strings = _Strings()
    registry_index = strings.index(registry)
    identities = set()
    concat = []
    branches = []
    for row in _array(document["layouts"], 0, 8192):
        identity = _identity(row["layout_id"])
        if identity in identities:
            raise ValueError("duplicate layout ID")
        identities.add(identity)
        backend = row["backend"] if schema == 3 else "concat-v2"
        if backend == "concat-v2":
            concat.append((_identity(row["runtime_path"]), row))
        elif backend == "branch-flush-v1":
            begin = _number(row["window"][0], 0, 0xFFFFFFFF)
            branches.append((_identity(row["parent_runtime_path"]), begin, row))
        else:
            raise ValueError("unknown layout backend")
    concat.sort(key=lambda entry: entry[0])
    branches.sort(key=lambda entry: entry[:2])
    _validate_dependencies(concat)

    # Header, sorted concat and branch indexes, records, 24-bit string end
    # offsets (including the initial zero), then the concatenated UTF-8 strings.
    index = bytearray()
    records = bytearray()

    def add_index(path: bytes) -> None:
        pieces = path.split(b"/", 3)
        prefix = b"/".join(pieces[:-1]) + b"/" if len(pieces) == 4 else b""
        tail = pieces[-1] if prefix else path
        index.extend(struct.pack("<HHI", strings.index(prefix), strings.index(tail), len(records)))

    previous_path = b""
    for path, row in concat:
        if path == previous_path:
            raise ValueError("duplicate concat runtime path")
        previous_path = path
        add_index(path)
        records.extend(_concat(row, path, strings))
    previous_parent, previous_end = b"", 0
    for parent, begin, row in branches:
        if parent == previous_parent and begin < previous_end:
            raise ValueError("overlapping branch windows")
        add_index(parent)
        records.extend(_branch(row, strings))
        previous_parent, previous_end = parent, row["window"][1]

    header = struct.pack("<8s6I", b"RLB01", len(concat), len(branches), len(strings.indices),
                         len(records), len(strings.data), registry_index)
    result = b"".join((header, index, records, strings.offsets, strings.data))
    if len(result) > _MAX_FILE:
        raise ValueError("RLB file is too large")
    return result
