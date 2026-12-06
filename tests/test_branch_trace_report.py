from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from packages.packager.story_io import split_story
from packages.template_lab.branch_trace_report import analyze_branch_trace


class BranchTraceReportTests(unittest.TestCase):
    def test_reports_merge_coverage_and_only_unambiguous_candidates(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            safe = {"condition": {"get": "flag"}, "then": ["go", {"divert": "done"}]}
            unsafe = {"condition": {"get": "flag"}, "then": [{"action": "Map"}]}
            stitches = {
                "hit": {"content": ["before", safe]},
                "replay": {"content": ["before", safe]},
                "frequent": {"content": ["before", unsafe]},
                "rare": {"content": ["before", unsafe]},
                "shared": {"content": ["before", unsafe, "again", unsafe]},
            }
            for number, content in [(1, stitches), (2, {})]:
                story = f"Sorcery{number}"
                folder = source / f"s{number}_stub"
                folder.mkdir(parents=True)
                main, ink = split_story({"stitches": content}, {
                    "filename": f"{story}.inkcontent", "ranges": dict.fromkeys(content),
                })
                (folder / f"{story}.json").write_text(json.dumps(main), encoding="utf-8")
                (folder / f"{story}.inkcontent").write_bytes(ink)

            registry = root / "registry.json"
            registry.write_text(json.dumps({"entries": [
                {"target_kind": "branch-flush-layout", "layout_id": layout,
                 "parent_runtime_path": f"s1/stitches/{layout}/content", "window": [0, 2]}
                for layout in ("hit", "replay")
            ]}), encoding="utf-8")
            (root / "body-branch-flush-v1-inventory.json").write_text(json.dumps({"excluded": [{
                "document": "s1", "source_pointer": "/stitches/rare/content",
                "window": [0, 2], "reason": "original-exclusion-reason",
            }]}), encoding="utf-8")

            def observed(stitch: str, branch: str = "then") -> dict:
                return {"event": "unregistered_branch", "path": f"s1/stitches/{stitch}/content",
                        "branches": [branch], "snippet": "Example"}

            def write_trace(path: Path, records: list[dict]) -> None:
                path.write_bytes(b"".join(json.dumps(record).encode("utf-8") + b"\n" for record in records))

            first = root / "first.jsonl"
            write_trace(first, [
                {"event": "flush_hit", "layout": "hit", "branches": ["then"], "captures": 2},
                {"event": "flush_replay", "layout": "hit", "branches": ["then"], "reason": "finish"},
                {"event": "flush_replay", "layout": "replay", "branches": [], "reason": "divert"},
                observed("rare"), observed("frequent"), observed("shared"),
            ])
            logs = root / "logs"
            logs.mkdir()
            second = logs / "branch-trace.jsonl"
            write_trace(second, [
                {"event": "flush_replay", "layout": "hit", "branches": ["then"], "reason": "finish"},
                {"event": "flush_hit", "layout": "old-layout", "branches": [], "captures": 1},
                observed("frequent", "otherwise"), observed("unknown"), observed("hit"),
            ])
            with second.open("ab") as stream:
                stream.write(b'\xff\n{"event":"flush_hit"}\n{"event":')

            output = root / "report"
            report = analyze_branch_trace([first, logs, second], source, registry, output)
            self.assertEqual(report, json.loads((output / "branch-trace-summary.json").read_text(encoding="utf-8")))
            self.assertEqual(len(report["trace_files"]), 2)
            self.assertEqual(report["malformed_lines"], 3)
            self.assertEqual(report["coverage"], {"hit": 1, "total": 2, "percent": 50.0})
            self.assertEqual([item["replay_reasons"] for item in report["enabled_windows"]],
                             [{"finish": 2}, {"divert": 1}])
            self.assertEqual(report["excluded_window_count"], 4)
            candidates = report["excluded_candidates"]
            self.assertEqual([(item["source_pointer"], item["observations"]) for item in candidates],
                             [("/stitches/frequent/content", 2), ("/stitches/rare/content", 1)])
            self.assertEqual(candidates[0]["reason"], "hard-control-boundary:action")
            self.assertEqual(candidates[1]["reason"], "original-exclusion-reason")
            self.assertEqual(candidates[0]["window"], [0, 2])
            self.assertEqual(
                {item["match_status"] for item in report["unclassified"]},
                {"unknown_layout", "ambiguous_path", "unknown_path", "registered_path"},
            )
            shared = next(item for item in report["unclassified"] if item["match_status"] == "ambiguous_path")
            self.assertEqual(shared["candidate_windows"], [[0, 2], [2, 4]])
            text = (output / "branch-trace-summary.txt").read_text(encoding="utf-8")
            for fragment in ("1/2（50.0%）", "finish × 2", "观测 2", "ambiguous_path", "Example"):
                self.assertIn(fragment, text)
