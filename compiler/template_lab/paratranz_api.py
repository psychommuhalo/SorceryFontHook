from __future__ import annotations

import argparse
import gzip
import hashlib
import http.client
import json
import os
import shutil
import ssl
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from http.client import HTTPException
from io import BytesIO
from pathlib import Path, PurePosixPath, PureWindowsPath
from urllib.error import HTTPError, URLError
from urllib.parse import urlsplit
from urllib.request import Request, build_opener
from uuid import uuid4
from zipfile import BadZipFile, ZipFile

from compiler.packager.io_utils import _ROW_FIELDS, _shard_info, _validate_row, atomic_publish_dir


API_ROOT = "https://paratranz.cn/api"
DEFAULT_MAX_BYTES = 19_000_000
_RETRY_STATUS = {429, 502, 503, 504}
_COUNTS = ("total", "translated", "reviewed", "disputed")
_OPTIONAL_COUNTS = ("hidden", "checked")


class ParaTranzError(ValueError):
    pass


class ParaTranzClient:
    def __init__(self, *, token_env="PARATRANZ_TOKEN", opener=None, api_root=API_ROOT,
                 timeout=15, retries=3, sleep=time.sleep):
        if api_root != API_ROOT and opener is None:
            raise ValueError("a custom API root requires an injected opener")
        token = os.environ.get(token_env, "").strip()
        if token[:7].lower() == "bearer ":
            token = token[7:].strip()
        if not token or not token.isascii() or any(ord(char) <= 32 or ord(char) == 127 for char in token):
            raise ParaTranzError("missing or invalid ParaTranz token in the selected environment variable")
        self._authorization = f"Bearer {token}"
        self._use_default_opener = opener is None
        self._opener = opener if opener is not None else build_opener()
        self._api_root = api_root.rstrip("/")
        self._parsed_root = urlsplit(self._api_root)
        self._tls_local = threading.local()
        self._ssl_context = ssl.create_default_context() if self._use_default_opener else None
        self._timeout = timeout
        self._retries = retries
        self._sleep = sleep

    def _keepalive_read(self, url: str, method: str, headers: dict[str, str],
                        body: bytes | None, label: str, *, missing=False, deadline=None) -> bytes | None:
        parsed = urlsplit(url)
        if parsed.scheme != "https" or parsed.netloc != self._parsed_root.netloc:
            return None
        target = parsed.path + (f"?{parsed.query}" if parsed.query else "")
        req_headers = {**headers, "Accept-Encoding": "gzip", "Connection": "keep-alive"}
        for attempt in range(self._retries + 1):
            timeout = self._timeout if deadline is None else min(self._timeout, deadline - time.monotonic())
            if timeout <= 0:
                raise ParaTranzError(f"{label}: timed out")
            conn = getattr(self._tls_local, "conn", None)
            reused = conn is not None
            try:
                if conn is None:
                    conn = http.client.HTTPSConnection(
                        parsed.hostname, parsed.port or 443,
                        timeout=timeout, context=self._ssl_context,
                    )
                    self._tls_local.conn = conn
                else:
                    if conn.sock is not None:
                        conn.sock.settimeout(timeout)
                    conn.timeout = timeout
                conn.request(method, target, body=body, headers=req_headers)
                response = conn.getresponse()
                status = response.status
                raw = response.read()
                encoding = (response.getheader("Content-Encoding") or "").lower()
                location = response.getheader("Location")
                if status in (301, 302, 303, 307, 308) and location:
                    # Fall back to urllib for redirects without forwarding Authorization.
                    return None
                if status == 404 and missing:
                    return None
                if 200 <= status < 300:
                    return gzip.decompress(raw) if encoding == "gzip" else raw
                if status not in _RETRY_STATUS or attempt == self._retries:
                    raise ParaTranzError(f"{label}: HTTP {status}") from None
            except (http.client.RemoteDisconnected, http.client.BadStatusLine, ConnectionResetError, BrokenPipeError):
                try:
                    if conn is not None:
                        conn.close()
                except OSError:
                    pass
                self._tls_local.conn = None
                if reused and attempt < self._retries:
                    continue
                if attempt == self._retries:
                    raise ParaTranzError(f"{label}: network request failed") from None
            except (URLError, OSError, HTTPException):
                try:
                    if conn is not None:
                        conn.close()
                except OSError:
                    pass
                self._tls_local.conn = None
                raise ParaTranzError(f"{label}: network request failed") from None
            delay = 2 ** attempt
            if deadline is not None:
                delay = min(delay, max(0, deadline - time.monotonic()))
            self._sleep(delay)
        raise ParaTranzError(f"{label}: network request failed")

    def _read(self, request: Request, label: str, *, missing=False, deadline=None) -> bytes | None:
        for attempt in range(self._retries + 1):
            timeout = self._timeout if deadline is None else min(self._timeout, deadline - time.monotonic())
            if timeout <= 0:
                raise ParaTranzError(f"{label}: timed out")
            try:
                with self._opener.open(request, timeout=timeout) as response:
                    raw = response.read()
                    headers = getattr(response, "headers", None)
                    encoding = (headers.get("Content-Encoding", "") if headers is not None else "").lower()
                    return gzip.decompress(raw) if encoding == "gzip" else raw
            except HTTPError as exc:
                status = exc.code
                exc.close()
                if status == 404 and missing:
                    return None
                if status not in _RETRY_STATUS or attempt == self._retries:
                    raise ParaTranzError(f"{label}: HTTP {status}") from None
            except (URLError, OSError, HTTPException):
                raise ParaTranzError(f"{label}: network request failed") from None
            delay = 2 ** attempt
            if deadline is not None:
                delay = min(delay, max(0, deadline - time.monotonic()))
            self._sleep(delay)

    def request(self, path, *, method="GET", body=None, content_type=None, missing=False, deadline=None):
        if (not path.startswith("/") or path.startswith("//")
                or any(char in path for char in "\\#\r\n\t")):
            raise ParaTranzError("invalid ParaTranz API path")
        url = self._api_root + path
        if self._use_default_opener and self._parsed_root.scheme == "https" and not missing:
            headers = {"Authorization": self._authorization}
            if content_type:
                headers["Content-Type"] = content_type
            fast = self._keepalive_read(url, method, headers, body, f"{method} {path}", missing=missing, deadline=deadline)
            if fast is not None:
                return fast
        request = Request(url, data=body, method=method)
        # urllib does not forward unredirected headers to the download host.
        request.add_unredirected_header("Authorization", self._authorization)
        if self._use_default_opener:
            request.add_header("Accept-Encoding", "gzip")
        if content_type:
            request.add_header("Content-Type", content_type)
        return self._read(request, f"{method} {path}", missing=missing, deadline=deadline)

    def get(self, path, *, missing=False, deadline=None):
        data = self.request(path, missing=missing, deadline=deadline)
        return _decode_json(data, f"GET {path}") if data is not None else None

    def feed(self, location: str):
        if location.startswith(("https://", "http://")):
            data = self._read(Request(location), "locale update feed", missing=True)
        else:
            try:
                data = Path(location).read_bytes()
            except FileNotFoundError:
                data = None
        return _decode_json(data, "locale update feed") if data is not None else None


def _decode_json(data: bytes, label: str):
    try:
        return json.loads(data.decode("utf-8-sig"))
    except (UnicodeError, ValueError):
        raise ParaTranzError(f"{label}: invalid UTF-8 JSON") from None


def _json_bytes(value) -> bytes:
    return (json.dumps(value, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")


def _route(name: str) -> PurePosixPath:
    # Reject Windows device names, alternate streams and names that alias a different path.
    if any(ord(char) < 32 or char in '\\:*?"<>|' for char in name):
        raise ParaTranzError("unsafe ParaTranz path")
    path = PurePosixPath(name)
    if (path.is_absolute() or path.as_posix() != name or not path.parts or any(
        part.endswith((".", " ")) or PureWindowsPath(part).is_reserved() for part in path.parts
    )):
        raise ParaTranzError("unsafe ParaTranz path")
    return path


def _path_under(root: Path, name: str, label: str) -> Path:
    path = root / _route(name)
    if not path.resolve().is_relative_to(root.resolve()):
        raise ParaTranzError(f"unsafe {label}: {name}")
    return path


def _load_array(path: Path) -> list[dict]:
    value = _decode_json(path.read_bytes(), str(path))
    if not isinstance(value, list):
        raise ParaTranzError(f"ParaTranz JSON must be an array: {path}")
    rows = []
    for index, row in enumerate(value):
        label = f"{path}[{index}]"
        if not isinstance(row, dict) or "stage" not in row:
            raise ParaTranzError(f"ParaTranz row must be an object with a stage: {label}")
        canonical = {key: val for key, val in row.items() if key in _ROW_FIELDS}
        if canonical.get("context") is None:
            canonical.pop("context", None)
        _validate_row(canonical, label)
        rows.append(canonical)
    return rows


def _project(project_id: int) -> str:
    if type(project_id) is not int or project_id <= 0:
        raise ParaTranzError("project ID must be a positive integer")
    return f"/projects/{project_id}"


def _files(client: ParaTranzClient, project: str) -> list[dict]:
    files = client.get(f"{project}/files")
    if not isinstance(files, list) or any(
        not isinstance(file, dict) or not isinstance(file.get("name"), str)
        or type(file.get("id")) is not int or file["id"] <= 0 for file in files
    ):
        raise ParaTranzError("invalid ParaTranz file list")
    if len({file["id"] for file in files}) != len(files):
        raise ParaTranzError("duplicate ID in ParaTranz file list")
    return files


def _timestamp(value) -> str:
    if value is None or value == "":
        return ""
    try:
        parsed = datetime.fromisoformat(value)
        return parsed.replace(tzinfo=parsed.tzinfo or timezone.utc).astimezone(timezone.utc).isoformat(
            timespec="microseconds"
        ).replace("+00:00", "Z")
    except (TypeError, ValueError, OverflowError):
        raise ParaTranzError("invalid ParaTranz timestamp") from None


def _modified(file: dict) -> str:
    return max(_timestamp(file.get("modifiedAt")), _timestamp(file.get("updatedAt")))


def _percent(count: int, active: int, total: int, *, zero_active_full: bool = False) -> float:
    if active > 0:
        return round(100 * min(count, active) / active, 1)
    return 100.0 if zero_active_full and total else 0.0


def paratranz_status(client: ParaTranzClient, project_id: int, *, compare_feed=None) -> dict:
    project = _project(project_id)
    info = client.get(project)
    if not isinstance(info, dict) or info.get("id") != project_id:
        raise ParaTranzError("invalid ParaTranz project response")
    records = []
    for file in _files(client, project):
        counts = {name: file.get(name) for name in _COUNTS}
        counts.update((key, file[key]) for key in _OPTIONAL_COUNTS if key in file)
        if any(type(value) is not int or value < 0 for value in counts.values()):
            raise ParaTranzError("invalid ParaTranz file counters")
        for key in _OPTIONAL_COUNTS:
            if counts.get(key, 0) > counts["total"]:
                raise ParaTranzError(f"invalid ParaTranz {key} count")
        records.append({"name": file["name"], "id": file["id"], "updated_at": _modified(file), **counts})
    records.sort(key=lambda file: (file["name"], file["id"]))
    progress = {key: sum(file[key] for file in records) for key in _COUNTS}
    for key in _OPTIONAL_COUNTS:
        if any(key in file for file in records):
            progress[key] = sum(file.get(key, 0) for file in records)
    total = progress["total"]
    active = total - progress.get("hidden", 0)
    progress["percent"] = _percent(progress["translated"], active, total, zero_active_full=True)
    if "checked" in progress:
        progress["checked_percent"] = _percent(progress["checked"], active, total)
    progress["reviewed_percent"] = _percent(progress["reviewed"], active, total)
    result = {
        "paratranz_project_id": project_id,
        "paratranz_fingerprint": hashlib.sha256(_json_bytes(records)).hexdigest(),
        "paratranz_updated_at": max((file["updated_at"] for file in records), default="") or None,
        "progress": progress,
    }
    if compare_feed is not None:
        feed = client.feed(compare_feed)
        if feed is not None and not isinstance(feed, dict):
            raise ParaTranzError("invalid locale update feed")
        result["changed"] = feed is None or feed.get("paratranz_fingerprint") != result["paratranz_fingerprint"]
    return result


def _artifact(client: ParaTranzClient, project: str, *, deadline=None) -> str:
    path = f"{project}/artifacts"
    response = client.get(path, missing=True, deadline=deadline)
    if response is None or response == {}:
        return ""
    latest = ""
    page = 1
    last_page = None
    while True:
        if isinstance(response, dict) and "results" in response:
            entries = response["results"]
            page_count = response.get("pageCount", 1)
            if (type(page_count) is not int or page_count < 0 or response.get("page", page) != page
                    or (page_count < page and (page != 1 or entries))):
                raise ParaTranzError("invalid ParaTranz export pagination")
        elif page == 1:
            entries = [response] if isinstance(response, dict) else response
            page_count = 1
        else:
            raise ParaTranzError("invalid ParaTranz export page")
        if not isinstance(entries, list) or any(
            not isinstance(item, dict) or not item.get("createdAt") for item in entries
        ):
            raise ParaTranzError("invalid ParaTranz export result")
        latest = max(latest, max((_timestamp(item["createdAt"]) for item in entries), default=""))
        if last_page is None:
            last_page = page_count
        if page >= last_page:
            return latest
        page += 1
        response = client.get(f"{path}?page={page}", deadline=deadline)


def _download_artifact(client, project, trigger_export, poll_interval, poll_timeout):
    previous = _artifact(client, project)
    if trigger_export:
        latest_file = max((_modified(file) for file in _files(client, project)), default="")
        if not previous or previous < latest_file:
            client.request(f"{project}/artifacts", method="POST")
            deadline = time.monotonic() + poll_timeout
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise ParaTranzError("timed out waiting for a new ParaTranz export")
                current = _artifact(client, project, deadline=deadline)
                if current > previous and current >= latest_file:
                    previous = current
                    break
                client._sleep(min(poll_interval, max(0, deadline - time.monotonic())))
    if not previous:
        raise ParaTranzError("no ParaTranz export available; use --trigger-export or --mode files")
    return client.request(f"{project}/artifacts/download")


def _stage_rows(staged, name, data):
    path = staged / _route(name)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def _stage_archive(staged: Path, source: bytes | Path) -> dict[str, tuple]:
    dates = {}
    seen = set()
    try:
        with ZipFile(BytesIO(source) if isinstance(source, bytes) else source) as archive:
            for entry in archive.infolist():
                path = _route(entry.orig_filename.removesuffix("/"))
                if entry.is_dir() or path.parts[0] != "utf8" or len(path.parts) < 2 or path.suffix != ".json":
                    continue
                name = _archive_name(path.relative_to("utf8").as_posix())
                if name.casefold() in seen:
                    raise ParaTranzError(f"duplicate ParaTranz ZIP route: {name}")
                seen.add(name.casefold())
                dates[name] = entry.date_time
                _stage_rows(staged, name, archive.read(entry))
    except (BadZipFile, RuntimeError, NotImplementedError):
        raise ParaTranzError("invalid ParaTranz ZIP archive") from None
    return dates


def restore_paratranz_shards(source: Path, output_dir: Path) -> dict:
    input_path = source.resolve()
    output = output_dir.resolve()
    if output.is_relative_to(input_path) or input_path.is_relative_to(output):
        raise ParaTranzError("ParaTranz output overlaps the input")
    output_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="paratranz-restore-", dir=output_dir.parent) as directory:
        temporary = Path(directory)
        staged = temporary / "download"
        if source.is_dir():
            dates = {}
            for path in source.rglob("*.json"):
                if path.is_file():
                    name = _archive_name(path.relative_to(source).as_posix())
                    if name in dates:
                        raise ParaTranzError(f"duplicate ParaTranz route: {name}")
                    _stage_rows(staged, name, path.read_bytes())
                    dates[name] = path.stat().st_mtime_ns
        else:
            dates = _stage_archive(staged, source)
        if not dates:
            raise ParaTranzError("ParaTranz input has no UTF-8 translation JSON files")
        selected = _complete_sets(dates)
        payload = temporary / "payload"
        _prepare_routes(staged, payload, selected, restore_shards=True)
        stale = _publish_routes(payload, output_dir)
    return {"routes": len(selected), "removed_stale_files": stale}


def export_paratranz_shards(source: Path, output_dir: Path, *, max_bytes: int = DEFAULT_MAX_BYTES) -> int:
    if not 3 <= max_bytes <= 20_000_000:
        raise ParaTranzError("max bytes must be between 3 and 20000000")
    input_path = source.resolve()
    output = output_dir.resolve()
    if output_dir.exists() or output.is_relative_to(input_path) or input_path.is_relative_to(output):
        raise ParaTranzError("ParaTranz export requires a new output directory outside the input")
    if not source.is_dir():
        raise ParaTranzError("ParaTranz export requires a directory of translation JSON files")
    output_dir.parent.mkdir(parents=True, exist_ok=True)
    count = 0
    with tempfile.TemporaryDirectory(prefix="paratranz-export-", dir=output_dir.parent) as directory:
        payload = Path(directory) / "payload"
        for path in source.rglob("*.json"):
            if not path.is_file():
                continue
            name = _route(path.relative_to(source).as_posix())
            if _shard_info(name.as_posix()):
                raise ParaTranzError(f"ParaTranz export requires a complete translation file: {name}")
            parts = [[]]
            size = 3  # Brackets and final newline.
            for row in _load_array(path):
                encoded = _json_bytes(row).removesuffix(b"\n")
                if len(encoded) + 3 > max_bytes:
                    raise ParaTranzError(f"ParaTranz row exceeds max bytes: {name}")
                if size + len(encoded) + bool(parts[-1]) > max_bytes:
                    parts.append([])
                    size = 3
                size += len(encoded) + bool(parts[-1])
                parts[-1].append(encoded)
            for index, rows in enumerate(parts, start=1):
                part = name
                if len(parts) > 1:
                    part = name.with_name(f"{name.stem}.__ptpart-{index:03d}-of-{len(parts):03d}.json")
                _stage_rows(payload, part.as_posix(), b"[" + b",".join(rows) + b"]\n")
                count += 1
        if not count:
            raise ParaTranzError("ParaTranz input has no translation JSON files")
        payload.replace(output_dir)
    return count


def _archive_name(name):
    # The API appends .json to the source filename, including uploaded exchange parts.
    if name.endswith(".json.json") and _shard_info(name.removesuffix(".json")):
        return name.removesuffix(".json")
    return name


def _translation_name(name):
    route = _route(name).as_posix()
    # Uploaded ParaTranz exchange files already carry their export suffix
    # (.csv.json, .json.json, or sharded .__ptpart-XXX-of-YYY.json).
    if route.endswith((".csv.json", ".json.json")) or _shard_info(route):
        return _archive_name(route)
    return _archive_name(route + ".json")


def _file_cache_signature(file: dict, name: str) -> dict:
    return {
        "id": file["id"],
        "name": name,
        "updated_at": _modified(file),
        **{key: file.get(key) for key in _COUNTS},
        **{key: file[key] for key in _OPTIONAL_COUNTS if key in file},
    }


def _load_file_cache_index(cache_dir: Path | None) -> dict[str, dict]:
    if cache_dir is None:
        return {}
    index_path = cache_dir / "index.json"
    if not index_path.is_file():
        return {}
    try:
        raw = json.loads(index_path.read_bytes())
    except (OSError, ValueError):
        return {}
    if not isinstance(raw, dict) or raw.get("schema") != "paratranz-file-cache/v1":
        return {}
    entries = raw.get("files")
    return entries if isinstance(entries, dict) else {}


def _save_file_cache_index(cache_dir: Path, entries: dict[str, dict]) -> None:
    cache_dir.mkdir(parents=True, exist_ok=True)
    tmp = cache_dir / f".index.{uuid4().hex}.tmp"
    tmp.write_bytes(_json_bytes({"schema": "paratranz-file-cache/v1", "files": entries}))
    tmp.replace(cache_dir / "index.json")


def _stage_files(client, project, staged, *, cache_dir: Path | None = None, workers: int = 6,
                 strip_context: bool = False):
    t_list0 = time.perf_counter()
    files = _files(client, project)
    t_list = time.perf_counter() - t_list0
    dates = {}
    seen = set()
    signatures = {}
    cached_names = set()
    to_download = []
    cached_index = _load_file_cache_index(cache_dir)
    cache_files_root = (cache_dir / "files") if cache_dir is not None else None

    for file in files:
        name = _translation_name(file["name"])
        if name.casefold() in seen:
            raise ParaTranzError(f"duplicate ParaTranz file route: {name}")
        seen.add(name.casefold())
        dates[name] = _modified(file)
        sig = _file_cache_signature(file, name)
        signatures[name] = sig
        cached_path = (cache_files_root / _route(name)) if cache_files_root is not None else None
        if cached_path is not None and cached_index.get(name) == sig and cached_path.is_file():
            cached_names.add(name)
        else:
            to_download.append((file["id"], name))

    t_dl0 = time.perf_counter()

    def fetch_one(item: tuple[int, str]) -> tuple[str, bytes]:
        file_id, name = item
        rows = client.get(f"{project}/files/{file_id}/translation")
        if isinstance(rows, dict):
            rows = rows.get("translation", rows.get("strings"))
        if strip_context and isinstance(rows, list):
            for row in rows:
                if isinstance(row, dict):
                    row.pop("context", None)
        return name, _json_bytes(rows)

    if len(to_download) > 1 and workers > 1 and client._use_default_opener:
        with ThreadPoolExecutor(max_workers=min(workers, len(to_download))) as pool:
            for name, payload_bytes in pool.map(fetch_one, to_download):
                _stage_rows(staged, name, payload_bytes)
    else:
        for item in to_download:
            name, payload_bytes = fetch_one(item)
            _stage_rows(staged, name, payload_bytes)
    t_dl = time.perf_counter() - t_dl0
    return dates, {
        "signatures": signatures,
        "cached_names": cached_names,
        "downloaded_files": len(to_download),
        "cached_files": len(cached_names),
        "list_s": round(t_list, 3),
        "download_s": round(t_dl, 3),
    }


def _logical_route(name):
    shard = _shard_info(_archive_name(name))
    return shard[0] + ".json" if shard else name


def _complete_sets(dates: dict, file_dates=None) -> dict[str, list[str]]:
    groups = {}
    spellings = {}
    for name, date in dates.items():
        shard = _shard_info(name)
        total, part = (shard[2], shard[1]) if shard else (1, 1)
        if not 1 <= part <= total:
            raise ParaTranzError(f"invalid ParaTranz shard index: {name}")
        route = _logical_route(name)
        if spellings.setdefault(route.casefold(), route) != route:
            raise ParaTranzError(f"duplicate ParaTranz route spelling: {route}")
        generations = groups.setdefault(route, {})
        parts = generations.setdefault(total if shard else None, {})
        if part in parts:
            raise ParaTranzError(f"duplicate ParaTranz shard index: {name}")
        parts[part] = name, date
    selected = {}
    metadata = None
    for route, generations in sorted(groups.items()):
        complete = [parts for total, parts in generations.items() if len(parts) == (total or 1)]
        if not complete:
            raise ParaTranzError(f"no complete ParaTranz shard set: {route}")
        newest = max(min(date for _, date in parts.values()) for parts in complete)
        candidates = [parts for parts in complete if min(date for _, date in parts.values()) == newest]
        if len(candidates) > 1 and file_dates is not None:
            if metadata is None:
                metadata = file_dates()
            ranked = [(min(metadata.get(name, "") for name, _ in parts.values()), parts)
                      for parts in candidates]
            if all(date for date, _ in ranked):
                newest_modified = max(date for date, _ in ranked)
                candidates = [parts for date, parts in ranked if date == newest_modified]
        if len(candidates) > 1:
            raise ParaTranzError(f"ambiguous latest ParaTranz shard set: {route}")
        parts = candidates[0]
        selected[route] = [parts[part][0] for part in sorted(parts)]
    return selected


def _prepare_routes(staged, payload, selected, *, restore_shards, cached_names: set[str] | None = None,
                    cache_dir: Path | None = None, signatures: dict[str, dict] | None = None):
    cached = cached_names or set()
    cache_files_root = (cache_dir / "files") if cache_dir is not None else None
    updated_index: dict[str, dict] = {}
    for route, names in selected.items():
        if not restore_shards and names and all(name in cached for name in names):
            for name in names:
                target = payload / _route(name)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(cache_files_root / name, target)
                if signatures and name in signatures:
                    updated_index[name] = signatures[name]
            continue
        identities = set()
        combined = []
        for name in names:
            source = cache_files_root / name if name in cached else staged / name
            rows = _load_array(source)
            for row in rows:
                identity = row["key"], row["original"]
                if identity in identities:
                    raise ParaTranzError(f"duplicate ParaTranz row identity: {route}")
                identities.add(identity)
            if restore_shards:
                combined.extend(rows)
            else:
                normalized_bytes = _json_bytes(rows)
                _stage_rows(payload, name, normalized_bytes)
                if cache_files_root is not None and name not in cached:
                    _stage_rows(cache_files_root, name, normalized_bytes)
                if signatures and name in signatures:
                    updated_index[name] = signatures[name]
        if restore_shards:
            _stage_rows(payload, route, _json_bytes(combined))
    if cache_dir is not None and signatures is not None and not restore_shards:
        _save_file_cache_index(cache_dir, updated_index)


def stage_paratranz_routes(repo_root: Path, source: Path, output_dir: Path) -> None:
    config = json.loads((repo_root / "config/sources.json").read_bytes())
    allowed = {route.casefold(): route for doc in config["documents"] for route in doc["routes"]}
    ui = config["ui_route"]
    allowed[ui.casefold()] = allowed[ui.casefold() + ".json"] = ui
    if (source / "模版句").is_dir():
        source /= "模版句"
    output_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output_dir.parent) as directory:
        payload = Path(directory) / "payload"
        for path in source.rglob("*.json"):
            relative = path.relative_to(source).as_posix()
            shard = _shard_info(relative)
            key = shard[0] + ".json" if shard else relative
            route = allowed.get(key.casefold())
            if route is None:
                raise ParaTranzError(f"未知译文路径 {relative}")
            name = route[:-5] + relative[len(shard[0]):] if shard else route
            target = payload / _route(name)
            if target.exists() or (output_dir / name).exists():
                raise ParaTranzError(f"重复译文路径 {name}")
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, target)
        if not payload.exists():
            raise ParaTranzError("ParaTranz input has no UTF-8 translation JSON files")
        _publish_routes(payload, output_dir)


def _publish_routes(payload: Path, output_dir: Path) -> int:
    transaction = output_dir.parent / f".{output_dir.name}.paratranz-publish"
    try:
        transaction.mkdir()
    except FileExistsError:
        raise ParaTranzError(f"ParaTranz output has an active or interrupted publication: {transaction}") from None
    try:
        if output_dir.is_symlink() or (output_dir.exists() and not output_dir.is_dir()):
            raise ParaTranzError("ParaTranz output must be a directory")
        stale = 0

        def replaced(directory, names):
            nonlocal stale
            skip = []
            for filename in names:
                path = Path(directory) / filename
                if path.suffix.lower() != ".json" or not (path.is_file() or path.is_symlink()):
                    continue
                name = path.relative_to(output_dir).as_posix()
                if _logical_route(name).casefold() in routes:
                    skip.append(filename)
                    stale += name not in incoming
            return skip

        if output_dir.exists():
            incoming = {p.relative_to(payload).as_posix() for p in payload.rglob("*.json") if p.is_file()}
            routes = {_logical_route(name).casefold() for name in incoming}
            shutil.copytree(output_dir, payload, symlinks=True, ignore=replaced, dirs_exist_ok=True)
        atomic_publish_dir(payload, output_dir)
        return stale
    finally:
        transaction.rmdir()


def pull_paratranz(client: ParaTranzClient, project_id: int, output_dir: Path, *,
                  mode="artifacts", trigger_export=False, restore_shards=False,
                  poll_interval=3, poll_timeout=180,
                  cache_dir: Path | None = None, workers: int = 6, strip_context: bool = False) -> dict:
    project = _project(project_id)
    if mode not in {"artifacts", "files"} or (mode == "files" and trigger_export):
        raise ParaTranzError("--trigger-export requires --mode artifacts")
    if strip_context and mode != "files":
        raise ParaTranzError("--strip-context requires --mode files")
    if strip_context and cache_dir is not None:
        cache_dir = cache_dir / "without-context"
    output_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="paratranz-pull-", dir=output_dir.parent) as directory:
        temporary = Path(directory)
        downloaded = temporary / "download"
        file_stats = None
        if mode == "files":
            dates, file_stats = _stage_files(client, project, downloaded, cache_dir=cache_dir,
                                            workers=workers, strip_context=strip_context)
        else:
            t_dl0 = time.perf_counter()
            data = _download_artifact(client, project, trigger_export, poll_interval, poll_timeout)
            dates = _stage_archive(downloaded, data)
            file_stats = {"downloaded_files": len(dates), "cached_files": 0, "list_s": 0.0,
                          "download_s": round(time.perf_counter() - t_dl0, 3),
                          "signatures": None, "cached_names": None}
        if not dates:
            raise ParaTranzError("ParaTranz download has no UTF-8 translation JSON files")
        def file_dates():
            return {_translation_name(file["name"]): _modified(file) for file in _files(client, project)}

        selected = _complete_sets(dates, file_dates if mode == "artifacts" else None)
        payload = temporary / "payload"
        t_prep0 = time.perf_counter()
        _prepare_routes(
            downloaded, payload, selected, restore_shards=restore_shards,
            cached_names=file_stats["cached_names"], cache_dir=cache_dir if mode == "files" else None,
            signatures=file_stats["signatures"],
        )
        t_prep = time.perf_counter() - t_prep0
        t_pub0 = time.perf_counter()
        stale = _publish_routes(payload, output_dir)
        t_pub = time.perf_counter() - t_pub0
    return {
        "mode": mode,
        "routes": len(selected),
        "removed_stale_files": stale,
        "downloaded_files": file_stats["downloaded_files"],
        "cached_files": file_stats["cached_files"],
        "timings": {
            "list_s": file_stats["list_s"],
            "download_s": file_stats["download_s"],
            "prepare_s": round(t_prep, 3),
            "publish_s": round(t_pub, 3),
        },
    }


def _multipart(path: PurePosixPath, data: bytes, *, new_file: bool) -> tuple[bytes, str]:
    boundary = uuid4().hex
    delimiter = f"--{boundary}\r\n"
    prefix = ""
    if new_file and path.parent.parts:
        prefix = f'{delimiter}Content-Disposition: form-data; name="path"\r\n\r\n{path.parent}/\r\n'
    header = f'{delimiter}Content-Disposition: form-data; name="file"; filename="{path.name}"\r\n'
    content = (prefix + header + "Content-Type: application/octet-stream\r\n\r\n").encode("utf-8")
    return content + data + f"\r\n--{boundary}--\r\n".encode("ascii"), f"multipart/form-data; boundary={boundary}"


def push_paratranz(client: ParaTranzClient, project_id: int, input_dir: Path, *,
                  mode="source", apply=False) -> dict:
    if mode not in {"source", "translation"}:
        raise ParaTranzError("invalid ParaTranz upload mode")
    if not input_dir.is_dir():
        raise ParaTranzError("missing ParaTranz upload input directory")
    project = _project(project_id)
    existing = {}
    for file in _files(client, project):
        name = _route(file["name"]).as_posix()
        if name in existing:
            raise ParaTranzError(f"ambiguous ParaTranz upload route: {name}")
        existing[name] = file["id"]
    plan = []
    for source in sorted(input_dir.rglob("*")):
        if not source.is_file() or source.suffix.lower() not in {".json", ".csv"}:
            continue
        path = _route(source.relative_to(input_dir).as_posix())
        _path_under(input_dir, path.as_posix(), "ParaTranz upload path")
        file_id = existing.get(path.as_posix())
        if file_id is None and path.suffix == ".json":
            file_id = existing.get(path.with_suffix("").as_posix())
        endpoint = f"{project}/files"
        if file_id is not None:
            endpoint += f"/{file_id}"
            if mode == "translation":
                endpoint += "/translation"
        plan.append({"file": path.as_posix(), "operation": "create" if file_id is None else "update",
                     "method": "POST", "endpoint": endpoint})
    if not plan:
        raise ParaTranzError("no ParaTranz upload files found")
    if apply:
        for item in plan:
            path = PurePosixPath(item["file"])
            try:
                data = (input_dir / path).read_bytes()
                body, content_type = _multipart(path, data, new_file=item["operation"] == "create")
                response = client.request(item["endpoint"], method="POST", body=body, content_type=content_type)
                if not response:
                    raise ParaTranzError("ParaTranz upload returned no result")
                result = _decode_json(response, "ParaTranz upload")
                if not isinstance(result, dict):
                    raise ParaTranzError("invalid ParaTranz upload result")
                remote = result.get("file")
                if not (isinstance(remote, dict) and type(remote.get("id")) is int and remote["id"] > 0):
                    allowed = ("hashMatched", "unchanged") if item["operation"] == "update" else ()
                    if result.get("status") not in allowed:
                        raise ParaTranzError("ParaTranz upload did not create or update a file")
                item["ok"] = True
            except (OSError, ParaTranzError) as exc:
                item["ok"] = False
                item["error"] = str(exc)
    return {"applied": apply, "mode": mode, "files": plan}


def add_paratranz_commands(subparsers) -> None:
    status = subparsers.add_parser("paratranz-status", help="report the ParaTranz project fingerprint and progress")
    status.add_argument("--compare-feed", help="existing locale-update.json URL or local path")
    status.add_argument("--json-out", type=Path)
    pull = subparsers.add_parser("pull-paratranz", help="download and stage ParaTranz translations")
    pull.add_argument("--output-dir", type=Path, required=True)
    pull.add_argument("--mode", choices=("artifacts", "files"), default="artifacts")
    pull.add_argument("--strip-context", action="store_true", help="omit review context in files mode")
    pull.add_argument("--trigger-export", action="store_true")
    pull.add_argument("--restore-shards", action="store_true")
    pull.add_argument("--cache-dir", type=Path, help="incremental file cache directory for --mode files")
    pull.add_argument("--workers", type=int, default=6, help="concurrent file downloads for --mode files")
    pull.add_argument("--report-out", type=Path)
    push = subparsers.add_parser("push-paratranz", help="plan or apply a ParaTranz file upload")
    push.add_argument("--input-dir", type=Path, required=True)
    push.add_argument("--mode", choices=("source", "translation"), default="source")
    push.add_argument("--apply", action="store_true", help="upload files; default prints the plan only")
    for parser in (status, pull, push):
        parser.add_argument("--project-id", required=True, type=int)
        parser.add_argument("--token-env", default="PARATRANZ_TOKEN", help="name of the token environment variable")
        parser.set_defaults(run_paratranz=_run_paratranz)


def _run_paratranz(args: argparse.Namespace) -> int:
    client = ParaTranzClient(token_env=args.token_env)
    output = None
    if args.command == "paratranz-status":
        result = paratranz_status(client, args.project_id, compare_feed=args.compare_feed)
        output = args.json_out
    elif args.command == "pull-paratranz":
        result = pull_paratranz(client, args.project_id, args.output_dir, mode=args.mode,
                               trigger_export=args.trigger_export, restore_shards=args.restore_shards,
                               cache_dir=args.cache_dir, workers=args.workers, strip_context=args.strip_context)
        output = args.report_out
    else:
        result = push_paratranz(client, args.project_id, args.input_dir, mode=args.mode, apply=args.apply)
    if output is not None:
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_bytes(_json_bytes(result))
    print(json.dumps(result, ensure_ascii=True, indent=2))
    return 1 if args.command == "push-paratranz" and any(
        item.get("ok") is False for item in result["files"]
    ) else 0
