#!/usr/bin/env python3
"""Check reference smoke preflight, restart and failed evidence without firmware."""

import argparse
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('reference_smoke', REPO / 'tests/reference-smoke.py')
smoke = importlib.util.module_from_spec(spec)
spec.loader.exec_module(smoke)


class Node:
    def __init__(self, executable, output, flash):
        self.executable, self.output, self.flash = executable, output, flash

    def __enter__(self):
        return self

    def __exit__(self, *unused):
        pass

    def command(self, *args):
        pass


class Smoke(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-reference-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.executable = self.root / 'zephyr.exe'
        self.executable.write_bytes(b'firmware fixture')
        (self.root / 'zephyr.dts').write_text('fixture')
        self.config = self.root / '.config'
        values = json.loads((REPO / 'tests/requirements/profiles/reference.json').read_text())
        self.config.write_text(''.join(f'{key}={value}\n' for key, value in
                                      (values['common'] | values['profiles']['minimal-hosted']).items()))
        self.args = argparse.Namespace(executable=self.executable, profile='minimal', output=self.root / 'run')

    def run_smoke(self, node=Node):
        with patch.object(smoke, 'NativeNode', side_effect=node) as launch:
            record = smoke.run_smoke(self.args)
        self.assertEqual(record, json.loads((self.args.output / 'record.json').read_text()))
        return record, launch

    def test_bad_config_prevents_launch_and_records_failure(self):
        self.config.write_text('CONFIG_KFSW_HK=y\n')
        record, launch = self.run_smoke()
        launch.assert_not_called()
        self.assertEqual(record['result'], 'FAIL')
        self.assertIn('differs from the profile', record['errors'][0])

    def test_two_starts_share_private_flash_and_capture_actual_executable(self):
        record, launch = self.run_smoke()
        self.assertEqual(record['result'], 'PASS')
        self.assertEqual(record['restart_persistence'], 'PASS')
        self.assertEqual(launch.call_count, 2)
        self.assertEqual(launch.call_args_list[0].args[2], launch.call_args_list[1].args[2])
        self.assertEqual(launch.call_args.args[0], self.args.output / 'image.exe')
        self.assertEqual((self.args.output / 'image.exe').read_bytes(), self.executable.read_bytes())
        self.assertTrue(all(item['result'] == 'PASS' for item in record['commands']))

    def test_launch_command_and_interruption_failures_record_fail(self):
        for index, error in enumerate((OSError('launch failed'), AssertionError('missing reply'), KeyboardInterrupt())):
            with self.subTest(error=type(error).__name__):
                self.args.output = self.root / f'failed-{index}'
                def launch(*args, error=error):
                    if isinstance(error, OSError):
                        raise error
                    node = Node(*args)
                    def fail(*unused):
                        raise error
                    node.command = fail
                    return node
                record, _ = self.run_smoke(launch)
                self.assertEqual(record['result'], 'FAIL')
                self.assertTrue(record['errors'])
                self.assertNotIn('restart_persistence', record)
                if not isinstance(error, OSError):
                    self.assertEqual(record['commands'][0]['result'], 'FAIL')

    def test_original_and_captured_artifact_mutation_cannot_pass(self):
        for index, path in enumerate((self.executable, self.config, self.root / 'zephyr.dts',
                                       self.args.output / 'image.exe')):
            with self.subTest(path=path):
                original = path.read_bytes() if path.exists() else None
                if index == 3:
                    path = self.args.output / 'image.exe'
                def launch(*args, path=path):
                    node = Node(*args)
                    def mutate(*unused):
                        path.chmod(0o600)
                        path.write_bytes(b'changed')
                    node.command = mutate
                    return node
                record, _ = self.run_smoke(launch)
                self.assertEqual(record['result'], 'FAIL')
                self.assertIn('Artifact changed', record['errors'][0])
                if original is not None:
                    path.write_bytes(original)
                self.args.output = self.root / f'mutation-{index}'

    def test_source_change_after_restart_cannot_pass(self):
        helper = smoke.helper
        def load(name, path):
            module = helper(name, path)
            if name == 'can_update':
                values = iter(({'k-fsw': 'before'}, {'k-fsw': 'after'}))
                module.source_identities = lambda repo: next(values)
            return module
        with patch.object(smoke, 'helper', side_effect=load):
            record, _ = self.run_smoke()
        self.assertEqual(record['result'], 'FAIL')
        self.assertIn('Source identities changed', record['errors'][0])

    def test_missing_executable_records_failure_without_launch(self):
        self.executable.unlink()
        record, launch = self.run_smoke()
        launch.assert_not_called()
        self.assertEqual(record['result'], 'FAIL')
        self.assertTrue(record['errors'])

    def test_minimal_absence_and_obc_availability_are_explicit(self):
        minimal = dict(smoke.first_boot('minimal'))
        obc = dict(smoke.first_boot('obc'))
        for command in smoke.MISSION_COMMANDS:
            self.assertIn('command not found', minimal[command])
            self.assertNotIn('command not found', obc[command])


if __name__ == '__main__':
    unittest.main()
