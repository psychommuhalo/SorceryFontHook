from __future__ import annotations

from fnmatch import fnmatchcase
import importlib.util
import json
from pathlib import Path
import re
import unittest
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
    "28-topology-delta.js",
    "30-sentences.js",
    "40-flow.js",
    "45-site.js",
    "46-layout.js",
    "47-popout.js",
    "49-structured-edit.js",
    "50-ui-panel.js",
    "51-ui-writeback.js",
    "52-ui-settings.js",
)


class BuildUserscriptTests(unittest.TestCase):
    def setUp(self):
        self.root = PACKAGE_DIR / "tests" / "virtual-userscript"
        self.files: dict[Path, str] = {}
        self.enterContext(patch.object(Path, "mkdir", autospec=True))
        self.enterContext(patch.object(Path, "write_text", autospec=True, side_effect=self._write_text))
        for method, read_virtual in (
            ("is_file", lambda path: True),
            ("read_text", self.files.__getitem__),
        ):
            real_method = getattr(Path, method)

            def read(path, *args, real=real_method, virtual=read_virtual, **kwargs):
                return virtual(path) if path in self.files else real(path, *args, **kwargs)

            self.enterContext(patch.object(Path, method, autospec=True, side_effect=read))

    def _write_text(self, path, text, *, encoding, newline):
        self.assertEqual(encoding, "utf-8")
        self.assertEqual(newline, "\n")
        self.files[path] = text
        return len(text)

    def test_release_constants_match_install_contract(self):
        self.assertEqual(builder.USERSCRIPT_VERSION, EXPECTED_USERSCRIPT_VERSION)
        self.assertEqual(builder.MODULES, EXPECTED_MODULES)
        self.assertEqual(builder.MAX_BUNDLE_BYTES, 220_000)

    def _modules(self, root: Path) -> None:
        for name in EXPECTED_MODULES:
            marker = f"// sorcery-paratranz-review:module={Path(name).stem}"
            self.files[root / name] = f"{marker}\n// {name}\n"

    def _assert_spa_entry_urls_match(self, metadata: str) -> None:
        connections = re.findall(r"^//[ \t]*@connect\b(.*)$", metadata, re.MULTILINE)
        self.assertEqual([value.strip() for value in connections], ["paratranz.cn"])
        self.assertNotIn("github.com", metadata.lower())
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
        self._assert_spa_entry_urls_match(builder.resolve_metadata(self.root))

    def test_repository_metadata_matches_site_entry_before_spa_project_navigation(self):
        source_dir = PACKAGE_DIR / "userscript"
        metadata = builder.resolve_metadata(source_dir)
        self._assert_spa_entry_urls_match(metadata)
        self.assertEqual([line.split()[-1] for line in metadata.splitlines() if "@version" in line],
                         [EXPECTED_USERSCRIPT_VERSION])

    def test_combines_metadata_and_modules_in_order_deterministically(self):
        self._modules(self.root)
        output = builder.build_userscript(self.root)
        first = self.files[output].encode("utf-8")
        output2 = builder.build_userscript(self.root)
        self.assertEqual(output, output2)
        text = self.files[output2]
        self.assertEqual(first, text.encode("utf-8"))
        self.assertTrue(text.startswith("// ==UserScript==\n"))
        self.assertEqual(text.count("// ==UserScript=="), 1)
        self.assertEqual(text.count("// ==/UserScript=="), 1)
        self.assertIn(f"// @version      {EXPECTED_USERSCRIPT_VERSION}", text)
        self.assertIn(f"const VERSION = '{EXPECTED_USERSCRIPT_VERSION}';", text)
        positions = [text.index(f"/* ---- {name} ---- */") for name in EXPECTED_MODULES]
        self.assertEqual(positions, sorted(positions))
        self.assertEqual(output.name, builder.OUTPUT_NAME)
        self.assertTrue(text.endswith("\n"))

    def test_uses_explicit_metadata_template_and_strips_module_headers(self):
        self._modules(self.root)
        template = self.root / "my.metadata"
        self.files[template] = (
            "\n \t// ==UserScript==\n// @name Custom\n// @match https://example.test/*\n"
            "// @version 1.0.0\n// ==/UserScript==\n \t\n"
        )
        module = self.root / EXPECTED_MODULES[0]
        body = self.files[module]
        self.files[module] = "// ==UserScript==\n// @name Module\n// ==/UserScript==\n" + body
        output = builder.build_userscript(self.root, metadata=template)
        text = self.files[output]
        self.assertIn("// @name Custom", text)
        self.assertNotIn("@name Sorcery ParaTranz", text)
        self.assertEqual(text.count("// ==UserScript=="), 1)
        self.assertEqual([line.split()[-1] for line in text.splitlines() if "@version" in line],
                         [EXPECTED_USERSCRIPT_VERSION])
        self.assertNotIn("// @name Module", text)
        self.assertIn(body, text)

    def test_metadata_garbage_is_rejected_without_replacing_previous_bundle(self):
        self._modules(self.root)
        template = self.root / "metadata.template"
        directives = "// @name Custom\n// @match https://example.test/*\n"
        self.files[template] = directives
        output = builder.build_userscript(self.root)
        previous = self.files[output]
        self.assertTrue(previous.startswith("// ==UserScript==\n// @name Custom\n"))
        self.files[template] = "junk// ==UserScript==\n" + directives + "// ==/UserScript=="
        with self.assertRaisesRegex(builder.UserscriptBuildError, "^unexpected content before userscript metadata$"):
            builder.build_userscript(self.root)
        self.assertEqual(self.files[output], previous)
        for header in (directives, "// ==UserScript==\n" + directives + "// ==/UserScript=="):
            for tail in ("window.unexpected = true;", "\n// extra content", "\nBearer abcdefghijklmnopqrstuvwxyz012345"):
                with self.subTest(header=header, tail=tail):
                    self.files[template] = header + tail
                    with self.assertRaises(builder.UserscriptBuildError) as error:
                        builder.build_userscript(self.root)
                    self.assertNotIn(tail.strip(), str(error.exception))
                    self.assertEqual(self.files[output], previous)

    def test_rejects_missing_module_marker_and_embedded_token(self):
        self._modules(self.root)
        self.files[self.root / EXPECTED_MODULES[1]] = "window.bad = true;\n"
        with self.assertRaisesRegex(builder.UserscriptBuildError, "module marker is missing"):
            builder.build_userscript(self.root)
        self._modules(self.root)
        module = self.root / EXPECTED_MODULES[0]
        self.files[module] += "const token = 'Bearer abcdefghijklmnopqrstuvwxyz012345';\n"
        with self.assertRaisesRegex(builder.UserscriptBuildError, "token-like credential"):
            builder.build_userscript(self.root)

    def test_cli_builds_requested_output(self):
        self._modules(self.root)
        output = self.root / "nested" / "review.user.js"
        self.assertEqual(builder.main(["--source-dir", str(self.root), "--output", str(output)]), 0)
        self.assertTrue(self.files[output].startswith("// ==UserScript==\n"))

    def test_default_build_ignores_adjacent_project_index(self):
        source = self.root / "userscript"
        self._modules(source)
        index = {"schema": "sorcery-review-index/v1", "rows": [{
            "relative_path": "Sorcery1/templates.json", "key": "must-not-embed-this-row",
            "original": "Example", "members": [],
        }]}
        self.files[self.root / "review-index.json"] = json.dumps(index)
        with patch.object(builder, "DEFAULT_SOURCE_DIR", source):
            text = self.files[builder.build_userscript()]
        self.assertNotIn("must-not-embed-this-row", text)
        self.assertNotIn("SorceryParaTranzReviewIndex =", text)

    def test_bundle_stays_compact(self):
        checked_in = PACKAGE_DIR / "userscript" / builder.OUTPUT_NAME
        self.assertLess(checked_in.stat().st_size, builder.MAX_BUNDLE_BYTES)

    def test_oversized_utf8_bundle_does_not_replace_existing_output(self):
        self._modules(self.root)
        output = self.root / "existing.user.js"
        self.files[output] = "existing bundle"
        self.files[self.root / EXPECTED_MODULES[0]] += "/*" + "汉" * (220_000 // 3 + 1) + "*/"
        with self.assertRaisesRegex(builder.UserscriptBuildError, "^userscript bundle exceeds 220 KB$"):
            builder.build_userscript(self.root, output)
        self.assertEqual(self.files[output], "existing bundle")

    def test_checked_in_bundle_matches_fresh_build(self):
        source_dir = PACKAGE_DIR / "userscript"
        checked_in_bundle = source_dir / builder.OUTPUT_NAME
        output = self.root / builder.OUTPUT_NAME
        builder.build_userscript(source_dir, output)
        text = self.files[output]
        self.assertLess(len(text.encode("utf-8")), builder.MAX_BUNDLE_BYTES)
        self.assertEqual(text.encode("utf-8"), checked_in_bundle.read_bytes())
        self._assert_spa_entry_urls_match(text.split("// ==/UserScript==", 1)[0])
        self.assertNotIn("github.com", text.lower())
        self.assertIn(f"// @version      {EXPECTED_USERSCRIPT_VERSION}", text)
        self.assertIn(f"const VERSION = '{EXPECTED_USERSCRIPT_VERSION}';", text)
        self.assertIn("__SORCERY_PARATRANZ_REVIEW_RUNTIME__", text)
        self.assertIn("[Sorcery ParaTranz] userscript loaded", text)
        for name in EXPECTED_MODULES:
            self.assertIn(f"/* ---- {name} ---- */", text)
        self.assertNotIn("0.1.19", text)


if __name__ == "__main__":
    unittest.main()

