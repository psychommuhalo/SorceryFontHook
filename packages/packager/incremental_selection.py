"""Select incremental localization tasks and publish their staged outputs."""

from __future__ import annotations

import os
import shutil
import stat
import tempfile
import uuid
from pathlib import Path, PurePosixPath
from typing import Iterable, Mapping


_BRANCH_FLUSH_INVENTORY = "body-branch-flush-v1-inventory.json"
_CHANGED_PATH_CATEGORIES = (
    "python-only",
    "native-source",
    "native-header",
    "release-assets",
)
_CHANGED_PATH_TARGETS = {
    "python-only": "python-localization",
    "native-source": "native-tests",
    "native-header": "native-tests",
    "release-assets": "release-assets",
}
_NATIVE_SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx"}
_NATIVE_HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx", ".inl"}


def _incremental_path_parts(path: str) -> tuple[str, str]:
    """Return a normalized path and its path below the authoritative locale root."""

    normalized = PurePosixPath(path).as_posix()
    prefix = "localization/"
    if normalized.casefold().startswith(prefix):
        # The CLI accepts paths as they appear in a checkout.  The authoritative
        # Localization tree lives beside that checkout, so strip that one
        # conventional directory component for registry matching.
        relative = normalized[len(prefix) :]
    else:
        relative = normalized
    return normalized, relative


def _registry_translation_documents(registry: dict) -> dict[str, tuple[str, ...]]:
    """Map translation-file paths to registry document ids.

    Registry rows are occurrence-addressed; a document can therefore own more
    than one translation file while a file can contribute rows to multiple
    documents.  Keep all owners and let task selection deduplicate them.
    """

    owners: dict[str, set[str]] = {}
    for field in ("entries", "template_owned", "shadowed_entries"):
        rows = registry.get(field, ())
        if not isinstance(rows, list):
            continue
        for row in rows:
            if not isinstance(row, dict):
                continue
            relative = row.get("translation_file")
            document = row.get("document")
            if isinstance(relative, str) and isinstance(document, str):
                owners.setdefault(PurePosixPath(relative).as_posix(), set()).add(document)
    return {
        relative: tuple(sorted(documents))
        for relative, documents in sorted(owners.items())
    }


def _select_incremental_tasks(
    changed_paths: Iterable[str | os.PathLike[str]],
    registry: dict,
) -> dict[str, object]:
    """Select existing localization graph nodes for a set of changed paths.

    This selector intentionally knows nothing about native test or release
    commands.  A path is executable here only when it is a Python source file
    or an authoritative ``Localization/<translation>.json`` member.  Anything
    else is reported as ``external-target-required`` by the caller instead of
    silently widening to the regular full build.
    """

    policy = changed_path_policy(changed_paths)
    paths = tuple(policy["paths"])
    if not paths:
        raise ValueError("incremental build requires at least one changed path")
    owners = _registry_translation_documents(registry)
    translation_paths = {
        PurePosixPath(value).as_posix()
        for value in registry.get("translation_paths", ())
        if isinstance(value, str)
    }
    selected_documents: set[str] = set()
    global_python = False
    global_structure = False
    unsupported: list[str] = []
    for path in paths:
        normalized, locale_relative = _incremental_path_parts(path)
        if PurePosixPath(normalized).suffix.casefold() == ".py":
            global_python = True
            continue
        # Source documents, template inputs, the frozen branch inventory, and
        # the generated registry are localization graph inputs rather than
        # native/release targets.  A change to any of them invalidates the
        # structural graph; select its existing aggregate nodes below instead
        # of pretending that a document-local task can refresh every layout.
        normalized_folded = normalized.casefold()
        if (
            normalized_folded == "config/paratranz-registry.json"
            or normalized_folded == "localization/source"
            or normalized_folded.startswith("localization/source/")
            or normalized_folded == f"localization/{_BRANCH_FLUSH_INVENTORY}".casefold()
            or normalized_folded == "utf8/模版句"
            or normalized_folded.startswith("utf8/模版句/")
        ):
            global_structure = True
            continue
        # Only files under the conventional authoritative Localization root are
        # accepted as Python localization inputs.  Do not classify arbitrary
        # JSON/data paths as executable localization tasks.
        if normalized.casefold().startswith("localization/"):
            locale_relative = PurePosixPath(locale_relative).as_posix()
            if locale_relative not in translation_paths:
                unsupported.append(path)
                continue
            selected_documents.update(owners.get(locale_relative, ()))
            continue
        unsupported.append(path)
    if unsupported:
        raise ValueError(
            "external-target-required: " + ", ".join(sorted(unsupported))
        )
    if not global_python and not global_structure and not selected_documents:
        raise ValueError("external-target-required: changed path is not mapped to a localization document")

    documents = registry.get("documents", ())
    all_document_ids = tuple(
        sorted(
            item["id"]
            for item in documents
            if isinstance(item, dict) and isinstance(item.get("id"), str)
        )
    )
    if global_python or global_structure:
        selected_documents.update(all_document_ids)
    selected_documents.intersection_update(all_document_ids)
    localization = ["translation-export"]
    localization.extend(f"locale:{document}" for document in sorted(selected_documents))
    # Aggregate nodes depend on every locale document.
    global_nodes = global_python or global_structure
    if global_nodes:
        localization.append("template-artifacts")
        localization.append("coverage-report")
        if registry.get("schema") == "sorcery-localization-import-manifest/v3":
            localization.append("export-reports")

    localization.append("localization-charset")
    return {
        "paths": paths,
        "policy": policy,
        "targets": ("python-localization",),
        "global": global_nodes,
        "documents": tuple(sorted(selected_documents)),
        "localization": tuple(localization),
    }


def _select_auto_incremental_tasks(
    registry: Mapping[str, object],
    *,
    global_structure: bool,
) -> dict[str, object]:
    """Select the graph for a path-less incremental build.

    There is no reliable changed-path signal for a developer invocation that
    simply runs ``build``.  The graph therefore visits each existing document
    task independently; ``ContentAddressedCache.run`` then turns each visit
    into a hit or miss.  This is deliberately not ``run_all``: a miss rebuilds
    only that document, while the aggregate template graph
    is added only when the caller has established that structural preparation
    is required (normally the first build or a missing aggregate baseline).
    """

    documents = registry.get("documents", ())
    all_document_ids = tuple(
        sorted(
            item["id"]
            for item in documents
            if isinstance(item, Mapping) and isinstance(item.get("id"), str)
        )
    )
    localization = ["translation-export"]
    localization.extend(f"locale:{document}" for document in all_document_ids)
    if global_structure:
        localization.extend(("template-artifacts", "coverage-report"))
        if registry.get("schema") == "sorcery-localization-import-manifest/v3":
            localization.append("export-reports")

    localization.append("localization-charset")
    return {
        "paths": (),
        "policy": {
            "mode": "cache-miss",
            "reason": "automatic incremental selection",
        },
        "targets": ("python-localization",),
        "global": global_structure,
        "documents": all_document_ids,
        "localization": tuple(localization),
    }


def changed_path_policy(changed_paths: Iterable[str | os.PathLike[str]]) -> dict[str, object]:
    """Classify repository-relative paths and return the narrow validation targets.

    This is a pure helper: it performs no filesystem access and is deliberately
    not consulted by :func:`build` or :func:`package`.  Paths are normalized to
    slash-separated, repository-relative form, duplicate entries are removed,
    and the returned target tuple is the minimal deterministic set needed to
    validate the changed categories.

    Unknown extensions are treated as release assets conservatively because
    configuration, scripts, and data files can affect the shipped package.
    Absolute paths and traversal components are rejected rather than resolved
    against the current working directory.
    """

    normalized: set[str] = set()
    for value in changed_paths:
        raw = os.fspath(value)
        if not isinstance(raw, str):
            raise TypeError("changed paths must be path-like strings")
        candidate = raw.replace("\\", "/")
        # Permit one conventional relative prefix, but do not normalize away
        # repeated prefixes or malformed components.  ``PurePosixPath``
        # collapses empty and dot components, so validate the raw slash
        # components before constructing it.
        if candidate.startswith("./"):
            candidate = candidate[2:]
        components = candidate.split("/")
        if (
            not candidate
            or not components
            or any(part in ("", ".", "..") for part in components)
            or any(":" in part for part in components)
        ):
            raise ValueError(f"changed path must be repository-relative: {raw!r}")
        path = PurePosixPath(candidate)
        if not path.parts or path.is_absolute():
            raise ValueError(f"changed path must be repository-relative: {raw!r}")
        normalized.add(path.as_posix())

    categories: dict[str, list[str]] = {name: [] for name in _CHANGED_PATH_CATEGORIES}
    for relative in sorted(normalized):
        path = PurePosixPath(relative)
        suffix = path.suffix.lower()
        if suffix == ".py":
            category = "python-only"
        elif suffix in _NATIVE_SOURCE_SUFFIXES:
            category = "native-source"
        elif suffix in _NATIVE_HEADER_SUFFIXES:
            category = "native-header"
        else:
            category = "release-assets"
        categories[category].append(relative)

    target_names: list[str] = []
    for category in _CHANGED_PATH_CATEGORIES:
        target = _CHANGED_PATH_TARGETS[category]
        if categories[category] and target not in target_names:
            target_names.append(target)
    return {
        "paths": tuple(sorted(normalized)),
        "categories": {name: tuple(categories[name]) for name in _CHANGED_PATH_CATEGORIES},
        "targets": tuple(target_names),
    }


def _auto_incremental_needs_global(
    localization_output: Path,
    registry: Mapping[str, object],
) -> bool:
    """Return whether automatic mode needs to establish a global baseline.

    This is intentionally a small output-presence check, not a source
    snapshot or freshness gate.  Once the baseline exists, document tasks can
    use their normal cache keys independently.  Missing aggregate artifacts
    are the one case where a path-less build must prepare the global graph so
    a first build remains usable.
    """

    required = (
        localization_output / "paratranz-registry.json",
        localization_output / "coverage.json",
        localization_output / "characters.txt",
    )
    if any(not path.is_file() for path in required):
        return True
    if registry.get("schema") == "sorcery-localization-import-manifest/v3":
        # A v3 baseline is usable only when all artifacts emitted by the
        # aggregate template/export pass are present.  Checking presence here
        # is a bootstrap check, not a freshness gate: content changes still
        # flow through the normal task keys.  Without these files an automatic
        # invocation could treat a partial directory as complete and never
        # schedule the missing reports/layouts again.
        aggregate_artifacts = (
            localization_output / "coverage.txt",
            localization_output / "runtime-layouts.json",
            localization_output / ".template-artifacts-result.json",
            localization_output / "reports" / "templates.json",
            localization_output / "reports" / "templates.txt",
        )
        if any(not path.is_file() for path in aggregate_artifacts):
            return True
    return False


def _is_reparse_point(path: Path) -> bool:
    metadata = os.lstat(path)
    return stat.S_ISLNK(metadata.st_mode) or bool(
        getattr(metadata, "st_file_attributes", 0) & 0x400
    )


def _files_are_identical(left: Path, right: Path) -> bool:
    """Compare regular-file bytes directly, without introducing a hash pass."""

    if left.stat().st_size != right.stat().st_size:
        return False
    with left.open("rb") as left_stream, right.open("rb") as right_stream:
        while True:
            left_chunk = left_stream.read(1024 * 1024)
            right_chunk = right_stream.read(len(left_chunk))
            if left_chunk != right_chunk:
                return False
            if not left_chunk:
                return True


def _publish_directories(pairs: Iterable[tuple[Path, Path]]) -> None:
    """Promote a complete staged build, restoring every old directory on error."""
    prepared = tuple((Path(staged), Path(output).resolve(strict=False)) for staged, output in pairs)
    if not prepared or len({output for _, output in prepared}) != len(prepared):
        raise ValueError("staged publish destinations must be unique")
    backups: list[tuple[Path, Path]] = []
    published: list[tuple[Path, Path]] = []
    try:
        for staged, output in prepared:
            if not staged.is_dir():
                raise ValueError(f"staged output is missing: {staged}")
            output.parent.mkdir(parents=True, exist_ok=True)
            if output.exists() and not output.is_dir():
                raise ValueError(f"build output is not a directory: {output}")
            if output.exists():
                backup = output.with_name(f".{output.name}.{uuid.uuid4().hex}.previous")
                os.replace(output, backup)
                backups.append((output, backup))
            os.replace(staged, output)
            published.append((staged, output))
    except BaseException:
        for _, output in reversed(published):
            if output.exists():
                shutil.rmtree(output, ignore_errors=True)
        for output, backup in reversed(backups):
            if backup.exists() and not output.exists():
                os.replace(backup, output)
        raise
    else:
        for _, backup in backups:
            if backup.exists():
                shutil.rmtree(backup)


def _replace_package_directory(staged: Path, output: Path) -> None:
    """Publish a package directory, retaining the previous package until promotion."""
    output = output.resolve(strict=False)
    if output.exists() and not output.is_dir():
        raise ValueError(f"package output is not a directory: {output}")
    backup = output.with_name(f".{output.name}.previous")
    if backup.exists():
        raise ValueError(f"package backup path already exists: {backup}")
    if output.exists():
        os.replace(output, backup)
    try:
        os.replace(staged, output)
    except BaseException:
        if backup.exists() and not output.exists():
            os.replace(backup, output)
        raise
    else:
        if backup.exists():
            shutil.rmtree(backup)


def _publish_incremental_overlays(
    pairs: Iterable[tuple[Path, Path]],
) -> None:
    """Commit staged incremental files with rollback on the first failure.

    Incremental builds must retain the untouched files in the existing output
    roots, so replacing an entire directory would both be unnecessarily costly
    and disturb their timestamps.  We therefore prepare every selected task in
    an isolated overlay, validate the complete destination set, and then swap
    files one by one while retaining sibling backups until the transaction
    succeeds.  A failure restores every destination that was already swapped.
    """

    overlays = tuple((Path(source), Path(destination)) for source, destination in pairs)
    if not overlays:
        raise ValueError("incremental publish requires at least one overlay")
    publications: list[tuple[Path, Path]] = []
    seen_destinations: set[Path] = set()
    for source_root, destination_root in overlays:
        if not source_root.is_dir():
            raise ValueError(f"incremental staged output is missing: {source_root}")
        if destination_root.exists() and not destination_root.is_dir():
            raise ValueError(f"incremental output root is not a directory: {destination_root}")
        for source in sorted(
            (entry for entry in source_root.rglob("*") if entry.is_file()),
            key=lambda entry: entry.relative_to(source_root).as_posix(),
        ):
            relative = source.relative_to(source_root)
            destination = destination_root.joinpath(*relative.parts)
            if destination in seen_destinations:
                raise ValueError(f"incremental staged outputs overlap: {destination}")
            seen_destinations.add(destination)
            publications.append((source, destination))

    # Validate all destination parent chains before the first write.  This
    # catches an existing junction/symlink and avoids a partial commit for the
    # common unsafe-path failures.
    for _, destination in publications:
        parent = destination.parent
        while True:
            if parent.exists() and _is_reparse_point(parent):
                raise ValueError(f"incremental output destination is a reparse point: {parent}")
            if parent == parent.parent:
                break
            parent = parent.parent
        if destination.exists():
            if _is_reparse_point(destination):
                raise ValueError(f"incremental output destination is a reparse point: {destination}")
            if not destination.is_file():
                raise ValueError(f"incremental output destination is not a file: {destination}")

    swapped: list[tuple[Path, Path | None]] = []
    current: tuple[Path, Path | None] | None = None
    try:
        for source, destination in publications:
            destination.parent.mkdir(parents=True, exist_ok=True)
            if _is_reparse_point(destination.parent):
                raise ValueError(
                    f"incremental output destination is a reparse point: {destination.parent}"
                )
            backup: Path | None = None
            if destination.exists():
                if _is_reparse_point(destination):
                    raise ValueError(
                        f"incremental output destination is a reparse point: {destination}"
                    )
                # A cache hit can still materialize an overlay whose bytes are
                # already present in the developer output.  Leave that file
                # in place so its mtime (and any other filesystem metadata)
                # remains untouched, and avoid creating a needless backup.
                if _files_are_identical(source, destination):
                    continue
                backup = destination.with_name(
                    f".{destination.name}.{uuid.uuid4().hex}.previous"
                )
                os.replace(destination, backup)
            current = (destination, backup)
            descriptor, temporary_name = tempfile.mkstemp(
                prefix=f".{destination.name}.", suffix=".tmp", dir=destination.parent
            )
            os.close(descriptor)
            try:
                shutil.copy2(source, temporary_name)
                os.replace(temporary_name, destination)
            except BaseException:
                try:
                    os.unlink(temporary_name)
                except FileNotFoundError:
                    pass
                if backup is not None and backup.exists() and not destination.exists():
                    os.replace(backup, destination)
                current = None
                raise
            swapped.append((destination, backup))
            current = None
    except BaseException:
        if current is not None:
            destination, backup = current
            if destination.exists():
                try:
                    destination.unlink()
                except IsADirectoryError:
                    shutil.rmtree(destination, ignore_errors=True)
            if backup is not None and backup.exists() and not destination.exists():
                os.replace(backup, destination)
        for destination, backup in reversed(swapped):
            if destination.exists():
                try:
                    destination.unlink()
                except IsADirectoryError:
                    shutil.rmtree(destination, ignore_errors=True)
            if backup is not None and backup.exists() and not destination.exists():
                os.replace(backup, destination)
        raise
    else:
        for _, backup in swapped:
            if backup is not None and backup.exists():
                backup.unlink()
