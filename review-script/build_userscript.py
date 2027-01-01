"""Build the ParaTranz review userscript from its small JavaScript modules.

The checked-in userscript is intentionally a generated, single-file artifact:
Tampermonkey can install it directly while the implementation remains split
into independently editable modules. Building requires Node.js and npx.
The installed script reads credentials only at runtime.
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Iterable

MODULES: tuple[str, ...] = (
    "15-core.js",
    "20-api.js",
    "25-routes.js",
    "28-topology.js",
    "28-topology-runtime.js",
    "30-sentences.js",
    "40-flow.js",
    "45-site.js",
    "46-layout.js",
    "47-popout.js",
    "48-export.js",
    "48-batch-import.js",
    "49-owner.js",
    "49-assignment-ui.js",
    "49-writeback.js",
    "50-ui-panel.js",
    "51-ui-writeback.js",
    "52-ui-settings.js",
)
MODULE_MARKER_PREFIX = "// sorcery-paratranz-review:module="
OUTPUT_NAME = "sorcery-paratranz-review.user.js"
MAX_BUNDLE_BYTES = 733_623
USERSCRIPT_VERSION = "0.5.0"
DEFAULT_SOURCE_DIR = Path(__file__).with_name("userscript")

_DEFAULT_METADATA = """// ==UserScript==
// @name         Sorcery ParaTranz review
// @namespace    sorcery-font-hook
// @version      __USERSCRIPT_VERSION__
// @description  Review complete ParaTranz sentences and translations
// @match        https://paratranz.cn/*
// @grant        GM_getValue
// @grant        GM_setValue
// @grant        GM_deleteValue
// @grant        GM_xmlhttpRequest
// @grant        unsafeWindow
// @connect      paratranz.cn
// @run-at       document-idle
// ==/UserScript=="""

_BUNDLE_ENTRY = r'''/* ---- bundle entry ---- */
(function installSorceryParaTranzReviewBundle(root) {
  'use strict';
  const TOKEN_KEY = 'sorcery-paratranz-token';
  let memoryToken = '';
  const VERSION = '__USERSCRIPT_VERSION__';
  const UPDATE_URL = 'https://paratranz.cn/projects';
  const MODULE_FILES = __MODULE_FILES__;
  function gm(name) {
    try {
      if (typeof root[name] === 'function') return root[name];
      if (root.GM && typeof root.GM[name] === 'function') return root.GM[name];
    } catch (_) { /* private mode */ }
    return null;
  }
  function readToken() {
    const get = gm('GM_getValue');
    if (!get) return memoryToken;
    try { return String(get(TOKEN_KEY, '') || memoryToken || '').replace(/^Bearer\s+/i, '').trim(); } catch (_) { return memoryToken; }
  }
  function writeToken(value) {
    const token = String(value || '').replace(/^Bearer\s+/i, '').trim();
    memoryToken = token;
    try {
      const set = gm('GM_setValue'); const del = gm('GM_deleteValue');
      if (token && set) set(TOKEN_KEY, token); else if (!token && del) del(TOKEN_KEY);
    } catch (_) { /* private mode */ }
    return token;
  }
  function mount(options) {
    const ui = root.SorceryParaTranz?.ui;
    if (ui && typeof ui.autoMount === 'function') return ui.autoMount(options || {});
    return null;
  }
  function loadModules() { return Promise.resolve(MODULE_FILES.slice()); }
  const namespace = root.SorceryParaTranz ||= {};
  namespace.bundle = { VERSION, UPDATE_URL, MODULE_FILES, mount, loadModules, readToken, writeToken };
  // Keep a conspicuous runtime marker so an installed userscript can be
  // distinguished from a stale Tampermonkey copy without opening the source.
  try {
    root.__SORCERY_PARATRANZ_REVIEW_RUNTIME__ = { version: VERSION, loadedAt: new Date().toISOString() };
    if (root.console && typeof root.console.info === 'function') {
      root.console.info('[Sorcery ParaTranz] userscript loaded', VERSION);
    }
  } catch (_) { /* diagnostics must never block installation */ }
  if (typeof module === 'object' && module.exports) module.exports = namespace.bundle;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis));'''

# Deliberately broad enough to catch a copied bearer credential, but not the
# normal source code expression ``"Bearer " + token`` used by the API module.
_TOKEN_PATTERNS = (
    re.compile(r"(?i)\bBearer\s+[A-Za-z0-9._~+/=-]{20,}"),
    re.compile(r"(?i)\b(?:api[_-]?token|access[_-]?token|auth[_-]?token)\s*[:=]\s*['\"][^'\"]{12,}['\"]"),
)


class UserscriptBuildError(ValueError):
    """The userscript source is incomplete or contains unsafe content."""


def _normalise(text: str) -> str:
    """Return deterministic LF text with exactly one final newline."""

    return text.replace("\r\n", "\n").replace("\r", "\n").rstrip("\n") + "\n"


def _check_no_token(text: str, source: Path | str = "userscript") -> None:
    for pattern in _TOKEN_PATTERNS:
        if pattern.search(text):
            raise UserscriptBuildError(f"token-like credential found in {source}; userscripts must not embed tokens")


def _metadata_block(text: str) -> str:
    """Extract a UserScript metadata block from a template."""

    normal = text.replace("\r\n", "\n").replace("\r", "\n")
    start = normal.find("// ==UserScript==")
    end_marker = "// ==/UserScript=="
    if start >= 0:
        if normal[:start].strip():
            raise UserscriptBuildError("unexpected content before userscript metadata")
        end = normal.find(end_marker, start)
        if end < 0:
            raise UserscriptBuildError("userscript metadata starts with // ==UserScript== but has no closing marker")
        end += len(end_marker)
        if normal[end:].strip():
            raise UserscriptBuildError("unexpected content after userscript metadata")
        return _normalise(normal[start:end])
    # A metadata template may contain only the header lines.  Keep it useful
    # for callers while making malformed templates fail loudly.
    lines = [line for line in normal.splitlines() if line.strip()]
    if (all(re.fullmatch(r"//\s*@[\w-]+(?:[ \t]+.*)?", line) for line in lines)
            and all(re.search(rf"(?m)^//\s*@{field}[ \t]+\S", normal) for field in ("name", "match"))):
        return _normalise("// ==UserScript==\n" + normal.rstrip() + "\n// ==/UserScript==")
    raise UserscriptBuildError("metadata template must contain a UserScript header")


def _set_metadata_version(metadata: str) -> str:
    """Keep install metadata aligned with the runtime bundle version."""

    version_line = f"// @version      {USERSCRIPT_VERSION}"
    if re.search(r"(?m)^//\s*@version\s+\S+\s*$", metadata):
        return re.sub(r"(?m)^//\s*@version\s+\S+\s*$", version_line, metadata, count=1)
    return metadata.replace("// ==/UserScript==", version_line + "\n// ==/UserScript==")


def _strip_metadata(text: str) -> str:
    """Remove an accidental per-module metadata header before concatenation."""

    normal = text.replace("\r\n", "\n").replace("\r", "\n")
    start = normal.find("// ==UserScript==")
    if start < 0:
        return normal.strip("\n")
    end_marker = "// ==/UserScript=="
    end = normal.find(end_marker, start)
    if end < 0:
        raise UserscriptBuildError("module metadata has no closing marker")
    return (normal[:start] + normal[end + len(end_marker) :]).strip("\n")


def resolve_metadata(source_dir: Path, metadata: Path | None = None) -> str:
    """Resolve installation metadata independently of the build output."""

    path = metadata if metadata is not None else source_dir / "metadata.template"
    source = path.read_text(encoding="utf-8") if metadata is not None or path.is_file() else _DEFAULT_METADATA
    _check_no_token(source, path)
    result = _metadata_block(source)
    if "@run-at" not in result:
        result = result.replace("// ==/UserScript==", "// @run-at       document-idle\n// ==/UserScript==")
    return _set_metadata_version(result)


def build_userscript(
    source_dir: Path | str | None = None,
    output: Path | str | None = None,
    *,
    metadata: Path | str | None = None,
) -> Path:
    """Build and write a deterministic userscript; return its output path."""

    root = Path(source_dir) if source_dir is not None else DEFAULT_SOURCE_DIR
    root = root.resolve()
    destination = Path(output) if output is not None else root / OUTPUT_NAME
    if not destination.is_absolute():
        destination = Path.cwd() / destination

    header = resolve_metadata(root, Path(metadata).resolve() if metadata is not None else None)
    entry = _BUNDLE_ENTRY.replace("__USERSCRIPT_VERSION__", USERSCRIPT_VERSION).replace(
        "__MODULE_FILES__", json.dumps(MODULES)
    )
    # Make VERSION available before the panel mounts.
    pieces: list[str] = []
    for name in MODULES:
        path = root / name
        if not path.is_file():
            raise UserscriptBuildError(f"userscript module is missing: {path}")
        text = path.read_text(encoding="utf-8")
        marker = MODULE_MARKER_PREFIX + Path(name).stem
        if marker not in text:
            raise UserscriptBuildError(f"userscript module marker is missing: {marker} ({path})")
        _check_no_token(text, path)
        body = _strip_metadata(text).strip("\n")
        if not body:
            raise UserscriptBuildError(f"userscript module is empty: {path}")
        pieces.append(f"/*! ---- {name} ---- */\n{body}")

    # esbuild (MIT, https://esbuild.github.io/) compacts the installable copy only.
    command = [shutil.which("npx") or "npx", "--yes", "esbuild@0.25.12", "--minify",
               "--charset=utf8", "--legal-comments=inline", "--target=es2022"]
    # The install bundle already contains the modules used by standalone CommonJS callers.
    source = "(function (module) {\n" + "\n\n".join(pieces) + "\n})();"
    compact = subprocess.run(command, input=source.encode(), stdout=subprocess.PIPE, check=True).stdout.decode()
    result = _normalise("\n\n".join((header.rstrip("\n"), entry, compact.replace("/*! ---- ", "/* ---- "))))
    _check_no_token(result, destination)
    if len(result.encode("utf-8")) >= MAX_BUNDLE_BYTES:
        raise UserscriptBuildError(f"userscript bundle must remain below {MAX_BUNDLE_BYTES} bytes")
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(result, encoding="utf-8", newline="\n")
    return destination


# Readable aliases for callers and tests.
build_bundle = build_userscript


def main(argv: Iterable[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, default=DEFAULT_SOURCE_DIR)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--metadata", type=Path, help="optional metadata.template path")
    parser.add_argument("--rebuild-topology", action="store_true", help="rebuild embedded S1/S2 and binary S3/S4 topologies")
    parser.add_argument("--topology-output", type=Path, help="output directory for S3/S4 binary topologies")
    parser.add_argument("--native-source-root", type=Path, help="unpacked S3/S4 source root")
    args = parser.parse_args(list(argv) if argv is not None else None)
    if args.rebuild_topology and args.topology_output is None:
        parser.error("--rebuild-topology requires --topology-output")
    try:
        if args.rebuild_topology:
            repo = Path(__file__).resolve().parents[1]
            sys.path.insert(0, str(repo))
            from compiler.packager.review_topology import write_topology_module, write_volume_topologies
            source = repo / "localization/source"
            info = write_volume_topologies(repo, source, repo / "utf8", args.topology_output,
                                           native_source_root=args.native_source_root, volumes=(3, 4))
            module = args.source_dir / "28-topology.js"
            info[module.name] = write_topology_module(repo, source, repo / "utf8", module)
            print(json.dumps(info))
        path = build_userscript(args.source_dir, args.output, metadata=args.metadata)
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        parser.error(str(error))
    print(f"built userscript: {path}")
    return 0


if __name__ == "__main__":  # pragma: no cover
    raise SystemExit(main())


__all__ = [
    "MODULES",
    "MODULE_MARKER_PREFIX",
    "OUTPUT_NAME",
    "MAX_BUNDLE_BYTES",
    "USERSCRIPT_VERSION",
    "UserscriptBuildError",
    "build_bundle",
    "build_userscript",
    "main",
    "resolve_metadata",
]

