#!/usr/bin/env python3
"""Check resource-report denominators and missing-evidence behavior."""

import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location('metrics', REPO / 'tools/ci/metrics.py')
metrics = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(metrics)


class Metrics(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        for name in metrics.REPOS:
            directory = self.root / name
            if name == 'k-fsw':
                directory /= 'app/src'
            directory.mkdir(parents=True)
            (directory / 'sample.c').write_text('int test(int x) { if (x) return 1; return 0; }\n')
        self.log = self.root / 'native.log'
        self.log.write_text('@READY uptime_ms=0\nthreads: 2 read, 1 unmeasured\n'
                            'tightest: 216 of 256 bytes on idle\n')

    def test_runtime_keeps_unknowns_and_denominators(self):
        report = metrics.runtime_report(self.log)
        self.assertEqual(report['threads_enumerated']['numerator'], 2)
        self.assertEqual(report['threads_enumerated']['denominator'], 3)
        self.assertIsNone(report['threads_ran']['numerator'])
        self.assertEqual(report['threads_ran']['denominator'], 3)
        self.assertEqual(report['stack_margin']['status'], 'not measured')
        self.assertEqual(report['simulator_stack_margin']['numerator'], 216)
        self.assertEqual(report['simulator_stack_margin']['denominator'], 256)

    def test_missing_is_not_zero(self):
        report = metrics.runtime_report(None)
        for row in report.values():
            self.assertEqual(row['status'], 'not measured')
            self.assertIsNone(row['numerator'])
            self.assertIsNone(row['denominator'])

    def test_invalid_or_ambiguous_evidence_is_rejected(self):
        for text in ('', 'kernel: command not found', self.log.read_text() * 2,
                     '@READY\nthreads: 1 read, 0 unmeasured\ntightest: 300 of 256 bytes on idle',
                     '@READY\nthreads: 0 read, 3 unmeasured\ntightest: 0 of 0 bytes on idle'):
            self.log.write_text(text)
            with self.assertRaises(ValueError):
                metrics.runtime_report(self.log)

    def test_source_scan_excludes_comments_literals_and_vendor_code(self):
        source = self.root / 'kfsw-services/sample.c'
        source.write_text('/* malloc(1); */\nchar *s = "k_malloc(2)";\n'
                          'void run(void) { k_malloc(3); }\n'
                          'K_THREAD_DEFINE(worker, 1024, run);\n'
                          'void create(void) { k_thread_create(&dynamic, stack); }\n')
        vendor = source.parent / 'third_party'
        vendor.mkdir()
        (vendor / 'ignored.c').write_text('malloc(2);')
        with patch.dict(sys.modules, {'lizard': None}):
            report = metrics.sources_report(self.root)
        self.assertEqual(report['allocators']['numerator'], 1)
        self.assertEqual(report['allocators']['denominator'], 5)
        self.assertEqual(report['allocators']['sites'][0]['line'], 3)
        self.assertEqual(report['thread_declarations']['sites'][0]['name'], 'worker')
        self.assertEqual(report['thread_declarations']['sites'][1]['name'], '&dynamic')
        self.assertEqual(report['complexity']['status'], 'not measured')
        self.assertIsNone(report['complexity']['numerator'])
        self.assertEqual(len(report['source_sha256']), 5)

    def test_complexity_summary_preserves_function_counts(self):
        functions = [SimpleNamespace(start_line=1, name='small', cyclomatic_complexity=1),
                     SimpleNamespace(start_line=5, name='branched', cyclomatic_complexity=7)]
        analyzer = SimpleNamespace(analyze_file=SimpleNamespace(
            analyze_source_code=lambda name, text: SimpleNamespace(function_list=functions)))
        with patch.dict(sys.modules, {'lizard': analyzer}), patch.object(
                metrics.importlib.metadata, 'version', return_value='fixture'):
            report = metrics.sources_report(self.root)['complexity']
        self.assertEqual(report['numerator'], 40)
        self.assertEqual(report['denominator'], 10)
        self.assertEqual(report['maximum'], 7)
        self.assertEqual(len(report['functions']), 10)

    def test_complexity_uses_functions_as_denominator(self):
        try:
            import lizard  # noqa: F401
        except ImportError:
            self.skipTest('Lizard not installed')
        report = metrics.sources_report(self.root)['complexity']
        self.assertEqual(report['numerator'], 10)
        self.assertEqual(report['denominator'], 5)
        self.assertEqual(report['maximum'], 2)

    def test_cli_writes_report_and_missing_repository_fails(self):
        output = self.root / 'report.json'
        command = [sys.executable, str(REPO / 'tools/ci/metrics.py'),
                   '--workspace', str(self.root), '--native-log', str(self.log),
                   '--output', str(output)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(output.read_text())['schema'], 1)
        (self.root / 'kfsw-platform/sample.c').unlink()
        result = subprocess.run(command, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 1)
        self.assertIn('no source files', result.stderr)


if __name__ == '__main__':
    unittest.main()
