"""CPU-parallel template discovery, merged in the supplied physical route order."""
from __future__ import annotations

import multiprocessing
import re
from collections.abc import Sequence
from concurrent.futures import ProcessPoolExecutor

from packages.packager.primitives import ImportValidationError, canonical_pointer


def _discover_route(job):
    from packages.packager.structured_templates import discover_templates

    relative, document_id, document = job
    discovered = discover_templates(relative, document_id, document)
    priority = _discover_priority_candidates(document) if "/FightScenes/" in relative else ()
    return relative, discovered, priority


def discover_template_routes(jobs: Sequence[tuple[str, str, object]], *, workers: int = 8):
    if isinstance(workers, bool) or not isinstance(workers, int) or workers < 1:
        raise ImportValidationError("workers must be a positive integer")
    jobs = tuple(jobs)
    # A small route batch costs less than a fresh Windows interpreter pool.
    if workers == 1 or len(jobs) < 8:
        return tuple(_discover_route(job) for job in jobs)
    with ProcessPoolExecutor(max_workers=min(workers, 8, len(jobs)),
                             mp_context=multiprocessing.get_context("spawn")) as executor:
        return tuple(executor.map(_discover_route, jobs, chunksize=1))

_PRIORITY_DYNAMIC_KEYS = frozenset(
    ("tag", "cycle", "sequence", "condition", "random")
)


_PRIORITY_TERM = re.compile(r"\b(its|his|her|your|the|a|an|of)\b", re.IGNORECASE)


def _discover_priority_candidates(
    document: object,
) -> tuple[tuple[str, int, tuple[str, ...]], ...]:
    if not isinstance(document, dict) or "situationContent" not in document:
        return ()
    found: list[tuple[str, int, tuple[str, ...]]] = []

    def walk(value: object, path: tuple[str | int, ...]) -> None:
        if isinstance(value, list):
            dynamic_keys = tuple(
                key
                for child in value
                if isinstance(child, dict)
                for key in child
                if key in _PRIORITY_DYNAMIC_KEYS
            )
            direct_concat = bool(dynamic_keys) and all(
                isinstance(child, str)
                or (
                    isinstance(child, dict)
                    and any(key in _PRIORITY_DYNAMIC_KEYS for key in child)
                )
                for child in value
            )
            strings = tuple(child for child in value if isinstance(child, str))
            glue = " ".join(strings)
            if (
                direct_concat
                and any(strings)
                and any(re.search(r"[A-Za-z]", item) for item in strings)
                and len(dynamic_keys) >= 2
            ):
                matched = tuple(
                    sorted(
                        {
                            match.group(1).lower()
                            for match in _PRIORITY_TERM.finditer(glue)
                        }
                    )
                )
                if matched:
                    found.append((canonical_pointer(path), len(dynamic_keys), matched))
            for index, child in enumerate(value):
                if isinstance(child, (list, dict)):
                    walk(child, (*path, index))
            return
        if isinstance(value, dict):
            for key, child in value.items():
                if isinstance(child, (list, dict)):
                    walk(child, (*path, key))

    walk(document["situationContent"], ("situationContent",))
    return tuple(found)
