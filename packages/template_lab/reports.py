"""Deterministic diagnostics for exact ParaTranz identities."""

from __future__ import annotations

from typing import Any, Iterable, Mapping

from packages.packager.core import TranslationRow
from packages.packager.template_compiler import (
    InputStats as InputStats,
    build_coverage_report as build_coverage_report,
    build_input_stats as build_input_stats,
    build_migration_report as build_migration_report,
    build_template_report as build_template_report,
    build_translation_diff as build_translation_diff,
    write_report_pair as write_report_pair,
)


def _exact_row_record(row: TranslationRow) -> dict[str, Any]:
    return {
        "relative_path": row.relative_path,
        "key": row.key,
        "original": row.original,
        "translation": row.translation,
        "stage": row.stage,
        "context": row.context,
    }


def _exact_rows_by_identity(
    rows: Iterable[TranslationRow], label: str
) -> dict[tuple[str, str, str], TranslationRow]:
    indexed: dict[tuple[str, str, str], TranslationRow] = {}
    for row in rows:
        identity = row.exact_identity
        if identity in indexed:
            raise ValueError(
                f"duplicate exact {label} identity: "
                f"{row.relative_path}::{row.key}::{row.original}"
            )
        indexed[identity] = row
    return indexed


def _removed_legacy_literal_diff_records(
    export_result: Any,
    before: Mapping[tuple[str, str, str], TranslationRow],
    after: Mapping[tuple[str, str, str], TranslationRow],
    exact_removed: Mapping[tuple[str, str, str], dict[str, Any]],
) -> list[dict[str, Any]]:
    records: list[dict[str, Any]] = []
    seen: set[tuple[str, str, str]] = set()
    for item in getattr(export_result, "removed_legacy_literals", ()):
        identity = (item.relative_path, item.key, item.original)
        if identity in seen:
            raise ValueError(
                "duplicate removed legacy literal proof: "
                f"{item.relative_path}::{item.key}::{item.original}"
            )
        seen.add(identity)
        removed = exact_removed.get(identity)
        if removed is None or identity not in before or identity in after:
            raise ValueError(
                "removed legacy literal is not exactly removed: "
                f"{item.relative_path}::{item.key}::{item.original}"
            )
        if (
            removed != _exact_row_record(before[identity])
            or removed["translation"] != item.translation
            or removed["stage"] != item.stage
        ):
            raise ValueError(
                "removed legacy literal does not match input row: "
                f"{item.relative_path}::{item.key}::{item.original}"
            )
        template_identity = (
            item.template_relative_path,
            item.template_key,
            item.template_original,
        )
        template = after.get(template_identity)
        if template is None:
            raise ValueError(
                "removed legacy literal has no absorbing output template: "
                f"{item.template_relative_path}::{item.template_key}::{item.template_original}"
            )
        template_record = _exact_row_record(template)
        if (
            template_record["translation"] != item.template_translation
            or template_record["stage"] != item.template_stage
        ):
            raise ValueError(
                "removed legacy literal absorbing template differs from output: "
                f"{item.template_relative_path}::{item.template_key}::{item.template_original}"
            )
        records.append(
            {
                "exact_removed": removed,
                "absorbing_template": template_record,
                "evidence": item.evidence,
            }
        )
    return sorted(
        records,
        key=lambda record: (
            record["exact_removed"]["relative_path"],
            record["exact_removed"]["key"],
            record["exact_removed"]["original"],
        ),
    )


def build_template_export_diff(export_result: Any) -> dict[str, Any]:
    """Report a template export with both key and exact-row identities."""

    before_rows = tuple(export_result.input_snapshot.rows)
    after_rows = tuple(export_result.output_snapshot.rows)
    before = _exact_rows_by_identity(before_rows, "input")
    after = _exact_rows_by_identity(after_rows, "output")
    exact_added = {
        identity: _exact_row_record(after[identity])
        for identity in sorted(set(after) - set(before))
    }
    exact_removed = {
        identity: _exact_row_record(before[identity])
        for identity in sorted(set(before) - set(after))
    }
    context_modified = [
        {
            "relative_path": identity[0],
            "key": identity[1],
            "original": identity[2],
            "before_context": before[identity].context,
            "after_context": after[identity].context,
        }
        for identity in sorted(set(before) & set(after))
        if before[identity].context != after[identity].context
    ]
    return {
        "schema": "sorcery-localization-template-export-diff/v1",
        "input_canonical_sha256": _snapshot_sha256(export_result, "input"),
        "output_canonical_sha256": _snapshot_sha256(export_result, "output"),
        "before_rows": len(before_rows),
        "after_rows": len(after_rows),
        "key_based_diff": build_translation_diff(before_rows, after_rows),
        "exact_added": list(exact_added.values()),
        "exact_removed": list(exact_removed.values()),
        "context_modified": context_modified,
        "removed_legacy_literals": _removed_legacy_literal_diff_records(
            export_result, before, after, exact_removed
        ),
    }


_ORDERING_RECORD_FIELDS = (
    "template_kind",
    "layout_id",
    "relative_path",
    "key",
    "original",
    "translation",
    "stage",
    "row_number",
    "token_order",
    "order_source",
    "direct_members",
)
_ORDERING_MEMBER_FIELDS = (
    "slot_number",
    "kind",
    "relative_path",
    "key",
    "original",
    "row_number",
)
_ORDERING_VIOLATION_ORDER = {
    "physical-output-order-not-verified": 0,
    "template-row-not-before-direct-member": 1,
    "direct-members-not-strictly-increasing": 2,
    "invalid-template-token-sequence": 3,
    "token-order-duplicate": 4,
    "token-order-not-positive-integer": 5,
    "direct-member-slot-not-in-token-order": 6,
    "retained-residual-not-after-active-dfs": 7,
}


def _ordering_value(value: Any, field: str) -> Any:
    if isinstance(value, Mapping):
        return value[field]
    return getattr(value, field)


def _ordering_member(member: Any) -> dict[str, Any]:
    return {field: _ordering_value(member, field) for field in _ORDERING_MEMBER_FIELDS}


def _ordering_record(audit: Any) -> dict[str, Any]:
    record = {
        field: _ordering_value(audit, field)
        for field in _ORDERING_RECORD_FIELDS
        if field != "direct_members"
    }
    record["token_order"] = list(record["token_order"])
    record["direct_members"] = [
        _ordering_member(member) for member in _ordering_value(audit, "direct_members")
    ]
    return record


def _ordering_record_sort_key(record: Mapping[str, Any]) -> tuple[Any, ...]:
    return (
        record["relative_path"],
        record["row_number"],
        record["key"],
        record["original"],
    )


def _ordering_violation(
    code: str, record: Mapping[str, Any], member: Mapping[str, Any] | None = None
) -> dict[str, Any]:
    violation: dict[str, Any] = {
        "code": code,
        "layout_id": record["layout_id"],
        "relative_path": record["relative_path"],
        "key": record["key"],
        "original": record["original"],
        "row_number": record["row_number"],
    }
    if member is not None:
        violation["member"] = dict(member)
    return violation


def _ordering_violation_sort_key(violation: Mapping[str, Any]) -> tuple[Any, ...]:
    member = violation.get("member", {})
    return (
        0 if violation["code"] == "physical-output-order-not-verified" else 1,
        violation.get("relative_path", ""),
        violation.get("row_number", -1),
        violation.get("key", ""),
        violation.get("original", ""),
        _ORDERING_VIOLATION_ORDER[violation["code"]],
        member.get("row_number", -1),
        member.get("slot_number", -1),
        member.get("key", ""),
    )


def _snapshot_sha256(export_result: Any, name: str) -> str:
    snapshot = getattr(export_result, f"{name}_snapshot")
    return snapshot.canonical_sha256


def _ordering_residual_record(residual: Any) -> dict[str, Any]:
    if isinstance(residual, Mapping):
        return dict(residual)
    return {
        field: getattr(residual, field)
        for field in (
            "layout_id",
            "relative_path",
            "key",
            "original",
            "source_pointer",
            "row_number",
        )
    }


def _ordering_residual_sort_key(record: Mapping[str, Any]) -> tuple[Any, ...]:
    return (
        record["relative_path"],
        record["row_number"],
        record["key"],
        record["original"],
    )


def _review_branch_ordering_record(
    export_result: Any, record: dict[str, Any],
) -> tuple[dict[str, Any], bool | None]:
    """Project complete review-branch tokens onto the remaining real members.

    Absorbed leaves still have source tokens but no independent row. A
    carrier-only token set is therefore not the template's token contract.
    Reprove the current owners and validate the full token vector; never
    turn a wrong physical carrier order or invalid translation into a pass.
    """
    if record["template_kind"] != "branch":
        return record, None
    identity = (record["relative_path"], record["key"], record["original"])
    review = {row.exact_identity for row in getattr(export_result, "review_only_rows", ())}
    if identity not in review:
        return record, None
    from .template_export import _branch_flush_absorbed_leaf_owners, _row_slot_order_with_source
    from packages.packager.branch_bindings import (
        _BRANCH_FLUSH_FILES,
        branch_flush_leaf_bindings,
        branch_flush_layout_id,
        branch_flush_template_key,
        branch_flush_template_original,
    )
    from packages.packager.branch_flush import BranchFlushAudit

    inputs = getattr(export_result, "render_inventory_inputs", None)
    audit = getattr(inputs, "branch_audit", None)
    windows = [window for window in getattr(audit, "accepted", ()) if identity == (
        _BRANCH_FLUSH_FILES.get(window.document), branch_flush_template_key(window),
        branch_flush_template_original(window))]
    if len(windows) != 1:
        return record, False
    window = windows[0]
    publication = next((item for item in getattr(export_result, "layout_publications", ())
        if item.layout_id == branch_flush_layout_id(window)), None)
    if (publication is None or publication.data_status != "draft"
            or publication.data_reason != "branch-leaf-absorbed-review-only" or publication.emitted):
        return record, False
    rows = tuple(getattr(export_result.output_snapshot, "rows", ()))
    by_identity = {row.exact_identity: row for row in rows}
    row = by_identity.get(identity)
    if row is None or (row.translation, row.stage) != (record["translation"], record["stage"]):
        return record, False
    bindings = {binding.slot: binding for binding in branch_flush_leaf_bindings(window)
        if binding.kind == "slot"}
    token_numbers = {binding.token: binding.slot for binding in bindings.values()}
    full_order, order_source = _row_slot_order_with_source(row, token_numbers)
    if row.translation and order_source != "translation":
        return record, False
    leaf_rows = {}
    members = record["direct_members"]
    member_slots = [member["slot_number"] for member in members]
    if (len(member_slots) != len(set(member_slots))
            or member_slots != [slot for slot in full_order if slot in member_slots]):
        return record, False
    for member in members:
        binding = bindings.get(member["slot_number"])
        member_identity = (member["relative_path"], member["key"], member["original"])
        leaf = by_identity.get(member_identity)
        if binding is None or leaf is None or leaf.original != binding.text:
            return record, False
        leaf_rows[(window.document, binding.path)] = leaf
    missing = {(window.document, binding.path) for binding in bindings.values()
        if (window.document, binding.path) not in leaf_rows}
    owners = _branch_flush_absorbed_leaf_owners(
        BranchFlushAudit((window,), ()), leaf_rows, rows,
        getattr(inputs, "source_documents", {}),
    )
    if not missing or set(owners) != missing:
        return record, False
    # Normalize diagnostics only. The source audit, output rows, stages, and
    # draft publication object remain untouched.
    projected = dict(record)
    projected["token_order"] = list(full_order)
    projected["order_source"] = order_source
    return projected, True


def build_ordering_report(export_result: Any) -> dict[str, Any]:
    """Audit exported template/member ordering without changing export semantics."""

    records = []
    invalid_review_branches = set()
    for audit in export_result.ordering_audits:
        record, branch_valid = _review_branch_ordering_record(export_result, _ordering_record(audit))
        records.append(record)
        if branch_valid is False:
            invalid_review_branches.add((record["relative_path"], record["key"], record["original"]))
    records.sort(key=_ordering_record_sort_key)
    residuals = sorted(
        (
            _ordering_residual_record(residual)
            for residual in getattr(export_result, "ordering_residuals", ())
        ),
        key=_ordering_residual_sort_key,
    )
    physical_order_verified = bool(
        getattr(export_result, "ordering_physical_verified", True)
    )
    violations: list[dict[str, Any]] = []
    if not physical_order_verified:
        violations.append(
            {
                "code": "physical-output-order-not-verified",
                "physical_order_verified": False,
            }
        )
    active_last_row_by_path: dict[str, int] = {}
    for record in records:
        active_last_row_by_path[record["relative_path"]] = max(
            active_last_row_by_path.get(record["relative_path"], -1),
            record["row_number"],
        )
        members = record["direct_members"]
        for member in members:
            active_last_row_by_path[member["relative_path"]] = max(
                active_last_row_by_path.get(member["relative_path"], -1),
                member["row_number"],
            )
        late_member = next(
            (member for member in members if record["row_number"] >= member["row_number"]),
            None,
        )
        if late_member is not None:
            violations.append(
                _ordering_violation("template-row-not-before-direct-member", record, late_member)
            )
        for previous, member in zip(members, members[1:]):
            if previous["row_number"] >= member["row_number"]:
                violations.append(
                    _ordering_violation("direct-members-not-strictly-increasing", record, member)
                )
        token_order = record["token_order"]
        if ((record["order_source"] == "source" and record["translation"] != "")
                or (record["relative_path"], record["key"], record["original"]) in invalid_review_branches):
            violations.append(
                _ordering_violation("invalid-template-token-sequence", record)
            )
        seen_tokens: set[int] = set()
        duplicate_reported = False
        invalid_reported = False
        for token in token_order:
            if not isinstance(token, int) or isinstance(token, bool) or token <= 0:
                if not invalid_reported:
                    violations.append(_ordering_violation("token-order-not-positive-integer", record))
                    invalid_reported = True
                continue
            if token in seen_tokens and not duplicate_reported:
                violations.append(_ordering_violation("token-order-duplicate", record))
                duplicate_reported = True
            seen_tokens.add(token)
        for member in members:
            if member["slot_number"] not in seen_tokens:
                violations.append(
                    _ordering_violation("direct-member-slot-not-in-token-order", record, member)
                )
    for residual in residuals:
        active_last_row = active_last_row_by_path.get(residual["relative_path"])
        if active_last_row is not None and residual["row_number"] <= active_last_row:
            violations.append(
                {
                    "code": "retained-residual-not-after-active-dfs",
                    "relative_path": residual["relative_path"],
                    "key": residual["key"],
                    "original": residual["original"],
                    "row_number": residual["row_number"],
                    "active_last_row_number": active_last_row,
                    "residual": residual,
                }
            )
    violations.sort(key=_ordering_violation_sort_key)
    return {
        "schema": "sorcery-localization-ordering-report/v1",
        "input_canonical_sha256": _snapshot_sha256(export_result, "input"),
        "output_canonical_sha256": _snapshot_sha256(export_result, "output"),
        "physical_files": export_result.physical_files,
        "physical_order_verified": physical_order_verified,
        "template_rows": len(records),
        "retained_residual_rows": len(residuals),
        "retained_residual_records": residuals,
        "translation_order_templates": sum(
            record["order_source"] == "translation" for record in records
        ),
        "source_order_templates": sum(record["order_source"] == "source" for record in records),
        "valid": not violations,
        "violations": violations,
        "records": records,
    }
