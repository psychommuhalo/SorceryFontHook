from __future__ import annotations

import ast
import subprocess
import sys
import unittest
from graphlib import TopologicalSorter
from importlib.util import resolve_name
from pathlib import Path


REPOSITORY_ROOT = Path(__file__).resolve().parents[1]


class LocalizationImportImportTests(unittest.TestCase):
    def test_tools_import_graph_is_acyclic(self) -> None:
        modules = {
            ".".join(path.relative_to(REPOSITORY_ROOT).with_suffix("").parts): path
            for folder in ("tools", "packages/packager", "packages/template_lab")
            for path in (REPOSITORY_ROOT / folder).rglob("*.py")
        }
        names = {name: name for name in modules}
        names.update({name.removesuffix(".__init__"): name for name in modules if name.endswith(".__init__")})
        graph = TopologicalSorter()
        for name, path in modules.items():
            imports = set()
            for node in ast.walk(ast.parse(path.read_text(encoding="utf-8-sig"))):
                if isinstance(node, ast.Import):
                    imports.update(alias.name for alias in node.names)
                elif isinstance(node, ast.ImportFrom):
                    base = resolve_name("." * node.level + (node.module or ""), name.rpartition(".")[0])
                    for alias in node.names:
                        child = f"{base}.{alias.name}"
                        imports.update((child, base))
            for target in imports:
                if name.startswith("packages.packager."):
                    self.assertFalse({"template_lab", "paratranz_review", "paratranz-review"} & set(target.split(".")),
                                     f"{name} imports {target}")
                dependency = names.get(target) or names.get(f"tools.{target}")
                if dependency:
                    graph.add(name, dependency)
        graph.prepare()

    def test_package_import_resolves_body_inventory_in_fresh_interpreter(self) -> None:
        completed = subprocess.run(
            [
                sys.executable,
                "-c",
                (
                    "import packages.template_lab; "
                    "from packages.template_lab.body_render_inventory "
                    "import _assemble_body_render_inventory"
                ),
            ],
            cwd=REPOSITORY_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )

        self.assertEqual(completed.returncode, 0, completed.stderr)


if __name__ == "__main__":
    unittest.main()
