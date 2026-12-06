from __future__ import annotations

import json
from collections import Counter, defaultdict
from pathlib import Path

from packages.packager.branch_flush import build_branch_flush_inventory, load_story_documents
from packages.packager.primitives import ImportValidationError
from packages.packager.registry_v3 import registry_branch_flush_windows


def _trace_files(traces: list[Path]) -> list[Path]:
    files: set[Path] = set()
    for trace in traces:
        if trace.is_dir():
            files.update(file.resolve() for file in trace.rglob("branch-trace.jsonl") if file.is_file())
        else:
            files.add(trace.resolve(strict=True))
    if not files:
        raise ImportValidationError("no branch-trace.jsonl files found")
    return sorted(files)


def _read_trace(files: list[Path]) -> tuple[Counter, Counter, Counter, int]:
    hits: Counter[str] = Counter()
    replays: Counter[tuple[str, str]] = Counter()
    unregistered: Counter[tuple[str, tuple[str, ...], str]] = Counter()
    malformed = 0
    for file in files:
        with file.open("rb") as stream:
            for line in stream:
                if not line.strip():
                    continue
                try:
                    record = json.loads(line.decode("utf-8"))
                except (UnicodeDecodeError, json.JSONDecodeError):
                    malformed += 1
                    continue
                if not isinstance(record, dict):
                    malformed += 1
                    continue
                event = record.get("event")
                layout = record.get("layout")
                reason = record.get("reason")
                path = record.get("path")
                branches = record.get("branches", [])
                snippet = record.get("snippet", "")
                if event == "flush_hit" and isinstance(layout, str) and layout:
                    hits[layout] += 1
                elif (event == "flush_replay" and isinstance(layout, str) and layout
                      and isinstance(reason, str) and reason):
                    replays[layout, reason] += 1
                elif (event == "unregistered_branch" and isinstance(path, str) and path
                      and isinstance(branches, list) and all(isinstance(item, str) for item in branches)
                      and isinstance(snippet, str)):
                    unregistered[path, tuple(branches), snippet] += 1
                else:
                    malformed += 1
    return hits, replays, unregistered, malformed


def _window_location(window: dict) -> str:
    return f"{window['document']}{window['source_pointer']} {window['window']}"


def _window_identity(window: dict) -> tuple[str, str, tuple[int, ...]]:
    return window["document"], window["source_pointer"], tuple(window["window"])


def _write_text(output: Path, report: dict) -> None:
    coverage = report["coverage"]
    lines = [
        f"已启用窗口覆盖：{coverage['hit']}/{coverage['total']}（{coverage['percent']:.1f}%）",
        f"输入文件：{len(report['trace_files'])}，损坏或不完整行：{report['malformed_lines']}",
        "频次按轨迹中实际写入的记录计数。游戏内去重后只保留部分事件。",
        "",
        "已启用窗口",
    ]
    for window in report["enabled_windows"]:
        reasons = ", ".join(f"{reason} × {count}" for reason, count in window["replay_reasons"].items())
        lines.append(f"- {_window_location(window)}：命中 {window['hits']}，退回 {window['replays']}"
                     + (f"（{reasons}）" if reasons else ""))
    lines.extend(("", f"排除池实机候选（共 {report['excluded_window_count']} 个排除窗口）"))
    for window in report["excluded_candidates"]:
        lines.append(f"- {_window_location(window)}：观测 {window['observations']}，{window['reason']}")
    lines.extend(("", "未归类观测"))
    for item in report["unclassified"]:
        identity = item.get("path", item.get("layout"))
        line = f"- {item['event']} {identity}：{item['count']}（{item['match_status']}）"
        if item.get("candidate_windows"):
            line += " " + ", ".join(str(window) for window in item["candidate_windows"])
        if item.get("snippet"):
            line += f" {item['snippet']!r}"
        lines.append(line)
    output.write_text("\n".join(lines) + "\n", encoding="utf-8")


def analyze_branch_trace(
    traces: list[Path], source_root: Path, registry: Path, output_dir: Path,
) -> dict[str, object]:
    """Compare observed runtime layouts and paths with the current source windows."""
    files = _trace_files(traces)
    registered = json.loads(registry.read_text(encoding="utf-8"))
    if not isinstance(registered, dict):
        raise ImportValidationError("branch-trace registry must be an object")
    layouts = {}
    for entry in registry_branch_flush_windows(registered):
        path = entry["parent_runtime_path"]
        document, _, pointer = path.partition("/")
        layouts[entry["layout_id"]] = {
            "document": document,
            "source_pointer": "/" + pointer,
            "window": entry["window"],
        }

    documents = load_story_documents(source_root)
    inventory = build_branch_flush_inventory(documents, {"accepted": list(layouts.values())})
    frozen_path = source_root.parent / "body-branch-flush-v1-inventory.json"
    original_reasons = {}
    if frozen_path.is_file():
        frozen = json.loads(frozen_path.read_text(encoding="utf-8"))
        original_reasons = {_window_identity(row): row["reason"] for row in frozen["excluded"]}
    excluded_by_path = defaultdict(list)
    windows_by_path = Counter()
    for window in inventory["excluded"]:
        path = window["document"] + window["source_pointer"]
        reason = original_reasons.get(_window_identity(window), window["reason"])
        excluded_by_path[path].append({**window, "reason": reason})
        windows_by_path[path] += 1
    for window in layouts.values():
        windows_by_path[window["document"] + window["source_pointer"]] += 1

    hits, replays, unregistered, malformed = _read_trace(files)
    replay_by_layout = defaultdict(dict)
    for (layout, reason), count in sorted(replays.items()):
        replay_by_layout[layout][reason] = count
    enabled_windows = [
        {**window, "layout": layout, "hits": hits[layout],
         "replays": sum(replay_by_layout[layout].values()), "replay_reasons": replay_by_layout[layout]}
        for layout, window in sorted(layouts.items())
    ]
    unclassified = [
        {"event": "flush_hit", "layout": layout, "count": count, "match_status": "unknown_layout"}
        for layout, count in sorted(hits.items()) if layout not in layouts
    ]
    unclassified.extend(
        {"event": "flush_replay", "layout": layout, "reason": reason,
         "count": count, "match_status": "unknown_layout"}
        for (layout, reason), count in sorted(replays.items()) if layout not in layouts
    )
    observations_by_path = defaultdict(list)
    for (path, branches, snippet), count in sorted(unregistered.items()):
        observation = {"branches": list(branches), "snippet": snippet, "count": count}
        candidates = excluded_by_path.get(path, [])
        if candidates and windows_by_path[path] == 1:
            observations_by_path[path].append(observation)
        else:
            status = "ambiguous_path" if windows_by_path[path] > 1 else (
                "registered_path" if windows_by_path[path] else "unknown_path"
            )
            unclassified.append({"event": "unregistered_branch", "path": path, **observation,
                                 "match_status": status,
                                 "candidate_windows": [window["window"] for window in candidates]})

    excluded_candidates = [
        {**excluded_by_path[path][0], "path": path, "match_status": "unique_path",
         "observations": sum(item["count"] for item in items), "observed_branches": items}
        for path, items in observations_by_path.items()
    ]
    excluded_candidates.sort(key=lambda window: (-window["observations"], window["path"]))
    total = len(enabled_windows)
    hit_count = sum(window["hits"] > 0 for window in enabled_windows)
    report = {
        "trace_files": [str(file) for file in files],
        "malformed_lines": malformed,
        "coverage": {"hit": hit_count, "total": total, "percent": 100 * hit_count / total if total else 0.0},
        "enabled_windows": enabled_windows,
        "excluded_window_count": len(inventory["excluded"]),
        "excluded_candidates": excluded_candidates,
        "unclassified": unclassified,
    }
    output_dir.mkdir(parents=True, exist_ok=True)
    (output_dir / "branch-trace-summary.json").write_text(
        json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    _write_text(output_dir / "branch-trace-summary.txt", report)
    return report
