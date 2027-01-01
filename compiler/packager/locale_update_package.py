"""Build a localization update archive and download feed."""

import hashlib
import json
import os
import re
import shutil
import subprocess
import tempfile
from collections import Counter
from datetime import datetime, timezone
from pathlib import Path
from zipfile import ZipFile

from .io_utils import atomic_publish_dir, safe_relative
from .locale_pak import build_locale_paks


UPDATE_ARCHIVE = "SorceryFontHook-LocaleUpdate.zip"
LOCALE_FEED = "locale-update.json"
_ARCHIVE_BASE = "https://github.com/psychommuhalo/SorceryFontHook/releases/download/locale-latest"
_MAX_ARCHIVE_BYTES = 7 * 1024 * 1024 // 4


def write_locale_zip(files: dict[str, bytes], archive: Path, *, fast: bool = False) -> None:
    encoder = shutil.which("7z") or shutil.which("7zz") or shutil.which("7za")
    if not encoder and os.name == "nt":
        installed = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "7-Zip/7z.exe"
        if installed.is_file():
            encoder = str(installed)
    if not encoder:
        raise FileNotFoundError("7-Zip is required (7z, 7zz, or 7za)")

    archive = archive.resolve()
    with tempfile.TemporaryDirectory(dir=archive.parent) as temporary:
        work = Path(temporary)
        payload = work / "payload"
        for name, data in files.items():
            relative = safe_relative(name, "ZIP member")
            if relative.as_posix() != name or ":" in name:
                raise ValueError(f"invalid ZIP member: {name!r}")
            path = payload / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        staged = work / "archive.zip"
        level = "-mx=5" if fast else "-mx=9"
        subprocess.run(
            [encoder, "a", "-tzip", "-mm=Deflate", level, "-mmt=on",
             "-mtc=off", "-mcu=on", "-spd", str(staged), "--", *files],
            cwd=payload, stdout=subprocess.DEVNULL, check=True,
        )
        staged.replace(archive)


def volume_config(root: Path) -> dict:
    from .locale_compiler import _source_config

    path = root / "config/sources.json"
    return _source_config(root) if path.is_file() else {}


def archive_limit(base: int, config: dict) -> int:
    # The original archive budget covers the base game and its shared assets.
    bundled = set(config.get("containers", ()))
    return base + sum(config["volume_limits"][f"s{part}"] for part in set(config.get("volumes", ()))
                      if f"s{part}" not in bundled)


def check_volume_sizes(archive: Path, config: dict, prefix="SorceryFontHook/") -> None:
    if not config.get("split_books"):
        return
    with ZipFile(archive) as package:
        for book in config["split_books"]:
            name = f"{prefix}localization/locale-{book}.sfhpak"
            size = package.getinfo(name).compress_size
            limit = config["volume_limits"][book]
            if size > limit:
                raise ValueError(f"{name} is {size:,} compressed bytes, limit is {limit:,}")


def _read_paratranz_status(path: Path) -> dict:
    status = json.loads(path.read_bytes())
    if not isinstance(status, dict):
        raise ValueError(f"expected a ParaTranz status object: {path}")
    project_id = status.get("paratranz_project_id")
    if type(project_id) is not int or project_id <= 0:
        raise ValueError(f"invalid paratranz_project_id: {path}")
    fingerprint = status.get("paratranz_fingerprint")
    if not isinstance(fingerprint, str) or not re.fullmatch("[0-9a-f]{64}", fingerprint):
        raise ValueError(f"invalid paratranz_fingerprint: {path}")
    if "paratranz_updated_at" not in status:
        raise ValueError(f"missing paratranz_updated_at: {path}")
    updated = status["paratranz_updated_at"]
    if updated is not None:
        try:
            parsed = datetime.fromisoformat(updated)
        except (TypeError, ValueError) as error:
            raise ValueError(f"invalid paratranz_updated_at: {path}") from error
        if parsed.tzinfo is None:
            raise ValueError(f"missing timezone in paratranz_updated_at: {path}")
    progress = status.get("progress")
    if not isinstance(progress, dict):
        raise ValueError(f"invalid ParaTranz progress: {path}")
    counts = ("total", "translated", "reviewed", *(key for key in ("checked", "disputed", "hidden") if key in progress))
    for name in counts:
        count = progress.get(name)
        if type(count) is not int or count < 0 or count > progress["total"]:
            raise ValueError(f"invalid ParaTranz progress.{name}: {path}")
    percentages = ("percent", *(key for key in ("checked_percent", "reviewed_percent") if key in progress))
    for name in percentages:
        percent = progress.get(name)
        if type(percent) not in (int, float) or not 0 <= percent <= 100:
            raise ValueError(f"invalid ParaTranz progress.{name}: {path}")
    return status


def localization_files(compiled, *, split_books=()) -> dict[str, bytes]:
    paks = build_locale_paks({
        **compiled.members,
        "ui-strings.tsv": compiled.ui_strings_tsv,
        "font-coverage.txt": compiled.font_coverage_txt,
    }, split_books=split_books)
    for book in split_books:
        name = f"locale-{book}.sfhpak"
        if name not in paks:
            raise ValueError(f"missing localization for {book}")
    return {f"localization/{name}": data for name, data in paks.items()}


def update_manifest(files, version=None, meta=None):
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    generated = datetime.fromtimestamp(int(epoch), timezone.utc) if epoch else datetime.now(timezone.utc)
    manifest = {
        "version": version or generated.strftime("locale-%Y%m%d-%H%M"),
        "generated_at": generated.isoformat(timespec="seconds"),
        "file_count": len(files),
        "paths": sorted(files),
    }
    if meta:
        manifest.update((key, meta[key]) for key in ("paratranz_fingerprint", "paratranz_updated_at"))
    return manifest


def package_locale_update(
    project_root: Path,
    output_dir: Path,
    *,
    fast: bool = False,
    version: str | None = None,
    paratranz_status_json: Path | None = None,
    archive_base_url: str | None = None,
    source_root: Path | None = None,
    utf8_root: Path | None = None,
) -> dict:
    from compiler.packager.locale_compiler import compile_locale

    root = project_root.resolve(strict=True)
    output = output_dir.resolve()
    source_root = source_root or root / "localization/source"
    utf8_root = utf8_root or root / "utf8"
    meta = _read_paratranz_status(paratranz_status_json) if paratranz_status_json is not None else {}
    config = volume_config(root)
    compiled = compile_locale(root, source_root, utf8_root)
    qa = getattr(compiled, "qa_report", {"issues": []})
    summary = Counter(item["kind"] for item in qa["issues"])
    charset = root / "config/font-shared/7000+symbols.txt"
    if charset.is_file():
        uncovered = set(compiled.font_coverage_txt.decode().strip()) - set(charset.read_text(encoding="utf-8-sig"))
        qa["outside_charset"] = "".join(sorted(ch for ch in uncovered if not ch.isspace()))
    files = localization_files(compiled, split_books=config.get("split_books", ()))
    for path in (root / "mods/textures/zh").glob("*"):
        if path.is_file() and path.suffix in {".png", ".ktx"}:
            files[f"localization/textures/{path.name}"] = path.read_bytes()

    manifest = update_manifest(files, version, meta)
    files["update.manifest.json"] = (json.dumps(manifest, ensure_ascii=False) + "\n").encode("utf-8")

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f".{output.name}.stage-", dir=output.parent) as temporary:
        staged = Path(temporary) / "publish"
        staged.mkdir()
        archive = staged / UPDATE_ARCHIVE
        write_locale_zip(files, archive, fast=fast)
        check_volume_sizes(archive, config, prefix="")
        with ZipFile(archive) as package:
            names = package.namelist()
            if len(names) != len(files) or set(names) != files.keys():
                raise ValueError(f"unexpected ZIP members in {archive.name}")
        size = archive.stat().st_size
        limit = archive_limit(_MAX_ARCHIVE_BYTES, config)
        if size > limit:
            raise ValueError(f"{archive.name} is {size} bytes, limit is {limit}")
        with archive.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest().upper()
        feed = {
            "schema": "sorcery-locale-update-feed/v1",
            "pak_format": "ast-tsv-v2",
            "version": manifest["version"],
            "published_at": manifest["generated_at"].replace("+00:00", "Z"),
            **{key: meta.get(key) for key in (
                "paratranz_project_id", "paratranz_fingerprint", "paratranz_updated_at", "progress",
            )},
            "archive": {
                "filename": archive.name,
                "url": f"{(archive_base_url or _ARCHIVE_BASE).rstrip('/')}/{archive.name}",
                "size": size,
                "sha256": digest,
            },
            "notes": "ParaTranz 自动同步更新" if meta else "本地译文构建",
        }
        (staged / LOCALE_FEED).write_bytes((json.dumps(feed, ensure_ascii=False) + "\n").encode("utf-8"))
        (staged / "qa-report.json").write_text(json.dumps(qa, ensure_ascii=False, indent=2), encoding="utf-8")
        atomic_publish_dir(staged, output)
    return {
        "status": "ok",
        "output_dir": str(output),
        "locale_update": str(output / UPDATE_ARCHIVE),
        "feed": str(output / LOCALE_FEED),
        "qa_summary": dict(summary),
        "payload": {"status": "verified", "replacements": sum("/" in key for key in compiled.members), "format": "SFHPAK01"},
    }
