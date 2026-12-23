from __future__ import annotations

import importlib.util
import json
from fnmatch import fnmatchcase
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

PACKAGE_DIR = Path(__file__).resolve().parents[1] / "review-script"
spec = importlib.util.spec_from_file_location("build_userscript", PACKAGE_DIR / "build_userscript.py")
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)


EXPECTED_USERSCRIPT_VERSION = "0.4.24"
EXPECTED_MODULES = (
    "15-core.js",
    "20-api.js",
    "25-routes.js",
    "28-topology.js",
    "30-sentences.js",
    "40-flow.js",
    "45-site.js",
    "46-layout.js",
    "47-popout.js",
    "48-export.js",
    "49-owner.js",
    "49-assignment-ui.js",
    "49-writeback.js",
    "50-ui-panel.js",
    "51-ui-writeback.js",
    "52-ui-settings.js",
)


class BuildUserscriptTests(unittest.TestCase):
    def test_release_constants_match_install_contract(self):
        self.assertEqual(builder.USERSCRIPT_VERSION, EXPECTED_USERSCRIPT_VERSION)
        self.assertEqual(builder.MODULES, EXPECTED_MODULES)

    def _modules(self, root: Path) -> None:
        for name in builder.MODULES:
            marker = f"// sorcery-paratranz-review:module={Path(name).stem}"
            (root / name).write_text(f"{marker}\nwindow.__{Path(name).stem} = true;\n", encoding="utf-8")

    def _assert_spa_entry_urls_match(self, metadata: str) -> None:
        match_patterns = [
            line.split("@match", 1)[1].strip()
            for line in metadata.splitlines()
            if line.startswith("//") and "@match" in line
        ]
        for entry_url in (
            "https://paratranz.cn/",
            "https://paratranz.cn/projects",
            "https://paratranz.cn/projects/999/files",
            "https://paratranz.cn/projects/14173/strings?file=17",
        ):
            with self.subTest(entry_url=entry_url):
                self.assertTrue(
                    any(fnmatchcase(entry_url, pattern) for pattern in match_patterns),
                    f"userscript must load before SPA navigation from {entry_url}",
                )
        self.assertFalse(any(
            fnmatchcase("https://example.test/projects/14173/strings", pattern)
            for pattern in match_patterns
        ))

    def test_default_metadata_matches_site_entry_before_spa_project_navigation(self):
        with tempfile.TemporaryDirectory() as temporary:
            self._assert_spa_entry_urls_match(builder.resolve_metadata(Path(temporary)))

    def test_repository_metadata_matches_site_entry_before_spa_project_navigation(self):
        source_dir = PACKAGE_DIR / "userscript"
        metadata = builder.resolve_metadata(source_dir)
        self._assert_spa_entry_urls_match(metadata)
        self.assertEqual([line.split()[-1] for line in metadata.splitlines() if "@version" in line],
                         [EXPECTED_USERSCRIPT_VERSION])

    def test_combines_metadata_and_modules_in_order_deterministically(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._modules(root)
            output = builder.build_userscript(root)
            first = output.read_bytes()
            output2 = builder.build_userscript(root)
            self.assertEqual(output, output2)
            self.assertEqual(first, output2.read_bytes())
            text = output.read_text(encoding="utf-8")
            self.assertTrue(text.startswith("// ==UserScript==\n"))
            self.assertEqual(text.count("// ==UserScript=="), 1)
            self.assertEqual(text.count("// ==/UserScript=="), 1)
            self.assertIn(f"// @version      {builder.USERSCRIPT_VERSION}", text)
            self.assertIn(f"const VERSION = '{builder.USERSCRIPT_VERSION}';", text)
            positions = [text.index(f"/* ---- {name} ---- */") for name in builder.MODULES]
            self.assertEqual(positions, sorted(positions))
            self.assertEqual(output.name, builder.OUTPUT_NAME)
            self.assertTrue(text.endswith("\n"))

    def test_uses_explicit_metadata_template_and_strips_module_headers(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._modules(root)
            template = root / "my.metadata"
            template.write_text(
                "\n \t// ==UserScript==\n// @name Custom\n// @match https://example.test/*\n"
                "// @version 1.0.0\n// ==/UserScript==\n \t\n",
                encoding="utf-8",
            )
            module = root / builder.MODULES[0]
            body = module.read_text(encoding="utf-8")
            module.write_text("// ==UserScript==\n// @name Module\n// ==/UserScript==\n" + body, encoding="utf-8")
            output = builder.build_userscript(root, metadata=template)
            text = output.read_text(encoding="utf-8")
            self.assertIn("// @name Custom", text)
            self.assertNotIn("@name Sorcery ParaTranz", text)
            self.assertEqual(text.count("// ==UserScript=="), 1)
            self.assertEqual([line.split()[-1] for line in text.splitlines() if "@version" in line],
                             [EXPECTED_USERSCRIPT_VERSION])
            self.assertNotIn("// @name Module", text)
            self.assertIn(body, text)

    def test_metadata_garbage_is_rejected_without_replacing_previous_bundle(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._modules(root)
            template = root / "metadata.template"
            directives = "// @name Custom\n// @match https://example.test/*\n"
            template.write_text(directives, encoding="utf-8")
            output = builder.build_userscript(root)
            previous = output.read_bytes()
            self.assertTrue(previous.startswith(b"// ==UserScript==\n// @name Custom\n"))
            template.write_text("junk// ==UserScript==\n" + directives + "// ==/UserScript==", encoding="utf-8")
            with self.assertRaisesRegex(builder.UserscriptBuildError, "^unexpected content before userscript metadata$"):
                builder.build_userscript(root)
            self.assertEqual(output.read_bytes(), previous)
            for header in (directives, "// ==UserScript==\n" + directives + "// ==/UserScript=="):
                for tail in ("window.unexpected = true;", "\n// extra content", "\nBearer abcdefghijklmnopqrstuvwxyz012345"):
                    with self.subTest(header=header, tail=tail):
                        template.write_text(header + tail, encoding="utf-8")
                        with self.assertRaises(builder.UserscriptBuildError) as error:
                            builder.build_userscript(root)
                        self.assertNotIn(tail.strip(), str(error.exception))
                        self.assertEqual(output.read_bytes(), previous)

    def test_rejects_missing_module_marker_and_embedded_token(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._modules(root)
            (root / builder.MODULES[1]).write_text("window.bad = true;\n", encoding="utf-8")
            with self.assertRaises(builder.UserscriptBuildError):
                builder.build_userscript(root)
            self._modules(root)
            (root / builder.MODULES[0]).write_text(
                f"// sorcery-paratranz-review:module={Path(builder.MODULES[0]).stem}\nconst token = 'Bearer abcdefghijklmnopqrstuvwxyz012345';\n",
                encoding="utf-8",
            )
            with self.assertRaises(builder.UserscriptBuildError):
                builder.build_userscript(root)

    def test_cli_builds_requested_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._modules(root)
            output = root / "nested" / "review.user.js"
            self.assertEqual(builder.main(["--source-dir", str(root), "--output", str(output)]), 0)
            self.assertTrue(output.is_file())

    def test_default_build_ignores_adjacent_project_index(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "userscript"
            source.mkdir()
            self._modules(source)
            index = {"schema": "sorcery-review-index/v1", "rows": [{
                "relative_path": "Sorcery1/templates.json", "key": "must-not-embed-this-row",
                "original": "Example", "members": [],
            }]}
            (root / "review-index.json").write_text(json.dumps(index), encoding="utf-8")
            with patch.object(builder, "DEFAULT_SOURCE_DIR", source):
                text = builder.build_userscript().read_text(encoding="utf-8")
            self.assertNotIn("must-not-embed-this-row", text)
            self.assertNotIn("SorceryParaTranzReviewIndex =", text)

    def test_bundle_stays_compact(self):
        source_dir = PACKAGE_DIR / "userscript"
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / builder.OUTPUT_NAME
            builder.build_userscript(source_dir, output)
            self.assertLess(output.stat().st_size, builder.MAX_BUNDLE_BYTES)

    def test_oversized_utf8_bundle_does_not_replace_existing_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._modules(root)
            output = root / "existing.user.js"
            output.write_text("existing bundle", encoding="utf-8")
            (root / builder.MODULES[0]).write_text(
                f"// sorcery-paratranz-review:module={Path(builder.MODULES[0]).stem}\n/*" + "汉" * (builder.MAX_BUNDLE_BYTES // 3) + "*/",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(builder.UserscriptBuildError, "below 2 MB"):
                builder.build_userscript(root, output)
            self.assertEqual(output.read_text(encoding="utf-8"), "existing bundle")

    def test_checked_in_bundle_matches_fresh_build(self):
        source_dir = PACKAGE_DIR / "userscript"
        checked_in_bundle = source_dir / builder.OUTPUT_NAME
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / builder.OUTPUT_NAME
            builder.build_userscript(source_dir, output)
            self.assertEqual(output.read_bytes(), checked_in_bundle.read_bytes())
            text = output.read_text(encoding="utf-8")
            self.assertIn(f"// @version      {EXPECTED_USERSCRIPT_VERSION}", text)
            self.assertIn(f"const VERSION = '{EXPECTED_USERSCRIPT_VERSION}';", text)
            self.assertIn("__SORCERY_PARATRANZ_REVIEW_RUNTIME__", text)
            self.assertIn("[Sorcery ParaTranz] userscript loaded", text)
            for name in EXPECTED_MODULES:
                self.assertIn(f"/* ---- {name} ---- */", text)
            self.assertNotIn("0.1.19", text)


if __name__ == "__main__":
    unittest.main()

