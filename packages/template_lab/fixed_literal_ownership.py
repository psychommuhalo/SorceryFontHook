"""Source-owned fixed-literal claims shared by export and migration.

This module is deliberately small and has no dependency on an exporter.  A
template is allowed to absorb a legacy row only when the source traversal has
already identified that row as a direct, non-branch segment of that template.
The claim carries the complete occurrence identity and the source pointer;
neither translated text nor a key prefix is used to discover ownership.

The same plan is used by template export and incremental projection:

* template export uses :func:`plan_from_assignments`;
* incremental projection consumes :func:`plan_records` from the manifest.

The plan is an audit/result object, not a permission switch.  ``ambiguous``
and ``preserved`` claims are intentionally represented and never appear in
``removal_identities``.
"""

from __future__ import annotations

from packages.packager.ast_schema import RENDER_KEYS, is_condition_node, is_read_only_expr, is_render_node, slot_token_name
from packages.packager.primitives import _canonical_sha256, _pointer_tokens, child_pointer, exact_identity

from collections.abc import Mapping, Sequence
from dataclasses import dataclass, replace
from typing import Any, Iterable

import json
import re

from packages.packager.core import ImportValidationError, resolve_pointer
from packages.packager.primitives import SourceDocumentDigestCache


OWNERSHIP_SCHEMA = "sorcery-fixed-literal-ownership/v1"
# ``SCHEMA`` is the public spelling used by the small AST contract tests and
# by callers that treat this module like the other localization schemas.  Keep
# one value, rather than allowing each seam to invent a version string.
SCHEMA = OWNERSHIP_SCHEMA
ExactIdentity = tuple[str, str, str]

_TEMPLATE_TOKEN = re.compile(r"⟦([^⟦⟧:]+):(\d{2})⟧")


def _template_tokens(value: object) -> tuple[str, ...] | None:
    """Parse a complete token stream, rejecting malformed delimiters."""

    if not isinstance(value, str):
        return None
    matches = tuple(match.group(0) for match in _TEMPLATE_TOKEN.finditer(value))
    if value.count("⟦") != len(matches) or value.count("⟧") != len(matches):
        return None
    return matches


def _ast_slot_name_options(
    value: object, *, source_document: object | None = None,
) -> tuple[str, ...]:
    """Return names independently derived from this exact current AST node.

    Body rows emitted by older snapshots used the first visible word (``On``)
    while the current projection uses the readable phrase (``OnTheSlope``).
    The former remains valid only because it is derived again from this exact
    node; arbitrary names such as ``Bogus`` are never accepted.
    """

    try:
        from .conditional_body_coverage import _visible_expression
        from packages.packager.structured_templates import condition_token_name
        from packages.packager.structured_templates import _is_pure, _recognized_node, _representative
    except ImportError:
        return ()
    blocks = source_document.get("buildingBlocks", {}) if isinstance(source_document, Mapping) else {}
    if not isinstance(blocks, Mapping):
        blocks = {}
    # The body producer keeps a direct BB invocation opaque and names the
    # slot from that exact target.  Do not follow its definition or accept a
    # nested invocation as evidence that its enclosing branch is pure.
    if isinstance(value, Mapping) and "buildingBlock" in value:
        target = value.get("buildingBlock")
        params = value.get("params", {})
        if (
            not set(value).issubset({"buildingBlock", "params"})
            or not isinstance(target, str)
            or not re.search(r"[A-Za-z0-9]", target)
            or not isinstance(params, Mapping)
            or not all(is_read_only_expr(argument, blocks, mode="body") for argument in params.values())
        ):
            return ()
        return (slot_token_name(target, style="building-block"),)

    def render_adapter(node: object) -> object:
        # Joined AST predicates are mappings at every depth.  Adapt only
        # independently read-only predicates; preserve all branch payloads
        # so the existing purity check still sees diverts and other controls.
        if isinstance(node, list):
            return [render_adapter(item) for item in node]
        if not isinstance(node, Mapping):
            return node
        adapted = {key: render_adapter(item) for key, item in node.items()}
        predicate = node.get("condition")
        if isinstance(predicate, Mapping) and is_read_only_expr(predicate, blocks, mode="body"):
            adapted["condition"] = "<source predicate>"
        return adapted

    source_value = value
    value = render_adapter(value)
    if not _recognized_node(value) or not _is_pure(value):
        return ()
    representative = _representative(value)
    if not representative:
        # A position alone does not prove the token's name.  Keep the fixed
        # carrier when this node has no independently derived identity.
        return ()
    if isinstance(value, Mapping) and "condition" in value:
        canonical = condition_token_name(value.get("then", ""), value.get("otherwise", ""))
    else:
        canonical = slot_token_name(representative)
    if not canonical:
        return ()
    options = [canonical]
    # Conditional body production names the complete visible expression,
    # including nested alternatives.  Structured production historically
    # names the representative branch instead; both come from this node.
    if isinstance(source_value, Mapping) and "condition" in source_value:
        options.append(condition_token_name(
            _visible_expression(source_value.get("then", "")),
            _visible_expression(source_value.get("otherwise", "")),
        ))
    else:
        old_representative = _representative(source_value)
        if old_representative:
            old_name = slot_token_name(old_representative)
            if old_name != "Value":
                options.append(old_name)
    words = re.findall(r"[A-Za-z0-9]+", representative)
    # Keep the historical first-word spelling accepted for existing body
    # roots, while still deriving it from this exact AST node.
    if words:
        options.append(words[0][:1].upper() + words[0][1:])
    return tuple(dict.fromkeys(options))


def _current_ast_token_projection(
    source_window: Sequence[object], *, source_document: object | None = None,
) -> tuple[str, ...] | None:
    """Project the names emitted by the current body producer for a window.

    A name can depend on its sibling conditions: ``disambiguate...`` adds a
    tail when two branches share the same four-word prefix.  Proving each
    node independently therefore cannot establish the current token stream.
    Keep the projection tied to the same AST nodes and source order, while
    retaining exact per-node AST aliases for compatible historical roots.
    """
    try:
        from packages.packager.structured_templates import disambiguate_condition_token_names
        from .conditional_body_coverage import _visible_expression
    except ImportError:
        return None
    direct: list[tuple[str, str, int]] = []
    items: list[tuple[object, tuple[str, ...]]] = []
    for item in source_window:
        if isinstance(item, str):
            continue
        options = _ast_slot_name_options(item, source_document=source_document)
        if not options:
            return None
        items.append((item, options))
        if is_condition_node(item):
            direct.append((
                _visible_expression(item.get("then", "")),
                _visible_expression(item.get("otherwise", "")),
                len(items) - 1,
            ))
    condition_names = disambiguate_condition_token_names(tuple((then, otherwise) for then, otherwise, _ in direct))
    projected = [options[0] for _, options in items]
    for name, (_, _, item_index) in zip(condition_names, direct):
        projected[item_index] = name
    return tuple(f"⟦{name}:{number:02d}⟧" for number, name in enumerate(projected, 1))


def captured_source_token_witness(root: object, source_window: Sequence[object],
                                  source_document: object, *,
                                  document_digest_cache: SourceDocumentDigestCache | None = None,
                                  ) -> dict[str, object] | None:
    """Reprove one canonical body row from its original AST and slot pointers.

    A captured condition owns its nested BBs/effects in their original order.
    Naming it does not evaluate a call, infer an empty return, or authorize a
    runtime template. Unknown effects, redirected scopes and runtime markers
    cannot use this source-only fallback.
    """
    if document_digest_cache is not None and type(document_digest_cache) is not SourceDocumentDigestCache:
        return None
    from .body_boundary_templates import BodyWindowIdentity
    from .body_export_support import _deterministic_key
    from .building_block_body_coverage import (
        _definition_review_representative, _definition_review_text,
    )
    from packages.packager.source_order import _execution_path
    from .source_review_control import classify_source_review_control, project_source_review_window

    key = getattr(root, "key", "")
    context = getattr(root, "context", "")
    if not isinstance(key, str) or not key.endswith(".__body_template__") or not isinstance(context, str) or not isinstance(source_document, Mapping):
        return None
    fields: dict[str, str] = {}
    labels = {"Source owner", "Source pointer", "Source window", "Source execution path", "Template slot sources"}
    for line in context.splitlines():
        name, separator, value = line.partition(":")
        if name in labels:
            if not separator or name in fields:
                return None
            fields[name] = value.strip()
    if set(fields) != labels:
        return None
    try:
        owner, pointer = fields["Source owner"], fields["Source pointer"]
        span = tuple(json.loads(fields["Source window"]))
        identity = BodyWindowIdentity(owner, pointer, span, fields["Source execution path"])
        if key != _deterministic_key("body", identity) or _execution_path(source_document, pointer) != identity.execution_path:
            return None
        route = getattr(root, "relative_path", "")
        if not isinstance(route, str) or not route.startswith(f"Sorcery{owner[-1]}/"):
            return None
        source = resolve_pointer(source_document, pointer)
        if not isinstance(source, list) or not 0 <= span[0] < span[1] <= len(source):
            return None
        asserted = json.loads(fields["Template slot sources"])
    except (ImportValidationError, ValueError, TypeError, KeyError, IndexError):
        return None
    blocks = source_document.get("buildingBlocks", {})
    if not isinstance(blocks, Mapping):
        return None
    actual_window = source[span[0]:span[1]]
    projection, direct_controls = project_source_review_window(actual_window, blocks, source_pointer=pointer, start=span[0])
    if list(source_window) not in (actual_window, projection):
        return None
    omitted = {proof["source_index"] for proof in direct_controls}
    sha = _canonical_sha256
    document_sha256 = None

    def document_digest():
        nonlocal document_sha256
        if document_sha256 is None:
            document_sha256 = (sha(source_document) if document_digest_cache is None
                               else document_digest_cache.digest(source_document))
        return document_sha256
    calls: list[dict[str, object]] = []
    effects: list[dict[str, object]] = []
    terminal_exits: list[dict[str, object]] = []

    def inspect(value: object, absolute: str, *, terminal: bool = False) -> bool:
        if isinstance(value, str):
            return True
        if isinstance(value, list):
            return all(inspect(item, f"{absolute}/{index}", terminal=index == len(value) - 1) for index, item in enumerate(value))
        if not isinstance(value, Mapping):
            return False
        if set(value) == {"divert"}:
            address = value["divert"]
            if not terminal or not isinstance(address, str) or not address.startswith(":"):
                return False
            target = source_document
            target_pointer = ""
            for name in address[1:].split(":"):
                if not name or not isinstance(target, Mapping) or not isinstance(target.get("stitches"), Mapping) or name not in target["stitches"]:
                    return False
                target = target["stitches"][name]
                target_pointer = child_pointer(target_pointer + "/stitches", name)
            terminal_exits.append({"source_pointer": absolute, "source_ast_sha256": sha(value), "target_pointer": target_pointer, "target_sha256": sha(target), "no_exit_or_runtime_purity_claim": False})
            return True
        if "buildingBlock" in value:
            target, params = value.get("buildingBlock"), value.get("params", {})
            if not set(value).issubset({"buildingBlock", "params"}) or not isinstance(target, str) or target not in blocks or not isinstance(params, Mapping) or not all(is_read_only_expr(argument, blocks, mode="body") for argument in params.values()):
                return False
            calls.append({"source_pointer": absolute, "target": target,
                          "invocation_sha256": sha(value), "params_sha256": sha(params),
                          "definition_sha256": sha(blocks[target])})
            return True
        if "condition" in value:
            return (is_condition_node(value)
                    and is_read_only_expr(value["condition"], blocks, mode="body")
                    and all(inspect(value[branch], f"{absolute}/{branch}")
                            for branch in ("then", "otherwise") if branch in value))
        if len(value) == 1 and next(iter(value)) in RENDER_KEYS:
            kind = next(iter(value))
            return is_render_node(value) is not None and bool(value[kind]) and inspect(value[kind], f"{absolute}/{kind}")
        proof = classify_source_review_control(value, blocks, source_pointer=absolute)
        if not proof["transparent"]:
            return False
        effects.append({"source_pointer": absolute, "source_ast_sha256": sha(value), "source_proof": proof})
        return True

    slots: list[dict[str, str]] = []
    skeleton: list[str] = []
    for index, value in enumerate(actual_window, span[0]):
        if index in omitted:
            continue
        if isinstance(value, str):
            skeleton.append(value)
            continue
        absolute = f"{pointer}/{index}"
        if not inspect(value, absolute) or _definition_review_text(value, blocks, nested=False) is None:
            return None
        representative = _definition_review_representative(value)
        if not representative.strip():
            return None
        token = f"⟦{slot_token_name(representative)}:{len(slots)+1:02d}⟧"
        slots.append({"token": token, "source_pointer": absolute})
        skeleton.append(token)
    if not slots:
        return None
    if asserted != slots or getattr(root, "original", None) != "".join(skeleton):
        # The current BB body producer names condition slots from its full
        # sibling stream, while the postpositive stream includes nested BB
        # names. Recompute the other complete source-bound stream; never mix
        # individual names, erase an invocation, or infer an alias from text.
        from .body_render_inventory import _building_block_item, _building_block_summary, _nested_building_block_items
        from .building_block_body_coverage import _render_window_candidate
        direct, nested = [], []
        for index, value in enumerate(actual_window, span[0]):
            absolute = f"{pointer}/{index}"
            if _building_block_item(value):
                direct.append({"source_pointer": absolute, "target": value["buildingBlock"]})
            else:
                for invocation_pointer, invocation in _nested_building_block_items(value, absolute):
                    summary = _building_block_summary(invocation, blocks)
                    nested.append({"source_pointer": invocation_pointer, **{name: summary[name] for name in ("target", "invocation_canonical_sha256", "params_canonical_sha256", "closure_canonical_sha256")}})
        record = {"boundary_kind": "building-block-source-review-window", "identity": {**identity.canonical_record, "building_blocks": direct, "nested_building_blocks": nested}, "provenance": {"source_review_controls": direct_controls}}
        candidate = _render_window_candidate(record, {owner: source_document}, document_digest())
        if candidate is None or candidate.identity != identity or candidate.original != getattr(root, "original", None):
            return None
        slots = [{"token": slot.token, "source_pointer": slot.absolute_pointer} for slot in candidate.slots]
        if asserted != slots:
            return None
    return {"contract": "exact-source-only-captured-atom/v1", "source_identity": identity.canonical_record,
            "source_window_sha256": sha(actual_window), "source_document_sha256": document_digest(),
            "slots": slots, "opaque_invocation_bindings": calls, "nested_source_effect_bindings": effects,
            "direct_control_projection_proofs": direct_controls, "terminal_exit_bindings": terminal_exits,
            "runtime_purity_or_publication_claim": False}


def prove_template_token_binding(
    root: object,
    *,
    source_window: Sequence[object] | None = None,
    source_document: object | None = None,
    expected_tokens: Sequence[str] | None = None,
    translation: object | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> tuple[bool, str]:
    """Prove root token identity/count/slot binding before fixed-row removal.

    ``source_window`` is the authoritative AST projection.  The root original
    must contain exactly one token for each direct dynamic node, in source
    order, with the current node-derived identity and contiguous slot number.
    A translation may reorder tokens, but it must preserve exactly the same
    identities.  Any mismatch is a whole-root failure, never a partial
    removal permission.
    """

    original = getattr(root, "original", None)
    source_tokens = _template_tokens(original)
    if source_tokens is None:
        return False, "root-token-malformed"
    if source_window is not None:
        options: list[tuple[str, ...]] = []
        for item in source_window:
            if isinstance(item, str):
                continue
            names = _ast_slot_name_options(item, source_document=source_document)
            if not names:
                # A canonical source-only body row may capture a whole
                # condition with nested BBs/state in their original AST. Its
                # occurrence/pointer contract is distinct from runtime purity.
                witness = captured_source_token_witness(root, source_window, source_document,
                    document_digest_cache=document_digest_cache)
                if witness is not None:
                    captured_tokens = tuple(slot["token"] for slot in witness["slots"])
                    if tuple(source_tokens) != captured_tokens or (expected_tokens is not None and tuple(expected_tokens) != captured_tokens):
                        return False, "ast-token-identity"
                    if translation is not None:
                        translated_tokens = _template_tokens(translation)
                        if translated_tokens is None or len(translated_tokens) != len(captured_tokens) or set(translated_tokens) != set(captured_tokens):
                            return False, "translation-token-identity"
                    return True, "root-source-only-captured-slot-identity"
                return False, "ast-dynamic-slot-unrecognized"
            options.append(names)
        if len(options) != len(source_tokens):
            return False, "ast-token-count"
        token_iterator = iter(source_tokens)
        source_skeleton = "".join(
            item if isinstance(item, str) else next(token_iterator)
            for item in source_window
        )
        if original != source_skeleton:
            return False, "ast-source-skeleton"
        current_projection = _current_ast_token_projection(
            source_window, source_document=source_document,
        )
        if current_projection is None or len(current_projection) != len(options):
            return False, "ast-dynamic-slot-unrecognized"
        if expected_tokens is not None:
            expected = tuple(expected_tokens)
            if len(expected) != len(options):
                return False, "ast-token-count"
            if tuple(source_tokens) != expected:
                return False, "ast-token-identity"
        for number, (token, names) in enumerate(zip(source_tokens, options), 1):
            match = _TEMPLATE_TOKEN.fullmatch(token)
            if (
                match is None
                or int(match.group(2)) != number
                or (
                    match.group(1) not in names
                    and token != current_projection[number - 1]
                )
            ):
                return False, "ast-token-identity"
        expected_set = set(source_tokens)
    elif expected_tokens is not None:
        expected = tuple(expected_tokens)
        if tuple(source_tokens) != expected:
            return False, "root-token-sequence"
        expected_set = set(expected)
    else:
        return False, "no-source-token-projection"
    if translation is not None:
        translated_tokens = _template_tokens(translation)
        if translated_tokens is None or len(translated_tokens) != len(source_tokens):
            return False, "translation-token-count"
        if set(translated_tokens) != expected_set or len(set(translated_tokens)) != len(translated_tokens):
            return False, "translation-token-identity"
    return True, "root-exact-slot-identity"


def _pointer_order(pointer: str) -> tuple[tuple[int, object], ...]:
    """Natural JSON-pointer order, with array indexes ordered numerically."""

    result: list[tuple[int, object]] = []
    for token in _pointer_tokens(pointer):
        if token.isdecimal():
            result.append((0, int(token)))
        else:
            result.append((1, token))
    return tuple(result)


@dataclass(frozen=True)
class FixedLiteralSegment:
    """One direct fixed source segment claimed by one template root."""

    identity: ExactIdentity
    source_pointer: str
    segment_order: int
    # ``active`` rows belong to the current structure.  ``prior`` rows were
    # already retired by a previous formal ownership report and are retained
    # only so cumulative provenance is not lost.
    source_snapshot: str = "active"

    @property
    def is_historical(self) -> bool:
        return self.source_snapshot != "active"

    def record(self) -> dict[str, object]:
        record: dict[str, object] = {
            "identity": {
                "translation_file": self.identity[0],
                "key": self.identity[1],
                "original": self.identity[2],
            },
            "source_pointer": self.source_pointer,
            "segment_order": self.segment_order,
        }
        if self.is_historical:
            record["source_snapshot"] = self.source_snapshot
        return record


@dataclass(frozen=True)
class FixedLiteralClaim:
    """Ownership and migration disposition for one template root."""

    template: ExactIdentity
    source_pointer: str
    segments: tuple[FixedLiteralSegment, ...]
    disposition: str
    reason: str

    @property
    def fixed_identities(self) -> tuple[ExactIdentity, ...]:
        return tuple(segment.identity for segment in self.segments)

    @property
    def excluded(self) -> bool:
        """Whether the source boundary is deliberately outside this seam."""

        return self.reason.startswith("excluded-") or self.template[1].endswith(
            ".__postpositive_template__"
        )

    def record(self) -> dict[str, object]:
        return {
            "template": {
                "translation_file": self.template[0],
                "key": self.template[1],
                "original": self.template[2],
            },
            "source_pointer": self.source_pointer,
            "segments": [segment.record() for segment in self.segments],
            "disposition": self.disposition,
            "reason": self.reason,
        }


@dataclass(frozen=True)
class FixedLiteralOwnershipPlan:
    """Immutable ownership/migration plan shared by downstream callers."""

    claims: tuple[FixedLiteralClaim, ...] = ()

    @property
    def absorbed(self) -> tuple[FixedLiteralClaim, ...]:
        return tuple(claim for claim in self.claims if claim.disposition == "absorbed")

    @property
    def ambiguous(self) -> tuple[FixedLiteralClaim, ...]:
        return tuple(claim for claim in self.claims if claim.disposition == "ambiguous")

    @property
    def preserved(self) -> tuple[FixedLiteralClaim, ...]:
        return tuple(claim for claim in self.claims if claim.disposition == "preserved")

    @property
    def excluded(self) -> tuple[FixedLiteralClaim, ...]:
        return tuple(claim for claim in self.claims if claim.excluded)

    @property
    def unresolved(self) -> tuple[FixedLiteralClaim, ...]:
        """Claims which keep a fixed carrier outside the owning root.

        ``preserved`` and ``ambiguous`` are deliberately different from a
        successful absorption: the former is retained for losslessness and
        the latter has not got a unique source/translation owner.  Neither
        may be reported as a root-only closure.  Explicitly excluded
        boundaries (post-positive/BuildingBlock/branch) are outside this
        body fixed-literal contract and are reported separately.
        """

        return tuple(
            claim
            for claim in self.claims
            if not claim.excluded and claim.disposition != "absorbed"
        )

    @property
    def root_only_status(self) -> str:
        """Return the truthful closure state for this ownership plan.

        An empty plan is ``not-applicable`` rather than ``closed``: no source
        claim was proven, so a caller must not present the candidate as having
        passed the root-only fixed-literal closure.  Excluded boundaries do
        not make an applicable body plan unresolved.
        """

        applicable = tuple(claim for claim in self.claims if not claim.excluded)
        if not applicable:
            return "not-applicable"
        return "closed" if not any(
            claim.disposition != "absorbed" for claim in applicable
        ) else "unclosed"

    @property
    def root_only_closed(self) -> bool:
        """Whether every applicable ownership claim is absorbed."""

        return self.root_only_status == "closed"

    def root_only_closure_report(self) -> dict[str, object]:
        """Serialize closure status and unresolved reasons for build reports.

        The report is explanatory data, not an extra write gate.  In
        particular, an unresolved claim remains in the output and is surfaced
        here instead of being silently counted as a successful migration.
        """

        unresolved = self.unresolved
        applicable = tuple(claim for claim in self.claims if not claim.excluded)
        ambiguous = tuple(
            claim
            for claim in unresolved
            if claim.disposition == "ambiguous"
        )
        preserved = tuple(
            claim
            for claim in unresolved
            if claim.disposition == "preserved"
        )
        excluded = self.excluded
        status = self.root_only_status
        if status == "closed":
            message = "all applicable fixed-literal claims are absorbed by their template roots"
        elif status == "not-applicable":
            message = "no applicable fixed-literal ownership claim was discovered"
        else:
            message = (
                "root-only fixed-literal closure is unresolved; preserved and "
                "ambiguous claims retain their legacy carriers"
            )
        return {
            "status": status,
            "closed": status == "closed",
            "unresolved": bool(unresolved),
            "message": message,
            "counts": {
                "claims": len(self.claims),
                "applicable_claims": len(applicable),
                "absorbed_roots": len(self.absorbed),
                "unresolved_roots": len(unresolved),
                "ambiguous_roots": len(ambiguous),
                "preserved_roots": len(preserved),
                "excluded_roots": len(excluded),
                "absorbed_fixed_literals": len(self.cumulative_removal_identities),
                "active_removals": len(self.removal_identities),
                "historical_removals": len(self.historical_removal_identities),
            },
            "unresolved_claims": [claim.record() for claim in unresolved],
            "excluded_claims": [claim.record() for claim in excluded],
        }

    @property
    def removal_identities(self) -> frozenset[ExactIdentity]:
        """Current active rows authorized for physical removal."""

        return frozenset(
            segment.identity
            for claim in self.absorbed
            for segment in claim.segments
            if not segment.is_historical
        )

    @property
    def active_removal_identities(self) -> frozenset[ExactIdentity]:
        """Explicit spelling for callers that mutate the current structure."""

        return self.removal_identities

    @property
    def historical_removal_identities(self) -> frozenset[ExactIdentity]:
        """Occurrences inherited from a prior absorbed ownership report."""

        return frozenset(
            segment.identity
            for claim in self.absorbed
            for segment in claim.segments
            if segment.is_historical
        )

    @property
    def cumulative_removal_identities(self) -> frozenset[ExactIdentity]:
        """Current and historical occurrences in the formal removal history."""

        return self.removal_identities | self.historical_removal_identities

    # The manifest/incremental seam uses this name.  Keep it as a property of
    # the shared plan rather than making each consumer reconstruct the set.
    @property
    def allowed_removed_active(self) -> tuple[ExactIdentity, ...]:
        """Sorted exact identities authorized by the formal removal plan.

        The tuple is intentionally deterministic for manifests and reports.
        The legacy callers only require an iterable, while the public AST
        contract uses tuple equality to make accidental set-order leakage
        visible in tests.
        """

        # Despite the historical name, this manifest field is the cumulative
        # occurrence ledger.  Consumers that remove physical rows use
        # ``active_removal_identities`` instead.
        return tuple(sorted(self.cumulative_removal_identities))

    def records(self) -> tuple[dict[str, object], ...]:
        return tuple(claim.record() for claim in self.claims)

    @property
    def roots(self) -> tuple["FixedLiteralOwnership", ...]:
        """Compatibility view used by validators and human-readable audits."""

        return tuple(
            FixedLiteralOwnership(
                template=claim.template,
                status=(
                    "ambiguous"
                    if claim.disposition == "ambiguous"
                    else "excluded"
                    if claim.excluded
                    else "allowed"
                    if claim.disposition == "absorbed"
                    else "preserved"
                ),
                fixed_literals=tuple(
                    {
                        **segment.record(),
                        "migration": "migrated"
                        if claim.disposition == "absorbed"
                        else "preserved",
                    }
                    for segment in claim.segments
                ),
                reason=claim.reason,
            )
            for claim in self.claims
        )

    @property
    def counts(self) -> dict[str, int]:
        roots = self.roots
        return {
            "root_total": len(roots),
            "root_allowed": sum(item.status == "allowed" for item in roots),
            "root_ambiguous": sum(item.status == "ambiguous" for item in roots),
            "root_preserved": sum(item.status == "preserved" for item in roots),
            "root_excluded": sum(item.status == "excluded" for item in roots),
            "fixed_literal_total": sum(len(item.fixed_literals) for item in roots),
            "absorbed": len(self.absorbed),
            "ambiguous": len(self.ambiguous),
            "preserved": len(self.preserved),
            "removals": len(self.cumulative_removal_identities),
            "active_removals": len(self.removal_identities),
            "historical_removals": len(self.historical_removal_identities),
        }

    def as_dict(self) -> dict[str, object]:
        return {
            "schema": SCHEMA,
            "roots": [
                {
                    "template": {
                        "translation_file": item.template[0],
                        "key": item.template[1],
                        "original": item.template[2],
                    },
                    "status": item.status,
                    "fixed_literals": list(item.fixed_literals),
                    "reason": item.reason,
                }
                for item in self.roots
            ],
            "claims": list(self.records()),
            "counts": dict(self.counts),
            "root_only_closure": self.root_only_closure_report(),
            "removal_plan": self.manifest()["removal_plan"],
        }

    def manifest(self) -> dict[str, object]:
        """Return the stable plan payload written beside a candidate."""

        removals = [
            {
                "exact_identity": {
                    "translation_file": identity[0],
                    "key": identity[1],
                    "original": identity[2],
                },
                "occurrence": {
                    "source_pointer": segment.source_pointer,
                    "segment_order": segment.segment_order,
                    "template": {
                        "translation_file": claim.template[0],
                        "key": claim.template[1],
                        "original": claim.template[2],
                    },
                },
                **(
                    {"source_snapshot": segment.source_snapshot}
                    if segment.is_historical
                    else {}
                ),
                "status": "absorbed",
                "reason": claim.reason,
            }
            for claim in self.absorbed
            for segment in claim.segments
            for identity in (segment.identity,)
        ]
        return {
            "schema": SCHEMA,
            "claims": list(self.records()),
            "root_only_closure": self.root_only_closure_report(),
            "removal_plan": {
                "schema": SCHEMA,
                "allowed_removed_active": removals,
            },
            "counts": {**self.counts, "claims": len(self.claims)},
        }


@dataclass(frozen=True)
class FixedLiteralOwnership:
    """Stable root-level audit record exposed by ``FixedLiteralOwnershipPlan``."""

    template: ExactIdentity
    status: str
    fixed_literals: tuple[dict[str, object], ...]
    reason: str

    def as_dict(self) -> dict[str, object]:
        return {
            "template": {
                "translation_file": self.template[0],
                "key": self.template[1],
                "original": self.template[2],
            },
            "status": self.status,
            "fixed_literals": list(self.fixed_literals),
            "reason": self.reason,
        }


def _root_disposition(
    root: object,
    *,
    source_window: Sequence[object] | None = None,
    source_document: object | None = None,
    expected_tokens: Sequence[str] | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> tuple[str, str]:
    """Classify a root without allowing a malformed translation to absorb."""

    key = getattr(root, "key", "")
    translation = getattr(root, "translation", None)
    if translation == "":
        # A blank root is never a deletion authority at this seam.  It may be
        # a draft, a stale import, or a partially migrated row; in all cases
        # retaining the direct fixed carriers is the only way to avoid losing
        # translator work.  An intentional all-empty publication is handled
        # by the runtime/template compiler, not by ownership discovery.
        return "preserved", "root-blank"
    original = getattr(root, "original", "")
    if not isinstance(translation, str) or not isinstance(original, str):
        return "ambiguous", "root-fields-invalid"
    proven, reason = prove_template_token_binding(
        root,
        source_window=source_window,
        source_document=source_document,
        expected_tokens=expected_tokens,
        translation=translation,
        document_digest_cache=document_digest_cache,
    )
    return ("absorbed", reason) if proven else ("ambiguous", reason)


def plan_from_assignments(
    specs: Iterable[object],
    template_rows: Iterable[object],
    assignments: Iterable[tuple[object, str, int | None, str]],
    *,
    expected_fixed_pointers: Mapping[str, Sequence[str]] | None = None,
    source_document: object | None = None,
) -> FixedLiteralOwnershipPlan:
    """Build claims from source-resolved direct assignments.

    ``assignments`` is the exporter seam's exact source result.  Only
    ``slot_number is None`` rows become fixed segments; branch/dynamic rows
    stay outside this plan.  ``expected_fixed_pointers`` is an optional
    source-AST projection supplied by a caller that has already resolved the
    current render window.  When present, it lets this seam distinguish a
    missing carrier from an ordinary empty assignment list without looking at
    source text or translated text.  A missing root/carrier is preserved, and
    a non-empty malformed root is ambiguous, so a caller cannot accidentally
    delete the whole group while trying to migrate one row.
    """

    # Materialize these public iterables once.  The exporter passes tuples,
    # while small integrations often pass generators; consuming a generator
    # once for the index and again for the root rows would otherwise make the
    # ownership plan silently lose its roots.
    specs = tuple(specs)
    template_rows = tuple(template_rows)
    assignments = tuple(assignments)
    specs_by_layout = {getattr(spec, "layout_id"): spec for spec in specs}
    rows_by_layout = {
        getattr(spec, "layout_id"): row
        for spec, row in zip(specs, template_rows)
    }
    grouped: dict[str, list[tuple[object, str]]] = {}
    for row, layout_id, slot_number, pointer in assignments:
        if slot_number is None:
            grouped.setdefault(layout_id, []).append((row, pointer))
    expected = {
        str(layout_id): tuple(str(pointer) for pointer in pointers)
        for layout_id, pointers in (expected_fixed_pointers or {}).items()
    }
    # A caller may supply an expected source window whose direct fixed span has
    # no current ParaTranz rows at all.  Retain that layout in the claim set so
    # the result reports the missing carrier instead of silently omitting the
    # ownership proof.
    for layout_id in expected:
        grouped.setdefault(layout_id, [])
    claims: list[FixedLiteralClaim] = []
    for layout_id, values in grouped.items():
        spec = specs_by_layout.get(layout_id)
        root = rows_by_layout.get(layout_id)
        if spec is None:
            continue
        expected_pointers = expected.get(layout_id)
        by_pointer: dict[str, list[object]] = {}
        for row, pointer in values:
            by_pointer.setdefault(pointer, []).append(row)
        if expected_pointers is None:
            expected_pointers = tuple(sorted(by_pointer, key=_pointer_order))
        expected_counts: dict[str, int] = {}
        for pointer in expected_pointers:
            expected_counts[pointer] = expected_counts.get(pointer, 0) + 1
        expected_duplicates = tuple(
            pointer for pointer in expected_pointers if expected_counts[pointer] > 1
        )
        # Keep the source declaration order for the report.  Duplicate
        # pointers remain visible as duplicate carriers; choosing one here
        # would make the report look safe while the output still has two
        # occurrence identities for one source child.
        ordered_pointers = tuple(
            sorted(
                set(expected_pointers) | set(by_pointer),
                key=_pointer_order,
            )
        )
        ordered = [
            (row, pointer)
            for pointer in ordered_pointers
            for row in by_pointer.get(pointer, ())
        ]
        segments = tuple(
            FixedLiteralSegment(
                exact_identity(getattr(row, "exact_identity")),
                pointer,
                index,
            )
            for index, (row, pointer) in enumerate(ordered)
        )
        implicit_whitespace: dict[str, str] = {}
        if source_document is not None:
            for pointer in expected_pointers:
                if by_pointer.get(pointer):
                    continue
                try:
                    value = resolve_pointer(source_document, pointer)
                except ImportValidationError:
                    continue
                if isinstance(value, str) and not value.strip():
                    implicit_whitespace[pointer] = value
        missing_pointers = tuple(
            pointer for pointer in expected_pointers
            if not by_pointer.get(pointer) and pointer not in implicit_whitespace
        )
        duplicate_pointers = tuple(
            pointer for pointer in expected_pointers
            if len(by_pointer.get(pointer, ())) > 1
        )
        unexpected_pointers = tuple(
            pointer for pointer in by_pointer if pointer not in set(expected_pointers)
        )
        if root is None:
            # TemplateSpec carries the canonical identity in production.  A
            # tiny legacy test double may not; keep that compatibility caller
            # lossless rather than manufacturing an identity from translated
            # text.  Production callers therefore always receive a report.
            relative_path = getattr(spec, "relative_path", None)
            key = getattr(spec, "key", None)
            original = getattr(spec, "canonical_original", None)
            if all(isinstance(item, str) for item in (relative_path, key, original)):
                reasons = ["root-missing"]
                if missing_pointers:
                    reasons.append("carrier-missing:" + ",".join(missing_pointers))
                if duplicate_pointers:
                    reasons.append("carrier-duplicate:" + ",".join(duplicate_pointers))
                if expected_duplicates:
                    reasons.append(
                        "expected-pointer-duplicate:"
                        + ",".join(dict.fromkeys(expected_duplicates))
                    )
                if unexpected_pointers:
                    reasons.append("carrier-unexpected:" + ",".join(unexpected_pointers))
                claims.append(
                    FixedLiteralClaim(
                        (relative_path, key, original),
                        str(getattr(spec, "source_pointer", "")),
                        segments,
                        "preserved",
                        ";".join(reasons),
                    )
                )
            continue
        spec_identity_values = (
            getattr(spec, "relative_path", None),
            getattr(spec, "key", None),
            getattr(spec, "canonical_original", None),
        )
        spec_identity = (
            exact_identity(spec_identity_values)
            if all(isinstance(item, str) for item in spec_identity_values)
            else None
        )
        root_identity = exact_identity(getattr(root, "exact_identity"))
        if spec_identity is not None and root_identity != spec_identity:
            claims.append(
                FixedLiteralClaim(
                    root_identity,
                    str(getattr(spec, "source_pointer", "")),
                    segments,
                    "ambiguous",
                    "root-identity-mismatch",
                )
            )
            continue
        if missing_pointers or duplicate_pointers or unexpected_pointers:
            issue_parts: list[str] = []
            if missing_pointers:
                issue_parts.append("carrier-missing:" + ",".join(missing_pointers))
            if duplicate_pointers:
                issue_parts.append("carrier-duplicate:" + ",".join(duplicate_pointers))
            if expected_duplicates:
                issue_parts.append(
                    "expected-pointer-duplicate:"
                    + ",".join(dict.fromkeys(expected_duplicates))
                )
            if unexpected_pointers:
                issue_parts.append("carrier-unexpected:" + ",".join(unexpected_pointers))
            claims.append(
                FixedLiteralClaim(
                    root_identity,
                    str(getattr(spec, "source_pointer", "")),
                    segments,
                    "ambiguous"
                    if duplicate_pointers or unexpected_pointers or expected_duplicates
                    else "preserved",
                    ";".join(issue_parts),
                )
            )
            continue
        expected_route = (
            spec_identity[0]
            if spec_identity is not None
            else root_identity[0]
        )
        if any(segment.identity[0] != expected_route for segment in segments):
            claims.append(
                FixedLiteralClaim(
                    root_identity,
                    str(getattr(spec, "source_pointer", "")),
                    segments,
                    "ambiguous",
                    "carrier-identity-mismatch",
                )
            )
            continue

        # Reconstruct the source skeleton when every slot supplies its current
        # AST pointer.  This independently binds each fixed carrier's original
        # to the root, so a stale/wrong exact identity cannot be authorized by
        # reusing a valid pointer.  Historical test doubles without slot
        # pointers keep the older token-only proof instead of inventing source
        # evidence that the caller did not provide.
        skeleton_parts: list[tuple[str, str]] = []
        skeleton_complete = True
        for pointer_value in expected_pointers:
            if pointer_value in implicit_whitespace:
                # Spaces are already literal AST skeleton, even when the
                # original translation file never gave them a separate row.
                skeleton_parts.append((pointer_value, implicit_whitespace[pointer_value]))
                continue
            carriers = by_pointer.get(pointer_value, ())
            originals = {
                exact_identity(getattr(carrier, "exact_identity"))[2]
                for carrier in carriers
            }
            if len(originals) != 1:
                skeleton_complete = False
                break
            skeleton_parts.append((pointer_value, next(iter(originals))))
        for slot in getattr(spec, "slots", ()):
            slot_pointer = getattr(slot, "source_pointer", None)
            slot_name = getattr(slot, "name", None)
            slot_number = getattr(slot, "number", None)
            if (
                not isinstance(slot_pointer, str)
                or not isinstance(slot_name, str)
                or isinstance(slot_number, bool)
                or not isinstance(slot_number, int)
            ):
                skeleton_complete = False
                break
            skeleton_parts.append(
                (slot_pointer, f"⟦{slot_name}:{slot_number:02d}⟧")
            )
        if skeleton_complete:
            assignment_skeleton = "".join(
                value
                for _, value in sorted(
                    skeleton_parts, key=lambda item: _pointer_order(item[0])
                )
            )
            if assignment_skeleton != root_identity[2]:
                claims.append(
                    FixedLiteralClaim(
                        root_identity,
                        str(getattr(spec, "source_pointer", "")),
                        segments,
                        "ambiguous",
                        "carrier-identity-mismatch",
                    )
                )
                continue
        slot_tokens = tuple(
            f"⟦{getattr(slot, 'name')}:{int(getattr(slot, 'number')):02d}⟧"
            for slot in getattr(spec, "slots", ())
            if isinstance(getattr(slot, "name", None), str)
        )
        disposition, reason = _root_disposition(
            root,
            # An empty declared slot list is authoritative too: it must not
            # fall back to the permissive no-projection path, which could
            # otherwise absorb a root carrying arbitrary/Bogus tokens.
            expected_tokens=slot_tokens,
        )
        claims.append(
            FixedLiteralClaim(
                exact_identity(getattr(root, "exact_identity")),
                str(getattr(spec, "source_pointer", "")),
                segments,
                disposition,
                reason,
            )
        )
    # A source occurrence can only have one root owner.  Do this after all
    # assignments are collected so the entire overlapping groups are
    # quarantined together; removing whichever group happened to be visited
    # first would be a partial deletion.
    by_segment: dict[tuple[str, str], list[int]] = {}
    for index, claim in enumerate(claims):
        for segment in claim.segments:
            by_segment.setdefault((claim.template[0], segment.source_pointer), []).append(index)
    ambiguous = {
        index
        for owners in by_segment.values()
        if len(set(owners)) > 1
        for index in owners
    }
    if ambiguous:
        claims = [
            claim
            if index not in ambiguous
            else FixedLiteralClaim(
                claim.template,
                claim.source_pointer,
                claim.segments,
                "ambiguous",
                "ambiguous-overlapping-root",
            )
            for index, claim in enumerate(claims)
        ]
    return FixedLiteralOwnershipPlan(tuple(sorted(claims, key=lambda item: item.template)))


def _context_value(context: object, label: str) -> str | None:
    if not isinstance(context, str):
        return None

    pattern = re.compile(
        rf"^\s*{re.escape(label)}\s*[:：]\s*(?P<value>[^\r\n]+?)\s*$",
        re.IGNORECASE,
    )
    for line in context.splitlines():
        match = pattern.fullmatch(line)
        if match:
            return match.group("value")
    return None


def _context_window(context: object) -> tuple[int, int] | None:
    value = _context_value(context, "Source window")
    if value is None:
        return None

    match = re.fullmatch(r"\[\s*([0-9]+)\s*,\s*([0-9]+)\s*\]", value)
    if match is None or int(match.group(2)) <= int(match.group(1)):
        return None
    return int(match.group(1)), int(match.group(2))


def _pointer_value(document: object, pointer: str) -> object:
    current = document
    if pointer:
        for token in _pointer_tokens(pointer):
            if isinstance(current, list) and token.isdigit():
                index = int(token)
                if index >= len(current):
                    raise KeyError(pointer)
                current = current[index]
            elif isinstance(current, Mapping) and token in current:
                current = current[token]
            else:
                raise KeyError(pointer)
    return current


def _prior_absorbed_segments(
    value: object,
) -> dict[ExactIdentity, tuple[FixedLiteralSegment, ...]]:
    """Decode only formally absorbed occurrences from a prior plan.

    A prior removal list by itself is not enough evidence: the claim, root
    identity, segment pointer, and disposition must all come from the same
    ownership report.  Invalid or incomplete prior data yields no inheritance;
    callers then take the normal fail-closed ``carrier-missing`` path.
    """

    if value is None:
        return {}
    claims_value = getattr(value, "claims", None)
    serialized = isinstance(value, Mapping)
    if claims_value is None:
        if serialized:
            if value.get("schema") != OWNERSHIP_SCHEMA:
                return {}
            claims_value = value.get("claims")
            removal_plan = value.get("removal_plan")
            if not isinstance(removal_plan, Mapping):
                return {}
            raw_removals = removal_plan.get("allowed_removed_active")
            if not isinstance(raw_removals, list):
                return {}
        elif isinstance(value, Sequence) and not isinstance(value, (str, bytes, bytearray)):
            claims_value = value
            raw_removals = None
        else:
            return {}
    else:
        raw_removals = None
    if not isinstance(claims_value, Sequence) or isinstance(
        claims_value, (str, bytes, bytearray)
    ):
        return {}

    decoded: dict[ExactIdentity, tuple[FixedLiteralSegment, ...]] = {}
    all_occurrences: set[tuple[ExactIdentity, ExactIdentity, str, int]] = set()
    claim_occurrences: set[tuple[ExactIdentity, ExactIdentity, str, int]] = set()
    seen_roots: set[ExactIdentity] = set()
    invalid_roots: set[ExactIdentity] = set()
    for raw_claim in claims_value:
        if hasattr(raw_claim, "template"):
            root_value = getattr(raw_claim, "template")
            disposition = getattr(raw_claim, "disposition", None)
            pointer_value = getattr(raw_claim, "source_pointer", None)
            raw_segments = getattr(raw_claim, "segments", None)
        elif isinstance(raw_claim, Mapping):
            root_value = raw_claim.get("template")
            disposition = raw_claim.get("disposition")
            pointer_value = raw_claim.get("source_pointer")
            raw_segments = raw_claim.get("segments")
        else:
            continue
        try:
            root = exact_identity(root_value)
        except (TypeError, ValueError):
            continue
        if root in seen_roots:
            invalid_roots.add(root)
            continue
        seen_roots.add(root)
        if disposition != "absorbed" or not isinstance(pointer_value, str) or not pointer_value.startswith("/"):
            # A non-absorbed root is intentionally never a source of
            # historical removal authority.
            continue
        if not isinstance(raw_segments, Sequence) or isinstance(
            raw_segments, (str, bytes, bytearray)
        ):
            invalid_roots.add(root)
            continue
        segments: list[FixedLiteralSegment] = []
        for raw_segment in raw_segments:
            if hasattr(raw_segment, "identity"):
                identity_value = getattr(raw_segment, "identity")
                segment_pointer = getattr(raw_segment, "source_pointer", None)
                segment_order = getattr(raw_segment, "segment_order", None)
                source_snapshot = getattr(raw_segment, "source_snapshot", "prior")
            elif isinstance(raw_segment, Mapping):
                identity_value = raw_segment.get("identity")
                segment_pointer = raw_segment.get("source_pointer")
                segment_order = raw_segment.get("segment_order")
                source_snapshot = raw_segment.get("source_snapshot", "prior")
            else:
                invalid_roots.add(root)
                continue
            try:
                identity = exact_identity(identity_value)
            except (TypeError, ValueError):
                invalid_roots.add(root)
                continue
            if (
                identity[0] != root[0]
                or not isinstance(segment_pointer, str)
                or not segment_pointer.startswith("/")
                or isinstance(segment_order, bool)
                or not isinstance(segment_order, int)
                or segment_order < 0
                or not isinstance(source_snapshot, str)
            ):
                invalid_roots.add(root)
                continue
            occurrence = (root, identity, segment_pointer, segment_order)
            if occurrence in claim_occurrences:
                invalid_roots.add(root)
                continue
            claim_occurrences.add(occurrence)
            segments.append(
                FixedLiteralSegment(
                    identity,
                    segment_pointer,
                    segment_order,
                    source_snapshot if source_snapshot != "active" else "prior",
                )
            )
        if not segments:
            invalid_roots.add(root)
        else:
            decoded[root] = tuple(segments)

    if serialized:
        if raw_removals is None:
            return {}
        for raw_item in raw_removals:
            if not isinstance(raw_item, Mapping) or raw_item.get("status") != "absorbed":
                return {}
            occurrence_value = raw_item.get("occurrence")
            if not isinstance(occurrence_value, Mapping):
                return {}
            try:
                identity = exact_identity(raw_item.get("exact_identity"))
                root = exact_identity(occurrence_value.get("template"))
            except (TypeError, ValueError):
                return {}
            pointer = occurrence_value.get("source_pointer")
            order = occurrence_value.get("segment_order")
            if (
                not isinstance(pointer, str)
                or not pointer.startswith("/")
                or isinstance(order, bool)
                or not isinstance(order, int)
                or order < 0
            ):
                return {}
            occurrence = (root, identity, pointer, order)
            if occurrence in all_occurrences:
                return {}
            all_occurrences.add(occurrence)
        if all_occurrences != claim_occurrences:
            return {}
    for root in invalid_roots:
        decoded.pop(root, None)
    return decoded


def build_fixed_literal_ownership_plan(
    rows: Sequence[object],
    *,
    source_documents: Mapping[str, object] | None = None,
    ordinary_source_pointers: Mapping[ExactIdentity, str] | None = None,
    root_rows: Sequence[object] | None = None,
    prior_ownership: object | None = None,
    document_digest_cache: SourceDocumentDigestCache | None = None,
) -> FixedLiteralOwnershipPlan:
    """Build ownership from current source AST windows and exact row pointers.

    This is the production adapter used by UTF-8 regeneration.  A synthetic
    root must carry ``Source owner``, ``Source pointer`` and ``Source window``
    context.  The AST child must be a string and the legacy row must resolve
    to exactly that direct child pointer.  Thus dynamic descendants, branches,
    and shared BuildingBlock definitions cannot be absorbed accidentally.
    """

    if document_digest_cache is None:
        document_digest_cache = SourceDocumentDigestCache()
    pointers = ordinary_source_pointers or {}
    by_pointer = {identity: pointer for identity, pointer in pointers.items()}
    # Reverse index avoids rescanning every exact identity for every literal
    # in every source window (the previous comprehension was quadratic in the
    # full S1/S2 ownership plan).
    identities_by_pointer: dict[tuple[str, str], list[tuple[str, str, str]]] = {}
    for identity, resolved in by_pointer.items():
        identities_by_pointer.setdefault((identity[0], resolved), []).append(identity)
    prior_by_root = _prior_absorbed_segments(prior_ownership)
    rows_by_identity: dict[ExactIdentity, list[object]] = {}
    for row in rows:
        if hasattr(row, "exact_identity"):
            rows_by_identity.setdefault(getattr(row, "exact_identity"), []).append(row)
    candidates = root_rows if root_rows is not None else rows
    roots: list[object] = []
    seen: set[ExactIdentity] = set()
    for row in candidates:
        key = getattr(row, "key", "")
        identity = getattr(row, "exact_identity", None)
        if not isinstance(key, str) or not key.endswith(
            (".__body_template__", ".__postpositive_template__")
        ):
            continue
        if not isinstance(identity, tuple) or len(identity) != 3 or identity in seen:
            continue
        seen.add(identity)
        roots.append(row)

    claims: list[FixedLiteralClaim] = []
    for root in roots:
        route = getattr(root, "relative_path", None)
        pointer = _context_value(getattr(root, "context", None), "Source pointer")
        window = _context_window(getattr(root, "context", None))
        owner = _context_value(getattr(root, "context", None), "Source owner")
        document = source_documents.get(owner) if source_documents and owner else None
        if not isinstance(route, str) or not isinstance(pointer, str) or window is None:
            continue
        execution_path = _context_value(
            getattr(root, "context", None), "Source execution path"
        )
        key = getattr(root, "key", "")
        # Branch/post-positive boundaries and opaque BuildingBlock definitions
        # are not body fixed-literal ownership.  Emit an explicit excluded
        # claim so audits can distinguish deliberate preservation from missing
        # source evidence.
        excluded_reason: str | None = None
        if execution_path is None:
            # A body root without an explicit execution path is not the same
            # thing as a root-path body.  Older rows often have only pointer
            # and window metadata; accepting those rows here would let stale
            # or branch-derived context authorize deletion of direct fixed
            # carriers.  Keep the claim visible for review, but require the
            # exact ``root`` path emitted by the current source traversal
            # before any fixed literal can become removable.
            excluded_reason = "excluded-missing-execution-path"
        elif execution_path != "root":
            # A non-root execution path identifies a conditional/alternative
            # render boundary.  It must never be folded into root ownership;
            # this exact comparison also rejects malformed path values.
            excluded_reason = "excluded-branch-boundary"
        start, end = window
        if excluded_reason is not None:
            claims.append(
                FixedLiteralClaim(
                    exact_identity(getattr(root, "exact_identity")),
                    pointer,
                    (),
                    "preserved",
                    excluded_reason,
                )
            )
            continue
        source_node: object
        try:
            source_node = _pointer_value(document, pointer)
        except (KeyError, TypeError):
            continue
        if not isinstance(source_node, list):
            continue
        if end > len(source_node):
            claims.append(FixedLiteralClaim(
                exact_identity(getattr(root, "exact_identity")), pointer, (),
                "preserved", "source-window-incomplete",
            ))
            continue
        root_identity = exact_identity(getattr(root, "exact_identity"))
        # Validate every inherited occurrence against the current AST before
        # allowing it to satisfy a missing carrier.  A prior report cannot
        # carry a source pointer across a changed root/window or a changed
        # source literal, even when its root key happens to be unchanged.
        prior_by_pointer: dict[str, list[FixedLiteralSegment]] = {}
        for prior_segment in prior_by_root.get(root_identity, ()):
            segment_pointer = prior_segment.source_pointer
            prefix = pointer.rstrip("/") + "/"
            tail = segment_pointer[len(prefix):] if segment_pointer.startswith(prefix) else ""
            try:
                segment_index = int(tail) if tail and "/" not in tail else -1
            except ValueError:
                segment_index = -1
            current_pointer = by_pointer.get(prior_segment.identity)
            valid = (
                segment_pointer.startswith(prefix)
                and segment_index >= start
                and segment_index < end
                and segment_index < len(source_node)
                and prior_segment.segment_order == segment_index
                and isinstance(source_node[segment_index], str)
                and source_node[segment_index] == prior_segment.identity[2]
                and (current_pointer is None or current_pointer == segment_pointer)
            )
            if valid:
                prior_by_pointer.setdefault(segment_pointer, []).append(prior_segment)
        segments: list[FixedLiteralSegment] = []
        carrier_issues: list[tuple[str, str]] = []
        for index in range(start, min(end, len(source_node))):
            if not isinstance(source_node[index], str):
                continue
            # Empty source fragments are structural separators rather than
            # translator-facing literals.  They intentionally have no
            # ParaTranz carrier and must not quarantine an otherwise valid
            # root claim.
            if source_node[index] == "":
                continue
            child_pointer = f"{pointer}/{index}"
            matches = identities_by_pointer.get((route, child_pointer), ())
            if not matches:
                inherited = prior_by_pointer.get(child_pointer, ())
                if inherited:
                    # The occurrence is already retired in the prior formal
                    # plan.  Keep its exact identity/pointer in the current
                    # claim, but mark it historical so migration does not try
                    # to delete a row that is absent from ``rows``.
                    segments.extend(
                        replace(segment, source_snapshot="prior")
                        for segment in inherited
                    )
                    continue
                from packages.packager.branch_bindings import _is_branch_flush_literal

                if _is_branch_flush_literal(source_node[index]):
                    # Use the exporter's existing layout-glue classification.
                    # A carrier, if present, still participates in ownership;
                    # only source glue with no translation row needs no claim.
                    continue
                # A non-empty direct source segment without an exact carrier
                # is not evidence that the row was intentionally absorbed.
                # Record the whole-root issue instead of silently omitting
                # this segment and partially absorbing its siblings.
                carrier_issues.append(("missing", child_pointer))
                continue
            # Different legacy keys may name the same actual AST occurrence.
            # Retain every exact alias in the claim instead of choosing one.
            # Repeated *identical* identities and stale source sentinels are
            # still whole-root failures; a pointer alone proves neither.
            for identity in sorted(matches):
                segments.append(FixedLiteralSegment(identity, child_pointer, index))
                inherited = prior_by_pointer.get(child_pointer, ())
                segments.extend(
                    replace(segment, source_snapshot="prior")
                    for segment in inherited
                    if segment.identity != identity
                )
                carriers = rows_by_identity.get(identity, ())
                if len(carriers) != 1:
                    carrier_issues.append(("duplicate" if carriers else "missing", child_pointer))
                elif identity[2] != source_node[index]:
                    carrier_issues.append(("source-mismatch", child_pointer))
        if len(rows_by_identity.get(getattr(root, "exact_identity"), ())) > 1:
            carrier_issues.append(("duplicate", pointer))
        if carrier_issues:
            issue_kinds = {kind for kind, _ in carrier_issues}
            disposition = "ambiguous" if issue_kinds - {"missing"} else "preserved"
            issue_label = "-and-".join(
                kind for kind in ("missing", "duplicate", "source-mismatch") if kind in issue_kinds
            )
            reason = "carrier-" + issue_label + ":" + ",".join(
                child_pointer for _, child_pointer in carrier_issues
            )
            claims.append(
                FixedLiteralClaim(
                    root_identity,
                    pointer,
                    tuple(segments),
                    disposition,
                    reason,
                )
            )
            continue
        if not segments:
            continue
        source_window = source_node[start:min(end, len(source_node))]
        disposition, reason = _root_disposition(
            root,
            source_window=source_window,
            source_document=document,
            document_digest_cache=document_digest_cache,
        )
        claims.append(
            FixedLiteralClaim(
                root_identity,
                pointer,
                tuple(segments),
                disposition,
                reason,
            )
        )
    by_segment: dict[tuple[str, str], list[int]] = {}
    for index, claim in enumerate(claims):
        # Only independently proven roots can compete for removal authority.
        # A failed/blank wider root keeps its original diagnostic and cannot
        # cancel a valid root's exact AST/carrier/token proof.  Two proven
        # roots sharing an occurrence still make both whole claims ambiguous.
        if claim.disposition != "absorbed":
            continue
        for segment in claim.segments:
            by_segment.setdefault((claim.template[0], segment.source_pointer), []).append(index)
    ambiguous = {
        index
        for owners in by_segment.values()
        if len(set(owners)) > 1
        for index in owners
    }
    if ambiguous:
        claims = [
            claim
            if index not in ambiguous
            else FixedLiteralClaim(
                claim.template,
                claim.source_pointer,
                claim.segments,
                "ambiguous",
                "ambiguous-overlapping-root",
            )
            for index, claim in enumerate(claims)
        ]
    return FixedLiteralOwnershipPlan(tuple(sorted(claims, key=lambda claim: claim.template)))


def write_fixed_literal_ownership_plan(path: object, plan: FixedLiteralOwnershipPlan) -> None:
    """Write the shared plan/report without introducing a second gate."""

    from pathlib import Path
    import json

    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(
        json.dumps(plan.manifest(), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
        newline="\n",
    )


def plan_records(value: object) -> tuple[Mapping[str, object], ...]:
    """Read claim records from a serialized ownership plan."""

    if not isinstance(value, Mapping):
        raise ValueError("fixed-literal ownership plan must be an object")
    if value.get("schema") != OWNERSHIP_SCHEMA:
        raise ValueError("unsupported fixed-literal ownership schema")
    claims = value.get("claims")
    if not isinstance(claims, list) or not all(isinstance(item, Mapping) for item in claims):
        raise ValueError("fixed-literal ownership claims must be an array")
    return tuple(claims)  # type: ignore[return-value]


__all__ = (
    "SCHEMA",
    "OWNERSHIP_SCHEMA",
    "ExactIdentity",
    "FixedLiteralClaim",
    "FixedLiteralOwnership",
    "FixedLiteralOwnershipPlan",
    "FixedLiteralSegment",
    "build_fixed_literal_ownership_plan",
    "exact_identity",
    "plan_from_assignments",
    "plan_records",
    "prove_template_token_binding",
    "write_fixed_literal_ownership_plan",
)
