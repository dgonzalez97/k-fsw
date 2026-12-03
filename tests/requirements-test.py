#!/usr/bin/env python3
"""Exercise requirement schema and test reference failures."""

import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[1]
TOOL = REPO / 'tools/requirement_trace.py'


class Requirements(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-requirements-')
        self.addCleanup(temporary.cleanup)
        self.path = Path(temporary.name) / 'requirements.json'
        self.spec = json.loads((REPO / 'tests/requirements/release/requirements.json').read_text())

    def check(self, raw=None):
        self.path.write_text(json.dumps(self.spec) if raw is None else raw)
        return subprocess.run([sys.executable, str(TOOL), str(self.path)],
                              capture_output=True, text=True, check=False)

    def test_valid(self):
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('PASS', result.stdout)

    def test_invalid_schema(self):
        for spec in ({}, {'version': True, 'requirements': []},
                     {'version': 2, 'requirements': []},
                     {'version': 1, 'requirements': []}):
            with self.subTest(spec=spec):
                self.spec = spec
                self.assertEqual(self.check().returncode, 1)

    def test_invalid_requirement(self):
        original = copy.deepcopy(self.spec)
        for field, value in (('id', 'bad'), ('description', ' '), ('verification', []),
                             ('verification', [{'kind': 'flight', 'test': 'tests/release-test.py'}]),
                             ('extra', 'ignored')):
            with self.subTest(field=field, value=value):
                self.spec = copy.deepcopy(original)
                self.spec['requirements'][0][field] = value
                self.assertEqual(self.check().returncode, 1)

    def test_missing_field(self):
        del self.spec['requirements'][0]['verification']
        self.assertEqual(self.check().returncode, 1)

    def test_duplicate_identifier(self):
        self.spec['requirements'].append(self.spec['requirements'][0])
        result = self.check()
        self.assertEqual(result.returncode, 1)
        self.assertIn('duplicate requirement', result.stderr)

    def test_invalid_test_reference(self):
        for name in ('tests/missing.py', 'tests/../tools/release.py', '/etc/passwd',
                     'tests/ground', 'tests//release-test.py'):
            with self.subTest(name=name):
                self.spec['requirements'][0]['verification'][0]['test'] = name
                result = self.check()
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertNotIn('PASS', result.stdout)

    def test_invalid_json_and_duplicate_keys(self):
        for raw in ('{', '{"version":1,"version":1,"requirements":[]}'):
            with self.subTest(raw=raw):
                self.assertEqual(self.check(raw).returncode, 1)

    def test_missing_file(self):
        result = subprocess.run([sys.executable, str(TOOL), str(self.path)],
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 1)


if __name__ == '__main__':
    unittest.main()
