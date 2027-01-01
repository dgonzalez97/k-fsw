"""Keep pipe tables readable in GitHub and the generated manual."""

from pathlib import Path
import re
import runpy
import unittest
from xml.etree import ElementTree

ROOT = Path(__file__).resolve().parents[2]


def column_count(line):
    # GitHub splits even an inline code span at an unescaped pipe.
    row = line.strip().removeprefix("|").removesuffix("|")
    return len(re.split(r"(?<!\\)\|", row))


class ManualTables(unittest.TestCase):
    def test_large_print_matches_readme(self):
        generate = runpy.run_path(str(ROOT / "tools/docs/readme-tables.py"))["tables"]
        views = dict(generate())
        self.assertEqual(
            {p.name for p in views}, {"services.svg", "modules.svg", "tests.svg"}
        )
        for path, expected in views.items():
            with self.subTest(path=path):
                ElementTree.fromstring(expected)
                self.assertEqual(
                    path.read_text(encoding="utf-8"),
                    expected,
                    "Regenerate the README tables with python3 tools/docs/readme-tables.py",
                )

    def test_pipe_inside_arguments_must_be_escaped(self):
        self.assertEqual(column_count(r"| test | `on\|off` |"), 2)
        self.assertEqual(column_count("| test | `on|off` |"), 3)

    def test_each_table_row_matches_its_header(self):
        for path in [ROOT / "README.md", *(ROOT / "docs").rglob("*.md")]:
            columns = None
            fenced = False
            for number, line in enumerate(
                path.read_text(encoding="utf-8").splitlines(), 1
            ):
                line = line.lstrip()
                if line.startswith("```"):
                    fenced = not fenced
                if fenced or not line.startswith("|"):
                    columns = None
                    continue
                actual = column_count(line)
                if columns is None:
                    columns = actual
                self.assertEqual(actual, columns, f"{path.relative_to(ROOT)}:{number}")
