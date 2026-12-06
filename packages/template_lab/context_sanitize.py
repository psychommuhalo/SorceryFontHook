"""Shared cleanup for translated payloads accidentally stored in context.

Context is review metadata, not part of a row's source identity.  It may show
the source sentence and the source values for each structural token, but an
occasional copy/paste can leave Chinese translations in those displays.  Keep
the metadata labels and structural markers while removing only the payload.
"""

from __future__ import annotations

import re
from functools import lru_cache


CONTEXT_CONTRACT_FIELDS = {
    "Source owner": "source_owner", "Source pointer": "source_pointer",
    "Source window": "source_window", "Source execution path": "execution_path",
    "Source expression": "source_expression", "Source ordinal": "source_ordinal",
    "Source slots": "source_slots", "Source literal": "source_literal",
    "Source statement effects": "source_statement_effects", "Source frame": "source_frame",
    "Template members": "members", "Template owners": "owners",
    "Template slot sources": "slot_sources",
}
CONTEXT_CONTRACT_HEADER_RE = re.compile(
    r"^(" + "|".join(re.escape(label) for label in CONTEXT_CONTRACT_FIELDS) + r")\s*[:：]\s?(.*)$",
)
CONTEXT_MACHINE_HEADERS = (
    *CONTEXT_CONTRACT_FIELDS, "Source fingerprint", "Source guards", "Source pointers", "sourceWindow",
    "Parent template", "Parent slot", "Review stage lineage", "Review execution lineage",
    "Review source-window absorption", "Legacy translation archive", "正文模板发布组",
)
CONTEXT_WARNING_FIELDS = {"Legacy seed": "legacy_seed"}

# ``【】`` is used by the context renderer to mark the currently displayed
# example.  It is structural, so keep those two characters even though they
# are in the general CJK punctuation range.
_CJK_CONTENT_RE = re.compile(
    r"[\u2e80-\u2fff\u3000-\u300f\u3012-\u303f\u31c0-\u31ef\u3400-\u9fff"
    r"\uf900-\ufaff\ufe30-\ufe4f\uff00-\uffef]"
)
_TOKEN_RE = re.compile(r"⟦[^⟦⟧]*⟧")
_TOKEN_ASSIGNMENT_RE = re.compile(
    r"^(?P<prefix>\s*⟦[^⟦⟧]+⟧\s*(?:=>|->|=|:)\s*)"
    r"(?P<value>.*)$"
)
_CONTEXT_PAYLOAD_RE = re.compile(
    r"^(?P<prefix>\s*(?:Source expression|例句|空值例句|完整句子|上文|下文|Example|Empty example|Complete sentence|Before|After)"
    r"\s*[:：])(?P<value>.*)$",
    re.IGNORECASE,
)
_CONTEXT_SECTION_RE = re.compile(
    r"^\s*(?:包含叶子|包含块|包含槽位|BuildingBlocks|Slots)\s*[:：]\s*$",
    re.IGNORECASE,
)
_CONTEXT_METADATA_RE = re.compile(
    r"^\s*(?:Source owner|Source pointer|Source window|Source execution path|Source slots|Source literal"
    r"|所属模板|所属槽位|正文模板发布组|Parent slot|Parent template"
    r"|Template members|Template owners|Template slot sources"
    r"|Review stage lineage|Review execution lineage|Legacy translation archive)\s*[:：]",
    re.IGNORECASE,
)
_CONTEXT_IDENTITY_METADATA_RE = re.compile(
    r"^\s*(?:Template members|Template owners|Template slot sources|所属模板|正文模板发布组"
    r"|Review stage lineage|Review execution lineage|Legacy translation archive)\s*[:：]",
    re.IGNORECASE,
)
_TRANSLATOR_CONTEXT_HEADER_RE = re.compile(
    r"^\s*(?:例句|完整句子|上文|下文|包含叶子|包含槽位|所属模板|所属槽位)\s*[:：]",
    re.IGNORECASE,
)

def _matching_brace(text: str, opening: int) -> int | None:
    """Return the closing brace for a balanced choice, if one exists.

    Context expressions can contain choices nested inside other choices.  A
    small scanner is preferable to a final ``re.sub`` here: a regular
    expression cannot tell a top-level separator from one in a nested arm and
    can accidentally rewrite an unbalanced/damaged context.  Returning
    ``None`` for malformed input lets the caller preserve that suffix exactly.
    """

    depth = 0
    for index in range(opening, len(text)):
        character = text[index]
        if character == "{":
            depth += 1
        elif character == "}":
            depth -= 1
            if depth == 0:
                return index
            if depth < 0:
                return None
    return None


def _choice_arms(text: str) -> list[str]:
    """Split a balanced brace body at separators outside nested braces."""

    arms: list[str] = []
    start = 0
    depth = 0
    for index, character in enumerate(text):
        if character == "{":
            depth += 1
        elif character == "}":
            depth -= 1
        elif character == "|" and depth == 0:
            arms.append(text[start:index])
            start = index + 1
    arms.append(text[start:])
    return arms


@lru_cache(maxsize=65536)
def _normalize_choices(text: str) -> str:
    """Mark empty arms in balanced choices without touching other text.

    Nested choices are normalized from the inside out.  Non-empty arms are
    copied byte-for-byte (including intentional whitespace and markup).  A
    choice whose *all* arms are empty keeps the historical compact ``∅``
    representation; mixed choices expose each empty arm as ``∅`` so a
    translator can see the optional branches.
    """

    # Most context fragments are plain prose. Avoid allocating the scanner
    # stack when no choice delimiter is present; the scanner would copy such
    # input byte-for-byte.
    if "{" not in text and "}" not in text and "|" not in text:
        return text

    # Each frame owns the text accumulated for one open choice.  Completing a
    # nested frame appends its normalized value to the parent frame's current
    # arm, exactly where the recursive scanner used to resume.  Keeping the
    # opening offset lets malformed input fall back to the complete original
    # suffix from the outermost still-open choice.
    stack: list[tuple[int, list[str], list[str]]] = []
    output: list[str] = []
    end = 0
    for delimiter in re.finditer(r"[{}|]", text):
        index = delimiter.start()
        # Choice syntax is sparse in large source expressions. Preserve each
        # literal span verbatim without visiting its characters in Python.
        (stack[-1][2] if stack else output).append(text[end:index])
        character = delimiter.group()
        end = index + 1
        if character == "{":
            stack.append((index, [], []))
            continue

        if not stack:
            output.append(character)
            continue

        _opening, arms, arm = stack[-1]
        if character == "|":
            arms.append("".join(arm))
            arm.clear()
            continue

        arms.append("".join(arm))
        if len(arms) <= 1:
            normalized = "{" + arms[0] + "}"
        elif all(not value.strip() for value in arms):
            # Retain the existing canonical representation for a wholly empty
            # expression while eliminating ``{|}``.
            normalized = "∅"
        else:
            normalized = "{" + "|".join(
                value if value.strip() else "∅" for value in arms
            ) + "}"

        stack.pop()
        if stack:
            stack[-1][2].append(normalized)
        else:
            output.append(normalized)

    if stack:
        # Do not partially rewrite malformed input.  This is important for
        # contexts that may be inspected while a row is mid-edit.  The first
        # frame is the outermost unclosed choice, so retaining its suffix also
        # retains any nested content byte-for-byte.
        output.append(text[stack[0][0]:])
    else:
        output.append(text[end:])
    return "".join(output)


def _remove_cjk_payload(value: str) -> str:
    """Remove CJK prose while preserving tokens and structural ``【】``."""

    # ``re.sub`` scans the whole value even when it contains no CJK. A search
    # fast path is cheaper for predominantly English metadata lines.
    if _CJK_CONTENT_RE.search(value) is None:
        return value

    # Token labels are occurrence identifiers, not payload.  This includes
    # labels written in Chinese (for example ``⟦法术:01⟧``), which must remain
    # intact when a complete-sentence context is sanitized.
    pieces: list[str] = []
    end = 0
    for token in _TOKEN_RE.finditer(value):
        pieces.append(_CJK_CONTENT_RE.sub("", value[end : token.start()]))
        pieces.append(token.group(0))
        end = token.end()
    pieces.append(_CJK_CONTENT_RE.sub("", value[end:]))
    return "".join(pieces)


def _clean_token_assignment(line: str) -> str:
    match = _TOKEN_ASSIGNMENT_RE.match(line)
    if match is None:
        return line

    value = match.group("value")
    # BuildingBlock provenance has a stable pointer suffix.  It is metadata,
    # not translated prose, and must survive cleanup byte-for-byte.
    pointer = re.search(r"(?P<pointer>\s+@\s+/.*)$", value)
    if pointer is None:
        cleaned = _remove_cjk_payload(value)
    else:
        cleaned = (
            _remove_cjk_payload(value[: pointer.start("pointer")])
            + pointer.group("pointer")
        )
    return match.group("prefix") + cleaned


def _clean_context_line(line: str, in_leaf_section: bool) -> str:
    # Token assignments are accepted in either section.  Restricting the
    # operation to assignments avoids touching a token embedded in a sentence,
    # while handling both legacy ``=`` leaves and new ``-> ... @ /pointer``
    # BuildingBlock provenance lines.
    if in_leaf_section or _TOKEN_ASSIGNMENT_RE.match(line):
        assignment = _TOKEN_ASSIGNMENT_RE.match(line)
        if assignment is not None:
            return _clean_token_assignment(line)
        if in_leaf_section:
            # A wrapped assignment value (or a damaged legacy line) has no
            # prefix to match, but it is still inside translator-facing
            # metadata.  Preserve token labels while removing only CJK
            # payload from the continuation.
            return _remove_cjk_payload(line)

    # Source expression is source metadata, not a translation field.  It is
    # still vulnerable to a translator pasting the current Chinese sentence
    # into the context.  Run it through the same token-aware cleanup as the
    # complete-sentence/example displays: English source text remains intact,
    # while CJK outside ``⟦...⟧`` identity markers is removed.  The userscript
    # additionally rejects such a contaminated line and falls back to the
    # row's current ``original`` source, because cleanup cannot reconstruct
    # omitted English text.
    payload = _CONTEXT_PAYLOAD_RE.match(line)
    if payload is not None:
        return payload.group("prefix") + _remove_cjk_payload(payload.group("value"))
    return line


@lru_cache(maxsize=65536)
def sanitize_context(context: str | None) -> str | None:
    """Remove accidental Chinese payload while preserving context structure.

    Token labels, arrows/separators, provenance pointers, HTML, structural
    ``【】`` markers, metadata labels, and each original line ending remain
    unchanged.  ``translation`` and ``original`` are never involved here.
    """

    if context is None:
        return None

    # ``完整句子`` and ``Source expression`` are often wrapped by the JSON/UI
    # exporter.  ``Slots``/``包含叶子`` values can wrap as well when a long
    # BuildingBlock expression is copied from the editor.  Keep the active
    # section across those continuation lines; otherwise a wrapped Chinese
    # payload would survive simply because it no longer has a label.  Known
    # provenance headers terminate a section so their values are not treated
    # as translatable source text.
    section: str | None = None
    cleaned: list[str] = []
    output: list[str] = []
    # Keep CRLF, LF, and CR separately.  ``splitlines()`` would normalize the
    # endings and create noisy JSON diffs on a later export.
    parts = re.split(r"(\r\n|\r|\n)", context)
    for index in range(0, len(parts), 2):
        line = parts[index]
        newline = parts[index + 1] if index + 1 < len(parts) else ""
        stripped = line.strip()
        if _CONTEXT_SECTION_RE.match(stripped):
            section = "assignments"
            cleaned.append(line + newline)
            continue

        payload = _CONTEXT_PAYLOAD_RE.match(line)
        if payload is not None:
            section = "payload"
            cleaned.append(
                payload.group("prefix")
                + _remove_cjk_payload(payload.group("value"))
                + newline
            )
            continue

        if _CONTEXT_METADATA_RE.match(stripped):
            section = None
            if _CONTEXT_IDENTITY_METADATA_RE.match(stripped):
                # These records and navigation labels carry exact identity.
                # Even choice normalization would alter their originals, so
                # normalize the preceding display text and keep this line raw.
                value = "".join(cleaned)
                output.append(_normalize_choices(value) if "{" in value else value)
                cleaned.clear()
                output.append(line + newline)
            else:
                cleaned.append(line + newline)
            continue

        if section == "assignments":
            # Assignment lines retain their provenance pointer verbatim.  A
            # wrapped value is still payload and must be cleaned token-aware;
            # this also handles malformed/legacy lines without leaking CJK.
            cleaned.append(_clean_context_line(line, True) + newline)
        elif section == "payload":
            cleaned.append(_remove_cjk_payload(line) + newline)
        else:
            cleaned.append(line + newline)
    # Normalize balanced choices only after payload cleanup.  Doing this with
    # the structural scanner (rather than a global regular expression) keeps
    # nested alternatives and malformed contexts intact while exposing empty
    # optional arms to translators.
    value = "".join(cleaned)
    return "".join(output) + (_normalize_choices(value) if "{" in value else value)


def sanitize_translator_context(context: str | None) -> str | None:
    """Keep the display sections that belong in a physical review row.

    ``sanitize_context`` deliberately preserves internal provenance because
    producers still need it while building the review-index sidecar.  This
    stricter boundary is used only after that metadata has served its purpose.
    Values may span lines, so continuation text is retained only while an
    allowed translator-facing section is active.
    """

    cleaned = sanitize_context(context)
    if cleaned is None:
        return None

    kept: list[str] = []
    active = False
    for line in cleaned.splitlines():
        header = _TRANSLATOR_CONTEXT_HEADER_RE.match(line)
        if header is not None:
            active = True
            kept.append(line)
            continue
        if (
            _CONTEXT_METADATA_RE.match(line)
            or _CONTEXT_PAYLOAD_RE.match(line)
            or (_CONTEXT_SECTION_RE.match(line) and not line.lstrip().startswith("包含叶子"))
        ):
            active = False
            continue
        if active:
            kept.append(line)
    return "\n".join(kept)


__all__ = ["sanitize_context", "sanitize_translator_context"]
