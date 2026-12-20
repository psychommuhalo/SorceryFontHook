from contextlib import redirect_stderr, redirect_stdout
from email.parser import BytesParser
from email.policy import default
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from io import BytesIO, StringIO
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
import unittest
from unittest.mock import patch
from urllib.request import ProxyHandler, build_opener
from zipfile import ZipFile, ZipInfo

from compiler.template_lab.__main__ import main
from compiler.template_lab.paratranz_api import (
    ParaTranzClient,
    ParaTranzError,
    _file_cache_signature,
    paratranz_status,
    pull_paratranz,
    restore_paratranz_shards,
)


PROJECT = "/api/projects/14173"
OLD = "2026-11-01T00:00:00Z"
NEW = "2026-11-02T00:00:00Z"
TOKEN_ENV = "SFH_TEST_PARATRANZ_TOKEN"


def row(key, translation="\u8bd1"):
    return {"key": key, "original": key, "translation": translation, "stage": 1}


def file_info(name, file_id=1, *, updated=NEW, translated=2):
    return {"id": file_id, "name": name, "updatedAt": updated, "total": 3,
            "translated": translated, "reviewed": 1, "disputed": 0}


def archive_bytes(entries):
    result = BytesIO()
    with ZipFile(result, "w") as archive:
        for name, rows, day in entries:
            archive.writestr(ZipInfo(name, (2026, 11, day, 0, 0, 0)), json.dumps(rows))
    return result.getvalue()


class ParaTranzApiTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory()))
        self.token = os.urandom(12).hex()
        self.enterContext(patch.dict(os.environ, {TOKEN_ENV: f"Bearer {self.token}"}))
        self.requests = []
        self.responses = {}
        self.sleeps = []
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                self.respond()

            def do_POST(self):
                self.respond()

            def respond(self):
                length = int(self.headers.get("Content-Length", 0))
                body = self.rfile.read(length)
                fixture.requests.append((self.command, self.path, self.headers, body))
                options = fixture.responses.get((self.command, self.path), [])
                code, headers, data = options.pop(0) if options else (404, {}, b"")
                self.send_response(code)
                for name, value in headers.items():
                    self.send_header(name, value)
                self.end_headers()
                self.wfile.write(data if isinstance(data, bytes) else json.dumps(data).encode())

        self.handler = Handler
        self.url = self.start_server()
        self.client = self.make_client(token_env=TOKEN_ENV)

    def start_server(self):
        server = ThreadingHTTPServer(("127.0.0.1", 0), self.handler)
        thread = Thread(target=server.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        return f"http://127.0.0.1:{server.server_port}"

    def make_client(self, **kwargs):
        return ParaTranzClient(**kwargs, api_root=self.url + "/api",
                              opener=build_opener(ProxyHandler({})), sleep=self.sleeps.append)

    def reply(self, method, path, data, *, code=200, headers=None):
        self.responses.setdefault((method, path), []).append((code, headers or {}, data))

    def local_json(self, relative, data):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(data), encoding="utf-8")
        return path

    def run_cli(self, command, *args):
        stdout, stderr = StringIO(), StringIO()
        with patch("compiler.template_lab.paratranz_api.ParaTranzClient", side_effect=self.make_client), \
                redirect_stdout(stdout), redirect_stderr(stderr):
            code = main([command, "--project-id", "14173", "--token-env", TOKEN_ENV, *map(str, args)])
        self.assertNotIn(self.token, stdout.getvalue() + stderr.getvalue())
        return code, stdout.getvalue(), stderr.getvalue()

    def test_status_fingerprint_progress_and_compare(self):
        source = [file_info("b.json", updated=OLD), dict(file_info("a.json", 2), modifiedAt=OLD)]
        for entries in (source, source[::-1], source, source):
            self.reply("GET", PROJECT, {"id": 14173})
            self.reply("GET", PROJECT + "/files", entries)
        report = self.root / "status.json"
        code, stdout, stderr = self.run_cli("paratranz-status", "--compare-feed", self.root / "absent.json",
                                            "--json-out", report)
        self.assertEqual(code, 0, stderr)
        status = json.loads(stdout)
        self.assertTrue(status["changed"])
        self.assertEqual(status, json.loads(report.read_bytes()))
        self.assertNotIn(self.token.encode(), report.read_bytes())
        self.assertRegex(status["paratranz_fingerprint"], r"^[0-9a-f]{64}$")
        self.assertEqual(status["progress"], {
            "total": 6, "translated": 4, "reviewed": 2, "disputed": 0, "percent": 66.7,
            "reviewed_percent": 33.3,
        })
        self.assertEqual(status["paratranz_updated_at"], "2026-11-02T00:00:00.000000Z")
        self.reply("GET", "/feed", status)
        code, stdout, stderr = self.run_cli("paratranz-status", "--compare-feed", self.url + "/feed")
        self.assertEqual(code, 0, stderr)
        self.assertFalse(json.loads(stdout)["changed"])
        self.assertIsNone(self.requests[-1][2].get("Authorization"))
        code, stdout, stderr = self.run_cli("paratranz-status", "--compare-feed", self.url + "/missing")
        self.assertEqual(code, 0, stderr)
        self.assertTrue(json.loads(stdout)["changed"])
        code, stdout, stderr = self.run_cli("paratranz-status", "--compare-feed", report)
        self.assertEqual(code, 0, stderr)
        self.assertFalse(json.loads(stdout)["changed"])

    def test_status_excludes_hidden_skeletons_and_invalidates_file_cache(self):
        def status(*files):
            self.reply("GET", PROJECT, {"id": 14173})
            self.reply("GET", PROJECT + "/files", files)
            return paratranz_status(self.client, 14173)

        visible = file_info("body.json", translated=57993)
        visible["total"] = 59262
        hidden = dict(visible, hidden=1269)
        before, after = status(visible), status(hidden)
        self.assertEqual(before["progress"]["percent"], 97.9)
        self.assertEqual(after["progress"]["percent"], 100.0)
        self.assertEqual(after["progress"]["hidden"], 1269)
        self.assertNotEqual(before["paratranz_fingerprint"], after["paratranz_fingerprint"])
        self.assertNotIn("hidden", _file_cache_signature(visible, "body.json"))
        self.assertEqual(_file_cache_signature(hidden, "body.json")["hidden"], 1269)
        self.assertEqual(status()["progress"]["percent"], 0.0)
        self.assertEqual(status(dict(hidden, hidden=59262, translated=0))["progress"]["percent"], 100.0)
        mixed = status(dict(file_info("a"), hidden=1), file_info("b", 2))
        self.assertEqual(mixed["progress"]["percent"], 80.0)
        self.assertEqual(status(dict(hidden, hidden=2000))["progress"]["percent"], 100.0)
        for invalid in (-1, True, 0.5, None, 59263):
            with self.subTest(hidden=invalid), self.assertRaises(ParaTranzError):
                status(dict(visible, hidden=invalid))

        summary = dict(file_info("review.json"), total=59462, hidden=1257, translated=58205, reviewed=909)
        checked = dict(summary, checked=5067)
        report = status(checked)
        self.assertEqual(report["progress"], {
            "total": 59462, "hidden": 1257, "translated": 58205, "checked": 5067, "reviewed": 909,
            "disputed": 0, "percent": 100.0, "checked_percent": 8.7, "reviewed_percent": 1.6,
        })
        changed = dict(checked, checked=5068)
        self.assertNotEqual(report["paratranz_fingerprint"], status(changed)["paratranz_fingerprint"])
        self.assertNotIn("checked", _file_cache_signature(summary, summary["name"]))
        self.assertNotEqual(_file_cache_signature(checked, checked["name"]),
                            _file_cache_signature(changed, changed["name"]))
        all_hidden = status(dict(checked, hidden=59462))["progress"]
        self.assertEqual((all_hidden["percent"], all_hidden["checked_percent"], all_hidden["reviewed_percent"]),
                         (100.0, 0.0, 0.0))
        for invalid in (-1, True, 0.5, None, 59463):
            with self.subTest(checked=invalid), self.assertRaises(ParaTranzError):
                status(dict(checked, checked=invalid))

    def test_artifact_trigger_poll_and_redirect_without_token(self):
        download_host = self.start_server().replace("127.0.0.1", "localhost")
        for date in (OLD, OLD, NEW):
            self.reply("GET", PROJECT + "/artifacts", {"page": 1, "pageSize": 50, "rowCount": 1,
                                                       "pageCount": 1, "results": [{"createdAt": date}]})
        self.reply("GET", PROJECT + "/files", [file_info("scene.csv")])
        self.reply("POST", PROJECT + "/artifacts", {"id": 10})
        self.reply("GET", PROJECT + "/artifacts/download", b"", code=302,
                   headers={"Location": download_host + "/archive"})
        self.reply("GET", "/archive", archive_bytes([
            ("utf8/scenes/scene.csv.json", [row("line")], 2), ("other/metadata.json", {}, 2),
        ]))
        target = self.root / "download"
        result = pull_paratranz(self.client, 14173, target, trigger_export=True)
        self.assertEqual(result["routes"], 1)
        self.assertEqual(self.sleeps, [3])
        self.assertEqual(json.loads((target / "scenes/scene.csv.json").read_bytes()), [row("line")])
        self.assertEqual({p.relative_to(target).as_posix() for p in target.rglob("*.json")},
                         {"scenes/scene.csv.json"})
        self.assertEqual(self.requests[-2][2]["Authorization"], f"Bearer {self.token}")
        self.assertIsNone(self.requests[-1][2].get("Authorization"))

    def test_artifact_pagination_uses_latest_from_all_pages(self):
        endpoint = PROJECT + "/artifacts"
        for page, date in ((1, OLD), (2, NEW)):
            path = endpoint if page == 1 else endpoint + "?page=2"
            self.reply("GET", path, {"page": page, "pageSize": 1, "rowCount": 2, "pageCount": 2,
                                     "results": [{"id": page, "createdAt": date}]})
        self.reply("GET", PROJECT + "/files", [file_info("scene.csv")])
        self.reply("GET", endpoint + "/download", archive_bytes([("utf8/scene.csv.json", [row("line")], 2)]))
        target = self.root / "download"
        pull_paratranz(self.client, 14173, target, trigger_export=True)
        self.assertEqual([request[1] for request in self.requests], [
            endpoint, endpoint + "?page=2", PROJECT + "/files", endpoint + "/download",
        ])
        self.assertEqual(json.loads((target / "scene.csv.json").read_bytes()), [row("line")])

    def test_api_paths_reject_external_urls(self):
        host = self.start_server()
        for path in (host + "/feed", "//" + host.removeprefix("http://") + "/feed"):
            with self.subTest(path=path), self.assertRaisesRegex(ParaTranzError, "invalid ParaTranz API path"):
                self.client.request(path)
        self.assertEqual(self.requests, [])

    def test_archive_rejects_path_traversal_before_publishing(self):
        self.reply("GET", PROJECT + "/artifacts", {"createdAt": NEW})
        self.reply("GET", PROJECT + "/artifacts/download", archive_bytes([
            ("utf8/valid.json", [row("valid")], 2), ("utf8/../../escape.json", [row("escape")], 2),
        ]))
        target = self.root / "download"
        before = self.local_json("download/valid.json", [row("local")]).read_bytes()
        result, _, error = self.run_cli("pull-paratranz", "--output-dir", target)
        self.assertEqual(result, 2)
        self.assertIn("unsafe ParaTranz path", error)
        self.assertEqual((target / "valid.json").read_bytes(), before)
        self.assertFalse((self.root / "escape.json").exists())

    def test_pull_keeps_latest_complete_generation_and_removes_stale_parts(self):
        entries = [
            ("utf8/S2/story.__ptpart-001-of-003.json.json", [row("incomplete")], 3),
            ("utf8/S2/story.__ptpart-001-of-002.json.json", [row("first")], 2),
            ("utf8/S2/story.__ptpart-002-of-002.json.json", [row("second")], 2),
            ("utf8/S2/story.json", [row("old complete")], 2),
        ]
        self.reply("GET", PROJECT + "/artifacts", {"createdAt": NEW})
        self.reply("GET", PROJECT + "/artifacts/download", archive_bytes(entries))
        self.reply("GET", PROJECT + "/files", [
            file_info("S2/story", 1, updated=OLD),
            file_info("S2/story.__ptpart-001-of-002.json", 2),
            file_info("S2/story.__ptpart-002-of-002.json", 3),
        ])
        target = self.root / "download"
        self.local_json("download/S2/story.__ptpart-001-of-003.json", [row("old part")])
        self.local_json("download/S2/story.json", [row("old full")])
        self.local_json("download/S2/unrelated.json", [row("keep")])
        result = pull_paratranz(self.client, 14173, target)
        self.assertEqual(result["removed_stale_files"], 2)
        self.assertEqual(sorted(p.name for p in (target / "S2").iterdir()), [
            "story.__ptpart-001-of-002.json", "story.__ptpart-002-of-002.json", "unrelated.json",
        ])

    def test_publish_failure_restores_the_previous_tree(self):
        old = {
            "S2/story.__ptpart-001-of-002.json": [row("old first")],
            "S2/story.__ptpart-002-of-002.json": [row("old second")],
            "unrelated.json": [row("keep")],
        }
        target = self.root / "download"
        for name, rows in old.items():
            self.local_json("download/" + name, rows)
        self.reply("GET", PROJECT + "/artifacts", {"createdAt": NEW})
        self.reply("GET", PROJECT + "/artifacts/download", archive_bytes([
            ("utf8/S2/story.json", [row("new")], 2),
        ]))
        replace = Path.replace
        failed = False

        def fail_install(source, destination):
            nonlocal failed
            if destination == target and not failed:
                failed = True
                self.assertFalse(target.exists())
                raise OSError("simulated publish failure")
            return replace(source, destination)

        with patch.object(Path, "replace", fail_install), self.assertRaisesRegex(OSError, "simulated publish failure"):
            pull_paratranz(self.client, 14173, target)
        self.assertEqual({p.relative_to(target).as_posix(): json.loads(p.read_bytes())
                          for p in target.rglob("*.json")}, old)

    def test_files_mode_adds_export_suffix_to_a_json_source(self):
        self.reply("GET", PROJECT + "/files", [file_info("S2/story.json")])
        self.reply("GET", PROJECT + "/files/1/translation", [row("line")])
        target = self.root / "download"
        pull_paratranz(self.client, 14173, target, mode="files")
        self.assertEqual(json.loads((target / "S2/story.json.json").read_bytes()), [row("line")])

    def test_files_mode_restores_shards(self):
        part1 = "S2/story.__ptpart-001-of-002.json"
        part2 = "S2/story.__ptpart-002-of-002.json"
        route = "S2/story.json"
        self.reply("GET", PROJECT + "/files", [file_info(part2, 2), file_info(part1)])
        self.reply("GET", PROJECT + "/files/1/translation",
                   {"translation": [dict(row("first"), id=41, context=None)]})
        self.reply("GET", PROJECT + "/files/2/translation",
                   b"\xef\xbb\xbf" + json.dumps([row("second")]).encode())
        target = self.root / "download"
        report = self.root / "pull-report.json"
        code, _, stderr = self.run_cli("pull-paratranz", "--mode", "files", "--restore-shards",
                                       "--output-dir", target, "--report-out", report)
        self.assertEqual(code, 0, stderr)
        self.assertEqual(json.loads(report.read_bytes())["routes"], 1)
        self.assertTrue((target / route).read_bytes().startswith(b"["))
        self.assertEqual(json.loads((target / route).read_bytes()), [row("first"), row("second")])
        self.local_json("parts/" + part1, [row("first")])
        self.local_json("parts/" + part2, [row("second")])
        restore_paratranz_shards(self.root / "parts", target)
        self.assertEqual(json.loads((target / route).read_bytes()), [row("first"), row("second")])

    def test_strip_context_preserves_translation_and_separates_cached_outputs(self):
        target = self.root / "output"
        cache = self.root / "cache"
        record = dict(row("line", "  译文  "), context="校对说明")
        for strip, gets in ((False, 1), (True, 1), (True, 0), (False, 0)):
            self.reply("GET", PROJECT + "/files", [file_info("S2/story.csv")])
            if gets:
                self.reply("GET", PROJECT + "/files/1/translation", [dict(record, id=42)])
            args = ["--strip-context"] if strip else []
            code, output, error = self.run_cli("pull-paratranz", "--output-dir", target,
                                               "--cache-dir", cache, "--mode", "files", *args)
            self.assertEqual(code, 0, error)
            self.assertEqual(json.loads(output)["downloaded_files"], gets)
            expected = {key: value for key, value in record.items() if not strip or key != "context"}
            self.assertEqual(json.loads((target / "S2/story.csv.json").read_bytes()), [expected])

    def test_files_mode_cache_dir_skips_unchanged_and_fetches_only_modified(self):
        cache_dir = self.root / "pt-cache"
        target = self.root / "download"
        self.reply("GET", PROJECT + "/files", [
            file_info("S1/a.csv", 1, updated="2026-12-07T00:00:00Z", translated=1),
            file_info("S1/b.csv", 2, updated="2026-12-07T00:00:00Z", translated=1),
        ])
        self.reply("GET", PROJECT + "/files/1/translation", [row("k1", "一")])
        self.reply("GET", PROJECT + "/files/2/translation", [row("k2", "二")])
        first = pull_paratranz(self.client, 14173, target, mode="files", cache_dir=cache_dir)
        self.assertEqual(first["downloaded_files"], 2)
        self.assertEqual(first["cached_files"], 0)
        self.assertEqual(json.loads((target / "S1/a.csv.json").read_bytes()), [row("k1", "一")])
        self.assertEqual(json.loads((target / "S1/b.csv.json").read_bytes()), [row("k2", "二")])

        # Second pull: only file 2 changed -> file 1 served from cache without any GET!
        self.requests.clear()
        self.reply("GET", PROJECT + "/files", [
            file_info("S1/a.csv", 1, updated="2026-12-07T00:00:00Z", translated=1),
            file_info("S1/b.csv", 2, updated="2026-12-07T01:00:00Z", translated=1),
        ])
        self.reply("GET", PROJECT + "/files/2/translation", [row("k2", "二改")])
        second = pull_paratranz(self.client, 14173, target, mode="files", cache_dir=cache_dir)
        self.assertEqual(second["downloaded_files"], 1)
        self.assertEqual(second["cached_files"], 1)
        self.assertEqual([url for _, url, _, _ in self.requests], [
            PROJECT + "/files",
            PROJECT + "/files/2/translation",
        ])
        self.assertEqual(json.loads((target / "S1/a.csv.json").read_bytes()), [row("k1", "一")])
        self.assertEqual(json.loads((target / "S1/b.csv.json").read_bytes()), [row("k2", "二改")])

    def test_files_mode_preserves_existing_exchange_json_suffixes(self):
        target = self.root / "download"
        self.reply("GET", PROJECT + "/files", [
            file_info("模版句/Sorcery1/Sorcery1_Localization.csv.json", 1),
            file_info("模版句/Sorcery1/Sorcery1_trans.json.json", 2),
            file_info("模版句/common/native_ui.json", 3),
        ])
        self.reply("GET", PROJECT + "/files/1/translation", [row("k1", "甲")])
        self.reply("GET", PROJECT + "/files/2/translation", [row("k2", "乙")])
        self.reply("GET", PROJECT + "/files/3/translation", [row("k3", "丙")])
        pull_paratranz(self.client, 14173, target, mode="files")
        self.assertEqual(
            sorted(p.relative_to(target).as_posix() for p in target.rglob("*.json")),
            [
                "模版句/Sorcery1/Sorcery1_Localization.csv.json",
                "模版句/Sorcery1/Sorcery1_trans.json.json",
                "模版句/common/native_ui.json.json",
            ],
        )

    def test_push_plan_and_multipart_create_and_updates(self):
        source = [{"key": "line", "original": "Line"}]
        self.local_json("upload/existing.csv.json", source)
        self.local_json("upload/folder/new.json", source)
        target = self.root / "upload"
        for _ in range(3):
            self.reply("GET", PROJECT + "/files", [file_info("existing.csv", 7)])
        code, stdout, stderr = self.run_cli("push-paratranz", "--input-dir", target)
        self.assertEqual(code, 0, stderr)
        self.assertFalse(json.loads(stdout)["applied"])
        self.assertEqual([request[0] for request in self.requests], ["GET"])
        self.reply("POST", PROJECT + "/files/7", {"file": {"id": 7}})
        self.reply("POST", PROJECT + "/files", {"file": {"id": 8}})
        code, stdout, stderr = self.run_cli("push-paratranz", "--input-dir", target, "--apply")
        self.assertEqual(code, 0, stderr)
        self.assertTrue(all(file["ok"] for file in json.loads(stdout)["files"]))
        for index, (method, url, headers, data) in enumerate(self.requests[-2:]):
            self.assertEqual(method, "POST")
            self.assertEqual(url, PROJECT + ("/files/7" if index == 0 else "/files"))
            form = BytesParser(policy=default).parsebytes(
                f'Content-Type: {headers["Content-Type"]}\r\n\r\n'.encode() + data
            )
            fields = {part.get_param("name", header="content-disposition"): part for part in form.iter_parts()}
            self.assertEqual(fields["file"].get_filename(), "existing.csv.json" if index == 0 else "new.json")
            self.assertEqual(json.loads(fields["file"].get_payload(decode=True)), source)
            if index == 1:
                self.assertEqual(fields["path"].get_payload(decode=True), b"folder/")
            self.assertNotIn(self.token.encode(), data)
        self.reply("POST", PROJECT + "/files/7/translation", {"status": "unchanged"})
        self.reply("POST", PROJECT + "/files", {"message": self.token}, code=400)
        code, stdout, _ = self.run_cli("push-paratranz", "--input-dir", target, "--apply", "--mode", "translation")
        self.assertEqual(code, 1)
        self.assertEqual([file["ok"] for file in json.loads(stdout)["files"]], [True, False])
        self.assertEqual(self.requests[-2][1], PROJECT + "/files/7/translation")

    def test_push_empty_create_is_reported_as_failure(self):
        self.local_json("upload/empty.json", [])
        self.reply("GET", PROJECT + "/files", [])
        self.reply("POST", PROJECT + "/files", b"", code=204)
        code, stdout, _ = self.run_cli("push-paratranz", "--input-dir", self.root / "upload", "--apply")
        self.assertEqual(code, 1)
        self.assertFalse(json.loads(stdout)["files"][0]["ok"])

    def test_retry_is_bounded_and_errors_exclude_token(self):
        self.reply("GET", PROJECT, self.token, code=429)
        self.reply("GET", PROJECT, self.token, code=502)
        self.reply("GET", PROJECT, self.token, code=503)
        self.reply("GET", PROJECT, {"id": 14173})
        self.assertEqual(self.client.get("/projects/14173"), {"id": 14173})
        self.assertEqual(self.sleeps, [1, 2, 4])
        for _ in range(4):
            self.reply("GET", PROJECT, self.token, code=504)
        with self.assertRaisesRegex(ParaTranzError, "HTTP 504") as error:
            self.client.get("/projects/14173")
        self.assertNotIn(self.token, str(error.exception))
        self.assertEqual(self.sleeps, [1, 2, 4, 1, 2, 4])
        self.assertEqual(len(self.requests), 8)
        with patch.dict(os.environ, {TOKEN_ENV: self.token}):
            self.reply("GET", PROJECT, {"id": 14173})
            self.make_client(token_env=TOKEN_ENV).get("/projects/14173")
        self.assertEqual(self.requests[-1][2]["Authorization"], f"Bearer {self.token}")
