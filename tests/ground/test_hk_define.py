"""Only an unambiguous local command can come from the report generator."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


GENERATOR = Path(__file__).resolve().parents[2] / "tools/ground/hk-report.py"
ENTRY = {"table": 3, "offset": 0, "parameter": "tm_uptime_s", "type": "u32"}


class DefineTests(unittest.TestCase):
    def generate(self, report, entries, *, name="tm", node=2, version=None):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "report.yaml"
            path.write_text(json.dumps({"node": node, "report": report, "name": name,
                                        "entries": entries}))
            flags = [] if version is None else ["--csp-version", str(version)]
            return subprocess.run([sys.executable, GENERATOR, *flags, str(path), "define"],
                                  text=True, capture_output=True, timeout=5)

    def test_local_command(self):
        result = self.generate(15, [ENTRY])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "hk define 15 3:0x00\n")

    def test_invalid_definition_prints_no_command(self):
        for report, entries in (("2 0", [ENTRY]), (16, [ENTRY]), (False, [ENTRY]),
                                (0, []), (0, [dict(ENTRY, table="2:3")]),
                                (0, [dict(ENTRY, offset=256)]), (0, [ENTRY] * 58)):
            with self.subTest(report=report, entries=entries[:1], count=len(entries)):
                result = self.generate(report, entries)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, "")
                self.assertNotIn("Traceback", result.stderr)

    def test_address_width_matches_the_link(self):
        for version, last in ((1, 30), (2, 16382)):
            for node in (last, last + 1):
                with self.subTest(version=version, node=node):
                    result = self.generate(0, [ENTRY], node=node, version=version)
                    self.assertEqual(result.returncode == 0, node == last, result.stderr)
                    self.assertEqual(bool(result.stdout), node == last)

    def test_labels_need_text(self):
        for value in (True, 123, ["tm"], "  "):
            for key in ("name", "parameter", "as"):
                with self.subTest(key=key, value=value):
                    entry = ENTRY if key == "name" else {**ENTRY, key: value}
                    name = value if key == "name" else "tm"
                    result = self.generate(0, [entry], name=name)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertEqual(result.stdout, "")
                    self.assertNotIn("Traceback", result.stderr)


if __name__ == "__main__":
    unittest.main()
