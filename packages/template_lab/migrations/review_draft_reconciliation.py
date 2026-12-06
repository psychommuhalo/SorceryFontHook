"""Reconcile review roots using exact occurrences and current AST token proof."""

from __future__ import annotations

import re
from collections import defaultdict
from dataclasses import replace
from typing import Any, Mapping, Sequence

from packages.packager.core import ImportValidationError, TranslationRow, resolve_pointer
from ..body_boundary_templates import source_member_pointers
from ..fixed_literal_ownership import _TEMPLATE_TOKEN, _template_tokens, prove_template_token_binding


_SOURCE_LABELS = ("Source owner", "Source pointer", "Source window", "Source execution path")
_SOURCE_LINE = re.compile(
    r"^\s*(Source owner|Source pointer|Source window|Source execution path)\s*[:：]\s*(.*?)\s*$",
    re.IGNORECASE,
)
_WINDOW = re.compile(r"\[\s*([0-9]+)\s*,\s*([0-9]+)\s*\]")
_STORY_ROUTE_OWNERS = {"Sorcery1": "s1", "Sorcery2": "s2"}


def _source_metadata_names(context: str | None) -> frozenset[str]:
    """Return source metadata labels present in a review-root context.

    A completely pre-metadata row can be retired when a current source-AST
    root proves the same collision.  A context containing any Source label is
    still treated as an attempted metadata record and must pass the complete
    ``_source_occurrence`` validation below.
    """

    names: set[str] = set()
    if not isinstance(context, str):
        return frozenset()
    for line in context.splitlines():
        match = re.match(
            r"^\s*(Source owner|Source pointer|Source window|Source execution path)\b",
            line,
            re.IGNORECASE,
        )
        if match is not None:
            names.add(match.group(1).lower())
    return frozenset(names)


def _source_occurrence(row: TranslationRow) -> tuple[str, str, tuple[int, int], str]:
    values: dict[str, str] = {}
    label = f"{row.relative_path}::{row.key}"
    for line in (row.context or "").splitlines():
        match = _SOURCE_LINE.fullmatch(line)
        if match is None:
            continue
        name, value = match.group(1).lower(), match.group(2).strip()
        if name in values:
            raise ImportValidationError(f"duplicate review root source metadata: {label}: {name}")
        values[name] = value
    if any(not values.get(name.lower()) for name in _SOURCE_LABELS):
        raise ImportValidationError(f"incomplete review root source occurrence: {label}")
    pointer = values["source pointer"]
    window = _WINDOW.fullmatch(values["source window"])
    if not pointer.startswith("/") or re.search(r"~(?![01])", pointer) or window is None:
        raise ImportValidationError(f"invalid review root source occurrence: {label}")
    start, end = int(window.group(1)), int(window.group(2))
    if end <= start:
        raise ImportValidationError(f"invalid review root source window: {label}")
    owner = values["source owner"]
    expected_owner = _STORY_ROUTE_OWNERS.get(row.relative_path.partition("/")[0])
    if expected_owner is None or owner != expected_owner:
        raise ImportValidationError(f"review root source owner does not match physical route: {label}")
    return owner, pointer, (start, end), values["source execution path"]


def _identity_record(row: TranslationRow) -> dict[str, str]:
    return {"translation_file": row.relative_path, "key": row.key, "original": row.original}


def _row_record(row: TranslationRow) -> dict[str, object]:
    return {**_identity_record(row), "translation": row.translation,
            "stage": row.stage, "context": row.context}


def _is_current_source_seed(row: TranslationRow) -> bool:
    """Recognize the materializer's untranslated source skeleton.

    Source-only review rows may carry ``translation == original`` as a draft
    seed.  It is structural source data, not translator payload, so it must
    not compete with an exact-token-rewritten legacy translation.  Keep this
    admission deliberately narrow: only a stage-zero row whose complete
    translation is byte-for-byte equal to its own current original qualifies.
    """

    return (
        type(row.stage) is int
        and row.stage == 0
        and row.translation == row.original
        and _source_metadata_names(row.context)
        == frozenset(name.lower() for name in _SOURCE_LABELS)
    )


def _proof_member_record(value: object, label: str) -> tuple[str, str, str, str]:
    if isinstance(value, Mapping):
        route = value.get("translation_file", value.get("relative_path"))
        key = value.get("key")
        original = value.get("original")
        pointer = value.get("source_pointer", value.get("pointer"))
    else:
        raise ImportValidationError(f"review root proof member is malformed: {label}")
    if not all(isinstance(item, str) and item for item in (route, key, original)):
        raise ImportValidationError(f"review root proof member identity is incomplete: {label}")
    if not isinstance(pointer, str) or not pointer.startswith("/"):
        raise ImportValidationError(f"review root proof member pointer is missing: {label}")
    return route, key, original, pointer


def _validate_current_root_proof(
    group: Sequence[TranslationRow],
    proof: object,
    *,
    source_documents: Mapping[str, object],
    available_rows: Sequence[TranslationRow],
) -> tuple[TranslationRow, tuple[tuple[str, str, str], ...], tuple[str, ...]]:
    """Validate an explicit current-root compatibility proof.

    The proof is an adapter input, never an authority for source facts.  The
    current row's own four metadata fields and the current AST establish the
    occurrence; the proof only names the exact legacy member rows that must
    close over that occurrence.
    """

    if not isinstance(proof, Mapping):
        raise ImportValidationError("review root compatibility proof is malformed")
    root_spec = proof.get("root")
    if isinstance(root_spec, TranslationRow):
        root_identity = root_spec.exact_identity
    elif isinstance(root_spec, Mapping):
        root_identity = (
            root_spec.get("translation_file", root_spec.get("relative_path")),
            root_spec.get("key"), root_spec.get("original"),
        )
    else:
        raise ImportValidationError("review root compatibility proof root is missing")
    if not all(isinstance(item, str) and item for item in root_identity):
        raise ImportValidationError("review root compatibility proof root identity is incomplete")
    roots = [row for row in group if row.exact_identity == root_identity]
    if len(roots) != 1:
        raise ImportValidationError("review root compatibility proof requires one current root")
    current = roots[0]
    occurrence = _source_occurrence(current)
    owner, pointer, window, _execution = occurrence
    document = source_documents.get(owner)
    if document is None:
        raise ImportValidationError("review root compatibility proof source document is missing")
    source = resolve_pointer(document, pointer)
    if not isinstance(source, list) or window[1] > len(source):
        raise ImportValidationError("review root compatibility proof source window is unavailable")
    source_window = source[window[0]:window[1]]
    from ..fixed_literal_ownership import _current_ast_token_projection

    expected_tokens = _current_ast_token_projection(source_window, source_document=document)
    valid, _detail = prove_template_token_binding(
        current, source_window=source_window, source_document=document,
        expected_tokens=expected_tokens,
    )
    if not valid:
        raise ImportValidationError("review root compatibility proof current AST binding is invalid")

    members = proof.get("members")
    if not isinstance(members, (list, tuple)):
        raise ImportValidationError("review root compatibility proof member closure is missing")
    parsed = tuple(_proof_member_record(item, f"{current.relative_path}::{current.key}") for item in members)
    identities = tuple((route, key, original) for route, key, original, _pointer in parsed)
    pointers = tuple(pointer_value for _route, _key, _original, pointer_value in parsed)
    if len(set(identities)) != len(identities) or len(set(pointers)) != len(pointers):
        raise ImportValidationError("review root compatibility proof member closure has duplicates")
    if any(route != current.relative_path for route, _key, _original, _pointer in parsed):
        raise ImportValidationError("review root compatibility proof member route mismatch")
    expected_members = source_member_pointers(document, pointer, window)
    if set(pointers) != set(expected_members):
        raise ImportValidationError("review root compatibility proof member closure is incomplete")
    rows_by_identity = {row.exact_identity: row for row in available_rows}
    for route, key, original, member_pointer in parsed:
        if resolve_pointer(document, member_pointer) != original:
            raise ImportValidationError("review root compatibility proof member original mismatch")
        if (route, key, original) not in rows_by_identity:
            raise ImportValidationError("review root compatibility proof member row is missing")
        same_key = [row for row in available_rows if row.relative_path == route and row.key == key]
        if len(same_key) != 1 or same_key[0].original != original:
            raise ImportValidationError("review root compatibility proof member key is ambiguous")
    # A second current row that independently proves the same occurrence is an
    # ownership conflict, even if the caller selected one in ``root``.
    current_roots = []
    for row in group:
        if row.exact_identity == current.exact_identity:
            current_roots.append(row)
            continue
        if _source_metadata_names(row.context) != frozenset(name.lower() for name in _SOURCE_LABELS):
            continue
        try:
            if _source_occurrence(row) != occurrence:
                continue
            valid, _ = prove_template_token_binding(
                row, source_window=source_window, source_document=document,
                expected_tokens=expected_tokens,
            )
        except ImportValidationError:
            continue
        if valid:
            current_roots.append(row)
    if len(current_roots) != 1:
        raise ImportValidationError("review root compatibility proof has multiple current owners")
    return current, identities, pointers


def _canonical_reconciliation(
    group: Sequence[TranslationRow], occurrence: tuple[str, str, tuple[int, int], str],
    source_documents: Mapping[str, object],
) -> tuple[TranslationRow, list[dict[str, object]]]:
    from packages.packager.structured_templates import body_visible_slot_name, condition_token_name
    from ..conditional_body_coverage import _visible_expression
    from packages.packager.structured_templates import _representative

    owner, pointer, (start, end), execution = occurrence
    label = f"{group[0].relative_path}::{group[0].key}"
    document = source_documents.get(owner)
    if document is None:
        raise ImportValidationError(f"review root source document missing: {label}")
    source = resolve_pointer(document, pointer)
    if not isinstance(source, list) or end > len(source):
        raise ImportValidationError(f"review root source window unavailable: {label}")
    window = source[start:end]
    # Prefer the exact token vector emitted by the current producer.  Condition
    # names may be sibling-disambiguated (for example ITellYouImAmbassador and
    # ITellYouImMerchant), so a per-node historical proof alone is insufficient.
    from ..fixed_literal_ownership import _current_ast_token_projection
    current_projection = _current_ast_token_projection(window, source_document=document)
    proved_current = [row for row in group if current_projection is not None and
                      _template_tokens(row.original) == current_projection and
                      prove_template_token_binding(
                          row, source_window=window, source_document=document,
                          expected_tokens=current_projection,
                      )[0]]
    proved = proved_current or [row for row in group if prove_template_token_binding(
        row, source_window=window, source_document=document)[0]]
    if len(proved) != 1:
        raise ImportValidationError(f"review root requires unique current AST root: {label}")
    canonical = proved[0]
    current_tokens = _template_tokens(canonical.original)
    assert current_tokens is not None
    if canonical.translation and not prove_template_token_binding(
        canonical, source_window=window, source_document=document,
        expected_tokens=current_projection,
        translation=canonical.translation,
    )[0]:
        raise ImportValidationError(f"canonical review root translation token mismatch: {label}")
    mappings: dict[tuple[str, str, str], list[dict[str, object]]] = {}
    rewritten: dict[tuple[str, str, str], str] = {}
    stale_evidence: list[dict[str, object]] = []
    for old in group:
        if old is canonical:
            continue
        old_tokens = _template_tokens(old.original)
        if old_tokens is None or len(old_tokens) != len(current_tokens) or len(set(old_tokens)) != len(old_tokens):
            # A blank stage-zero root with the same source occurrence may be a
            # stale pre-​​AST projection (for example a BB plus condition was
            # previously exported with only the BB token).  It carries no
            # translator payload, so remove that exact stale identity while
            # retaining any non-empty/positive-stage variant fail-closed.
            if old.translation == "" and type(old.stage) is int and old.stage == 0:
                stale_evidence.append({
                    "retained": _identity_record(canonical),
                    "removed": _identity_record(old),
                    "source_occurrence": {
                        "source_owner": owner, "source_pointer": pointer,
                        "source_window": [start, end],
                        "source_execution_path": execution,
                    },
                    "reason": "stale-unbound-stage0-root",
                })
                continue
            raise ImportValidationError(f"legacy review root token bijection missing: {label}")
        if _TEMPLATE_TOKEN.sub("⟦slot⟧", old.original) != _TEMPLATE_TOKEN.sub("⟦slot⟧", canonical.original):
            raise ImportValidationError(f"legacy review root fixed skeleton mismatch: {label}")
        mapping: list[dict[str, object]] = []
        dynamic = [(index + start, node) for index, node in enumerate(window) if not isinstance(node, str)]
        for number, (old_token, new_token, (index, node)) in enumerate(zip(old_tokens, current_tokens, dynamic), 1):
            match = _TEMPLATE_TOKEN.fullmatch(old_token)
            assert match is not None
            representative = _representative(node)
            if isinstance(node, Mapping) and "condition" in node:
                historical_name = condition_token_name(
                    _visible_expression(node.get("then", "")),
                    _visible_expression(node.get("otherwise", "")),
                )
            else:
                historical_name = body_visible_slot_name(representative)
            words = re.findall(r"[A-Za-z0-9]+", representative)
            short_name = words[0][:1].upper() + words[0][1:] if words else None
            current_name = _TEMPLATE_TOKEN.fullmatch(new_token).group(1)
            # ``Value`` was the pre-r7 generic condition carrier.  It is
            # accepted here only as a historical spelling for this proven
            # source node; the shared proof API still rejects it as current.
            allowed_legacy_names = (historical_name, short_name, current_name)
            if isinstance(node, Mapping) and "condition" in node:
                allowed_legacy_names += ("Value",)
            if int(match.group(2)) != number or match.group(1) not in allowed_legacy_names:
                raise ImportValidationError(f"legacy review root token has no AST naming provenance: {label}")
            rule = ("unchanged-current-token" if old_token == new_token else
                    ("condition_token_name(_visible_expression(node))" if isinstance(node, Mapping) and "condition" in node
                     else "body_visible_slot_name(_representative(node))") if match.group(1) == historical_name else
                    "first-visible-word(_representative(node))" if match.group(1) == short_name else
                    "legacy-condition-Value")
            mapping.append({"old_token": old_token, "new_token": new_token,
                            "slot_number": number, "source_node_index": index,
                            "legacy_name_rule": rule, "legacy_representative": representative})
        if old.translation:
            if not prove_template_token_binding(old, expected_tokens=old_tokens, translation=old.translation)[0]:
                raise ImportValidationError(f"legacy review root translation token mismatch: {label}")
            token_map = dict(zip(old_tokens, current_tokens))
            rewritten[old.exact_identity] = _TEMPLATE_TOKEN.sub(lambda match: token_map[match.group(0)], old.translation)
        elif type(old.stage) is not int or old.stage != 0:
            raise ImportValidationError(f"review root draft must have stage 0: {label}")
        mappings[old.exact_identity] = mapping
    canonical_translation = "" if _is_current_source_seed(canonical) else canonical.translation
    translations = set(rewritten.values()) | ({canonical_translation} if canonical_translation else set())
    if len(translations) > 1:
        raise ImportValidationError(f"review root translations differ after exact token replacement: {label}")
    retained = canonical
    if rewritten:
        if not canonical_translation and (type(canonical.stage) is not int or canonical.stage != 0):
            raise ImportValidationError(f"canonical review root empty value is not a stage-zero draft: {label}")
        donors = [row for row in group if row.exact_identity in rewritten]
        if len({row.stage for row in donors}) > 1:
            raise ImportValidationError(f"review root translated stage is ambiguous: {label}")
        retained = replace(canonical, translation=canonical_translation or next(iter(translations)),
                           stage=donors[0].stage)
    if retained.translation and not prove_template_token_binding(
        retained, source_window=window, source_document=document, translation=retained.translation,
    )[0]:
        raise ImportValidationError(f"reconciled review root has no current AST proof: {label}")
    evidence = stale_evidence + [{
        "retained": _identity_record(retained), "removed": _identity_record(old),
        "removed_row": _row_record(old), "retained_row": _row_record(retained),
        "canonical_row_before": _row_record(canonical),
        "old_translation_rewritten": rewritten.get(old.exact_identity, ""),
        "token_mapping": mappings[old.exact_identity],
        "canonical_proof": {"valid": True, "reason": "root-exact-slot-identity",
                            "source_ast_window": window, "tokens": list(current_tokens)},
        "source_occurrence": {"source_owner": owner, "source_pointer": pointer,
                              "source_window": [start, end], "source_execution_path": execution},
        "reason": "canonical-source-token-replacement",
    } for old in group if old is not canonical and old.exact_identity in mappings]
    return retained, evidence


def reconcile_review_root_drafts(
    rows: Sequence[TranslationRow],
    *, source_documents: Mapping[str, object] | None = None,
    current_root_proofs: Mapping[object, object] | None = None,
) -> tuple[tuple[TranslationRow, ...], list[dict[str, object]]]:
    """Keep the unique translated body root beside blank stage-zero variants.

    A shared route/key only locates a candidate collision. Every member must
    also carry the same complete source owner, JSON pointer, window and
    execution path. Exact-identity duplicates and ambiguous collisions are
    errors. With current source documents, retain the uniquely proved AST
    root and migrate historical tokens only through an AST-derived bijection.
    This operation provides no authority to delete ordinary fixed literals.
    """
    all_rows = tuple(rows)
    groups: dict[tuple[str, str], list[TranslationRow]] = defaultdict(list)
    for row in all_rows:
        if row.key.endswith(".__body_template__") or (
            source_documents is not None
            and row.key.endswith(".__postpositive_template__")
        ):
            groups[row.identity].append(row)

    removed: set[tuple[str, str, str]] = set()
    replacements: dict[tuple[str, str, str], TranslationRow] = {}
    evidence: list[dict[str, object]] = []
    for (route, key), group in groups.items():
        if len(group) == 1:
            continue
        label = f"{route}::{key}"
        if len({row.exact_identity for row in group}) != len(group):
            raise ImportValidationError(f"duplicate review root exact identity: {label}")

        # Before Source metadata was emitted, a stale synthetic root could
        # still share the route/key with the current AST projection.  It is
        # safe to retire only an entirely unscoped, blank stage-zero row when
        # current source documents are available; any payload or positive
        # stage remains fail-closed, as does partial/malformed metadata.
        unscoped_stage0 = tuple(
            row
            for row in group
            if source_documents is not None
            and not _source_metadata_names(row.context)
            and row.translation == ""
            and type(row.stage) is int
            and row.stage == 0
        )
        unscoped_identities = {row.exact_identity for row in unscoped_stage0}
        occurrence_group = tuple(
            row for row in group if row.exact_identity not in unscoped_identities
        )
        compatibility_proof: dict[str, object] | None = None
        adapted_legacy: TranslationRow | None = None
        proof = (
            current_root_proofs.get((route, key))
            if current_root_proofs is not None
            else None
        )
        if source_documents is not None and proof is not None:
            current, member_identities, member_pointers = _validate_current_root_proof(
                group,
                proof,
                source_documents=source_documents,
                available_rows=all_rows,
            )
            unscoped_payload = tuple(
                row for row in group
                if not _source_metadata_names(row.context) and row.translation != ""
            )
            if len(unscoped_payload) != 1:
                raise ImportValidationError(
                    "review root compatibility proof requires one unscoped translated root"
                )
            adapted_legacy = unscoped_payload[0]
            adapted = replace(adapted_legacy, context=current.context)
            occurrence_group = tuple(
                adapted if row.exact_identity == adapted_legacy.exact_identity else row
                for row in group
            )
            owner, pointer, occurrence_window, execution_path = _source_occurrence(current)
            compatibility_proof = {
                "root": _identity_record(current),
                "source_occurrence": {
                    "source_owner": owner,
                    "source_pointer": pointer,
                    "source_window": list(occurrence_window),
                    "source_execution_path": execution_path,
                },
                "member_identities": [
                    {"translation_file": identity[0], "key": identity[1], "original": identity[2]}
                    for identity in member_identities
                ],
                "member_pointers": list(member_pointers),
                "member_count": len(member_identities),
            }
        if not occurrence_group:
            # Preserve the existing incomplete-metadata error rather than
            # allowing an all-unscoped collision to select a root.
            _source_occurrence(group[0])
            raise AssertionError("unreachable")
        occurrences = [_source_occurrence(row) for row in occurrence_group]
        if any(occurrence != occurrences[0] for occurrence in occurrences[1:]):
            raise ImportValidationError(f"conflicting review root source occurrences: {label}")
        if source_documents is not None:
            if compatibility_proof is not None:
                occurrences = [_source_occurrence(row) for row in occurrence_group]
                if any(occurrence != occurrences[0] for occurrence in occurrences[1:]):
                    raise ImportValidationError(f"conflicting review root source occurrences: {label}")
            retained, records = _canonical_reconciliation(
                occurrence_group, occurrences[0], source_documents
            )
            replacements[retained.exact_identity] = retained
            removed.update(
                row.exact_identity
                for row in occurrence_group
                if row.exact_identity != retained.exact_identity
            )
            # Keep this evidence shape aligned with the existing stale raw
            # root path in ``_canonical_reconciliation``.  The current
            # occurrence is authoritative for the retirement record even
            # though the old row itself had no metadata.
            owner, pointer, window, execution_path = occurrences[0]
            records.extend({
                "retained": _identity_record(retained),
                "removed": _identity_record(stale),
                "source_occurrence": {
                    "source_owner": owner,
                    "source_pointer": pointer,
                    "source_window": list(window),
                    "source_execution_path": execution_path,
                },
                "reason": "stale-unbound-stage0-root",
            } for stale in unscoped_stage0)
            removed.update(row.exact_identity for row in unscoped_stage0)
            evidence.extend(records)
            if compatibility_proof is not None and adapted_legacy is not None:
                evidence.insert(0, {
                    "retained": _identity_record(retained),
                    "removed": _identity_record(adapted_legacy),
                    "compatibility_proof": compatibility_proof,
                    "reason": "legacy-unbound-root-exact-proof",
                })
            continue
        translated = [row for row in group if row.translation != ""]
        if len(translated) != 1:
            raise ImportValidationError(f"review root collision requires one nonempty root: {label}")
        retained = translated[0]
        drafts = [row for row in group if row is not retained]
        if any(type(row.stage) is not int or row.stage != 0 for row in drafts):
            raise ImportValidationError(f"review root draft must have stage 0: {label}")
        owner, pointer, window, execution_path = occurrences[0]
        for draft in drafts:
            removed.add(draft.exact_identity)
            evidence.append({
                "retained": _identity_record(retained),
                "removed": _identity_record(draft),
                "source_occurrence": {
                    "source_owner": owner,
                    "source_pointer": pointer,
                    "source_window": list(window),
                    "source_execution_path": execution_path,
                },
                "reason": "same-source-occurrence-empty-stage0-draft",
            })
    return tuple(replacements.get(row.exact_identity, row) for row in rows if row.exact_identity not in removed), evidence
