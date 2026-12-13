"""Persist the exact source topology and template bindings used by locale builds."""

from __future__ import annotations

import hashlib
import json
import marshal
import os
import tempfile
import zlib
from dataclasses import dataclass, fields
from pathlib import Path

from .core import TranslationSnapshot
from .structured_templates import SlotSpec, TemplateSpec
from .template_contracts import _BODY_ROOT_SUFFIXES


_FORMAT = b"SFHSG04\n"
_TOPOLOGY_MODULES = (
    "apply.py", "ast_schema.py", "branch_flush.py", "build_graph.py", "core.py",
    "document_render.py", "fixed_template_projection.py", "locale_update_package.py",
    "primitives.py", "registry_v3.py", "release_inputs.py", "review_only.py", "source_graph.py",
    "source_order.py", "source_window_ir.py", "story_io.py", "story_routes.py",
    "structured_templates.py", "template_contracts.py",
)
_SPEC_FIELDS = tuple(field.name for field in fields(TemplateSpec))
_SLOT_FIELDS = tuple(field.name for field in fields(SlotSpec))
_SPEC_TUPLES = ("child_layout_ids", "source_slot_indices")
_BINDING_LABELS = {"source owner", "source pointer", "source window", "source execution path"}


def input_key(source: dict, registry: bytes, *, preview_templates: bool) -> bytes:
    """Identify the source tree, frozen inventory, registry and compiler topology."""
    digest = hashlib.sha256(_FORMAT)
    digest.update(json.dumps(source, sort_keys=True).encode("utf-8"))
    digest.update(bytes((preview_templates,)))
    digest.update(hashlib.sha256(registry).digest())
    for name in _TOPOLOGY_MODULES:
        digest.update(hashlib.sha256(Path(__file__).with_name(name).read_bytes()).digest())
    return digest.digest()


def binding_context(context: str | None) -> tuple[str, ...]:
    return tuple(
        line for line in (context or "").splitlines()
        if line.startswith("Template slot sources:")
        or line.partition(":")[0].strip().casefold() in _BINDING_LABELS and ":" in line
    )


def snapshot_key(snapshot: TranslationSnapshot) -> str:
    """Ignore translated text, stages and editorial context in the topology key."""
    records = [
        (*row.exact_identity, binding_context(row.context))
        if row.key.endswith(_BODY_ROOT_SUFFIXES) else row.exact_identity
        for row in snapshot.rows
    ]
    return hashlib.sha256(json.dumps(
        (snapshot.relative_paths, records), ensure_ascii=False, separators=(",", ":"),
    ).encode("utf-8")).hexdigest()


def _encode_spec(spec: TemplateSpec) -> list:
    values = [getattr(spec, name) for name in _SPEC_FIELDS]
    values[_SPEC_FIELDS.index("slots")] = [
        [getattr(slot, name) for name in _SLOT_FIELDS] for slot in spec.slots
    ]
    return values


def _decode_spec(values: list) -> TemplateSpec:
    spec = dict(zip(_SPEC_FIELDS, values, strict=True))
    spec["slots"] = tuple(SlotSpec(*slot) for slot in spec["slots"])
    for name in _SPEC_TUPLES:
        spec[name] = tuple(spec[name])
    return TemplateSpec(**spec)


@dataclass(frozen=True)
class SourceGraph:
    snapshot: str
    base_registry: dict
    registry: dict
    registry_sha256: str
    discovery: dict
    source_index: dict
    contexts: dict
    migrated_rows: dict
    render_sources: dict

    @classmethod
    def load(cls, path: Path, key: bytes) -> SourceGraph | None:
        header = _FORMAT + key
        try:
            with path.open("rb") as stream:
                if stream.read(len(header)) != header:
                    return None
                data = marshal.loads(zlib.decompress(stream.read()))
            return cls(
                data["snapshot"], data["base_registry"],
                data["registry"], data["registry_sha256"],
                {route: (document, tuple(_decode_spec(spec) for spec in specs))
                 for route, (document, specs) in data["discovery"].items()},
                data["source_index"], data["contexts"], data["migrated_rows"], data["render_sources"],
            )
        except (OSError, EOFError, ValueError, KeyError, TypeError, zlib.error):
            return None

    def write(self, path: Path, key: bytes) -> None:
        # Keep the input registry's synthetic identities independent of the
        # rebuilt registry, which can discover additional publication entries.
        data = {
            "snapshot": self.snapshot,
            "base_registry": self.base_registry,
            "registry": self.registry,
            "registry_sha256": self.registry_sha256,
            "discovery": {route: (document, [_encode_spec(spec) for spec in specs])
                          for route, (document, specs) in self.discovery.items()},
            "source_index": self.source_index,
            "contexts": self.contexts,
            "migrated_rows": self.migrated_rows,
            "render_sources": self.render_sources,
        }
        encoded = marshal.dumps(data)
        path.parent.mkdir(parents=True, exist_ok=True)
        stream = tempfile.NamedTemporaryFile(dir=path.parent, prefix=".source-graph-", delete=False)
        temporary = Path(stream.name)
        try:
            with stream:
                stream.write(_FORMAT + key)
                stream.write(zlib.compress(encoded, level=6))
            os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)
