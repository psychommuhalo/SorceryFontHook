"""Enumerate source review sites in the original AST and referenced definitions."""
from collections.abc import Mapping, Sequence
from copy import deepcopy

from packages.packager.ast_schema import is_condition_node, is_read_only_condition, is_read_only_expr, is_render_node
from packages.packager.primitives import _canonical_sha256 as _sha, child_pointer as _child
from packages.packager.structured_templates import canonical_structure_fingerprint


def _scan(value, blocks, source_pointer, *, start=0, capture=False, frontier=False, statement=False):
    closure, body, evidence, exits, recursive = {}, [], [], [], []
    unknown = False
    def visit_call(node, pointer, stack, guards, mode):
        target, params = node["buildingBlock"], node.get("params", {})
        definition = blocks.get(target) if isinstance(target, str) else None
        if not isinstance(definition, list) or not isinstance(params, Mapping) or (not capture and mode == "body"):
            return False
        expression_only = not capture and mode == "expression"
        if expression_only and not is_read_only_expr(node, blocks, mode="probe"):
            return False
        definition_pointer = _child("/buildingBlocks", target)
        already_seen = target in closure
        if not already_seen:
            closure[target] = {"target": target, "definition_pointer": definition_pointer,
                               "definition_content_sha256": _sha(definition),
                               "definition_structure_fingerprint": canonical_structure_fingerprint(definition)}
        for name, param in params.items():
            visit(param, _child(_child(pointer, "params"), name), stack, guards, "expression")
        if any(name == target for name, _ in stack):
            recursive.append({"source_pointer": pointer, "source_sha256": _sha(node), "target": target,
                              "invocation_stack": [site for _, site in stack],
                              "definition_pointer": definition_pointer, "branch_guards": list(guards)})
        elif expression_only:
            visit(definition[0]["return"], _child(_child(definition_pointer, 0), "return"),
                  (*stack, (target, pointer)), guards, "expression")
        elif not frontier or not already_seen:
            visit(definition, definition_pointer, (*stack, (target, pointer)), guards)
        return True

    def visit(node, pointer, stack=(), guards=(), mode="body", offset=0):
        nonlocal unknown
        if isinstance(node, list):
            for index, item in enumerate(node, offset):
                visit(item, _child(pointer, index), stack, guards, mode)
            return
        expression = mode == "expression"
        if expression and (node is None or isinstance(node, (str, int, float, bool)) or (not capture and node == {})):
            return
        if isinstance(node, str) and mode == "body":
            if node or not capture:
                body.append({"source_pointer": pointer, "source_sha256": _sha(node),
                             "invocation_stack": [site for _, site in stack], "branch_guards": list(guards)})
            return
        keys = set(node) if isinstance(node, Mapping) else set()

        def child(key, child_mode):
            visit(node[key], _child(pointer, key), stack, guards, child_mode)

        if "buildingBlock" in keys and keys <= {"buildingBlock", "params"}:
            if visit_call(node, pointer, stack, guards, mode):
                return
        elif not expression and keys == {"set"}:
            args = node["set"]
            if (isinstance(args, list) and len(args) == 2
                    and ((isinstance(args[0], str) and args[0])
                         or (isinstance(args[0], Mapping) and set(args[0]) == {"get"}))):
                child("set", "expression")
                evidence.append({"source_pointer": pointer, "source_sha256": _sha(node)})
                return
        elif not expression and keys == {"doFuncs"} and isinstance(node["doFuncs"], list):
            child("doFuncs", "statement")
            return
        elif not expression and is_condition_node(node):
            if (isinstance(node["condition"], Mapping) and node["condition"]
                    and all(isinstance(node.get(arm, []), list) for arm in ("then", "otherwise"))):
                child("condition", "expression")
                for arm in ("then", "otherwise"):
                    if arm in node:
                        guard = {"source_pointer": pointer, "condition_sha256": _sha(node["condition"]), "branch": arm}
                        visit(node[arm], _child(pointer, arm), stack, (*guards, guard))
                return
        elif capture and not expression and keys == {"return"} and stack:
            child("return", "expression")
            return
        elif not expression and keys == {"divert"} and isinstance(node["divert"], str) and node["divert"]:
            exits.append({"source_pointer": pointer, "source_sha256": _sha(node), "target": node["divert"],
                          "invocation_stack": [site for _, site in stack], "branch_guards": list(guards)})
            return
        elif mode != "body" and keys == {"get"}:
            child("get", "expression")
            return
        elif mode != "body" and "func" in keys and keys <= {"func", "params"}:
            # Opaque frontiers retain the complete statement around unknown functions.
            params = node.get("params", [])
            if (isinstance(params, (list, Mapping)) and isinstance(node["func"], str)
                    and (frontier or is_read_only_expr({"func": node["func"]}, {}, mode="probe"))):
                items = enumerate(params) if isinstance(params, list) else params.items()
                for name, param in items:
                    visit(param, _child(_child(pointer, "params"), name), stack, guards, "expression")
                return
        elif (expression or (capture and mode == "body")) and (selector := is_render_node(node)) is not None:
            child(selector, mode)
            return
        unknown = True

    visit(value, source_pointer, mode="statement" if statement else "body", offset=start)
    has_frontier = bool(exits or recursive)
    if capture and (unknown or (not frontier and has_frontier)):
        return None
    return {"source_pointer": source_pointer, "source_sha256": _sha(value),
            "definition_closure": list(closure.values()), "evidence": evidence,
            **({"body_occurrences": body} if capture else {"transparent": not (unknown or body or has_frontier)}),
            **({"control_exits": exits, "recursive_edges": recursive} if frontier else {})}


def classify_source_review_control(value, blocks, *, source_pointer="", statement=False):
    return _scan(value, blocks, source_pointer, statement=statement)


def _inspect_source_review_effect_capture(value, blocks, *, source_pointer="", source_start=0,
                                          capture_control_frontier=False):
    return _scan(value, blocks, source_pointer, start=source_start, capture=True, frontier=capture_control_frontier)


def classify_source_review_render_effect(value, blocks, *, source_pointer="", frontier=False):
    statements = value.get("doFuncs") if isinstance(value, Mapping) and set(value) == {"doFuncs"} else None
    if not (isinstance(statements, list) and len(statements) == 1 and isinstance(statements[0], Mapping)):
        return None
    statement = statements[0]
    is_call = "buildingBlock" in statement and set(statement) <= {"buildingBlock", "params"}
    if not (is_call or frontier and set(statement) == {"set"}):
        return None
    pointer = _child(_child(source_pointer, "doFuncs"), 0)
    scan = _scan(statement, blocks, pointer, capture=True, frontier=frontier, statement=True)
    if scan is None or not scan["body_occurrences"] or (frontier and not (scan["recursive_edges"] or scan["control_exits"])):
        return None
    return {**scan, "source_pointer": source_pointer, "source_sha256": _sha(value),
            **({"statement_pointer": pointer, "statement": deepcopy(statement),
                "statement_canonical_sha256": _sha(statement)} if frontier else
               {"invocation_pointer": pointer, "invocation": deepcopy(statement)})}


def classify_source_review_effect_continuation(value, blocks, *, source_pointer=""):
    if isinstance(value, Mapping) and (set(value) == {"doFuncs"} or "condition" in value):
        scan = _inspect_source_review_effect_capture(value, blocks, source_pointer=source_pointer)
        if scan is not None and not scan["body_occurrences"]:
            return {**scan, "transparent": True}


def classify_source_review_guard(value, blocks, *, source_pointer, source_index, base_execution_path):
    if (not isinstance(value, Mapping) or set(value) - {"condition", "then", "otherwise"}
            or value.get("otherwise", []) != [] or not is_read_only_condition(value.get("condition"), blocks, mode="probe")):
        return None
    arm = value.get("then")
    if not isinstance(arm, list) or len(arm) != 1 or not isinstance(arm[0], Mapping):
        return None
    exit_node = arm[0]
    if not (set(exit_node) == {"divert"} and isinstance(exit_node["divert"], str) and exit_node["divert"]
            or set(exit_node) == {"return"} and is_read_only_expr(exit_node["return"], blocks, mode="probe")):
        return None
    predicate = _scan({"condition": value["condition"], "then": []}, blocks, source_pointer)
    return {"source_pointer": source_pointer, "source_index": source_index, "source_sha256": _sha(value),
            "definition_closure": predicate["definition_closure"], "base_execution_path": base_execution_path,
            "execution_path": f"{base_execution_path}/otherwise/{source_index}"}


def project_source_review_window(values: Sequence[object], blocks, *, source_pointer, start=0,
                                 allow_effect_continuations=False):
    render, controls = [], []
    for index, value in enumerate(values, start):
        pointer = _child(source_pointer, index)
        if isinstance(value, Mapping):
            proof = classify_source_review_control(value, blocks, source_pointer=pointer)
            if not proof["transparent"] and allow_effect_continuations:
                proof = classify_source_review_effect_continuation(value, blocks, source_pointer=pointer) or proof
            if proof["transparent"]:
                controls.append({**proof, "source_index": index})
                continue
        render.append(value)
    return render, controls
