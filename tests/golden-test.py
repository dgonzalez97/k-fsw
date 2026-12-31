#!/usr/bin/env python3
"""Exercise the Golden gate against resolved configuration fixtures."""

import importlib.util
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location('golden', REPO / 'tools/ci/golden.py')
GOLDEN = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GOLDEN)


class GoldenComposition(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-golden-')
        self.addCleanup(temporary.cleanup)
        self.config = Path(temporary.name) / 'app/zephyr/.config'
        self.config.parent.mkdir(parents=True)
        self.settings = {f'CONFIG_{symbol}': 'y'
                         for symbol in GOLDEN.REQUIRED | GOLDEN.BOARD_REQUIRED['nucleo_l496zg']}
        self.settings.update(CONFIG_KFSW_FWU_SLOT_OFFSET_SECTORS='1',
                             CONFIG_KFSW_HEALTH_SUPERVISOR_PRIORITY='1',
                             CONFIG_SYSTEM_WORKQUEUE_PRIORITY='2', CONFIG_MAIN_THREAD_PRIORITY='3')

    def check(self):
        self.config.write_text(''.join(f'{key}={value}\n' for key, value in self.settings.items()))
        return GOLDEN.check_config(self.config, 'nucleo_l496zg')

    def test_nucleo_golden_resolved_configuration(self):
        self.assertEqual(self.check(), [])

    def test_l496_flight_and_golden_ground_watchdog_defaults(self):
        root = self.config.parents[2]
        flight = root / 'nucleo_l496zg/zephyr/.config'
        golden = root / 'ci-golden-nucleo_l496zg/app/zephyr/.config'
        for path in (flight, golden):
            path.parent.mkdir(parents=True)
        enabled = 'CONFIG_KFSW_GNDWDT=y\n'
        timeout = 'CONFIG_KFSW_GNDWDT_TIMEOUT_S='
        golden.write_text(enabled + timeout + '86400\n')
        with (patch.dict(os.environ, KFSW_MCUBOOT_KEY=__file__),
              patch.object(sys, 'argv', ['golden.py', '--build-dir', str(root)]),
              patch.object(GOLDEN, 'build_and_check', return_value=0)):
            with self.assertRaises(FileNotFoundError):
                GOLDEN.main()
            with (patch.object(sys, 'argv', [*sys.argv, '--board', 'nucleo_l496zg']),
                  patch.object(sys, 'stdout', io.StringIO()) as output):
                self.assertEqual(GOLDEN.main(), 0)
                self.assertIn('comparison NOT RUN', output.getvalue())
            flight.write_text(golden.read_text())
            self.assertEqual(GOLDEN.main(), 0)
            weekend = (REPO / 'config/profiles/weekend.conf').read_text()
            for line in (enabled, timeout + '345600\n', 'CONFIG_KFSW_GNDWDT_ENABLED_AT_START=y\n'):
                self.assertIn(line, weekend)
            for path in (flight, golden):
                path.write_text(weekend)
            self.assertEqual(GOLDEN.main(), 0)
            for path in (flight, golden):
                path.write_text(enabled + timeout + '86400\n')
            for path in (flight, golden):
                original = path.read_text()
                for bad in (enabled, timeout + '86400\n', enabled + timeout + '7200\n',
                            enabled + timeout + '0\n', enabled + timeout + 'invalid\n'):
                    with self.subTest(path=path, config=bad):
                        path.write_text(bad)
                        with self.assertRaisesRegex(ValueError, 'CONFIG_KFSW_GNDWDT'):
                            GOLDEN.main()
                path.write_text(original)

    def test_nucleo_golden_rejects_missing_or_wrong_update_configuration(self):
        expected = {
            'KFSW_CSP': 'y', 'KFSW_FWU': 'y', 'KFSW_FWU_MCUBOOT': 'y',
            'KFSW_FWU_LITE': 'y', 'KFSW_FWU_LITE_CSP': 'y',
            'KFSW_FWU_SLOT_OFFSET_SECTORS': '1', 'KFSW_BOOT_CONFIRM_AT_START': 'n',
        }
        original = self.settings.copy()
        for symbol, value in expected.items():
            key = f'CONFIG_{symbol}'
            # Unset booleans are normally represented by a comment in .config.
            wrong_values = ('0', '2', 'y') if value == '1' else ('n',) if value == 'y' else ('y',)
            if value != 'n':
                wrong_values += (None,)
            for wrong in wrong_values:
                with self.subTest(symbol=symbol, value=wrong):
                    self.settings = original.copy()
                    if wrong is None:
                        self.settings.pop(key)
                    else:
                        self.settings[key] = wrong
                    self.assertTrue(any(key in failure for failure in self.check()))

    def test_nucleo_golden_requires_linked_fwu_csp_consumer(self):
        elf = self.config.with_name('zephyr.elf')
        symbol = 'kfsw_fwu_lite_server_start'
        for line, linked in ((f'{symbol} T 8001000 20', True),
                             (f'{symbol} t 8001000 20', True),
                             (f'{symbol} U', False),
                             (f'{symbol} D 20001000 4', False),
                             (f'{symbol}_stub T 8001000 20', False)):
            with self.subTest(line=line), patch.object(
                    GOLDEN.subprocess, 'check_output', return_value=line) as nm:
                failures = GOLDEN.check_fwu_linkage(elf)
                self.assertEqual(failures == [], linked)
                if failures:
                    self.assertIn(symbol, failures[0])
                nm.assert_called_once_with(
                    ['nm', '--defined-only', '--format=posix', str(elf)], text=True)

    def test_nucleo_golden_reads_the_reset_note_where_flight_leaves_it(self):
        elf = self.config.with_name('zephyr.elf')
        region = SimpleNamespace(regs=[SimpleNamespace(addr=0x1000ffe0)])
        for line, shared in (('record b 1000ffe0 18', True),
                             ('record b 2001384c 18', False),
                             ('record_busy b 1000ffe0 4', False)):
            with self.subTest(line=line), patch.object(
                    GOLDEN.subprocess, 'check_output', return_value=line):
                self.assertEqual(GOLDEN.check_reset_note(elf, region) == [], shared)
        self.assertTrue(GOLDEN.check_reset_note(elf, None))

    def test_f746_requires_both_front_ends_and_preserves_recovery_guards(self):
        self.settings = {f"CONFIG_{symbol}": "y"
                         for symbol in GOLDEN.REQUIRED | GOLDEN.BOARD_REQUIRED["nucleo_f746zg"]}
        self.settings["CONFIG_KFSW_FWU_SLOT_OFFSET_SECTORS"] = "0"
        original = self.settings.copy()
        for symbol, expected in (
                [(name, "y") for name in GOLDEN.BOARD_REQUIRED["nucleo_f746zg"]] +
                [(name, "n") for name in GOLDEN.BOARD_FORBIDDEN["nucleo_f746zg"]]):
            with self.subTest(symbol=symbol):
                self.settings = original.copy()
                self.config.write_text("".join(f"{key}={value}\n" for key, value in self.settings.items()))
                self.assertEqual(GOLDEN.check_config(self.config, "nucleo_f746zg"), [])
                self.settings[f"CONFIG_{symbol}"] = "n" if expected == "y" else "y"
                self.config.write_text("".join(f"{key}={value}\n" for key, value in self.settings.items()))
                self.assertTrue(GOLDEN.check_config(self.config, "nucleo_f746zg"))

    def test_additional_fragment_preserves_each_recipe_and_checks(self):
        for board, recipe in GOLDEN.RECOVERY.items():
            build = self.config.parents[2] / board
            extra = build.parent / 'reproducible.conf'
            with self.subTest(board=board), \
                    patch.object(GOLDEN.subprocess, 'run', return_value=SimpleNamespace(returncode=0)) as run, \
                    patch.object(GOLDEN, 'check', return_value=0) as check:
                self.assertEqual(GOLDEN.build_and_check(board, recipe, extra, build, [extra]), 0)
                env = run.call_args.kwargs['env']
                self.assertEqual(env['KFSW_EXTRA_CONF_FILE'].split(';'),
                                 [str(GOLDEN.PROFILES / name) for name in recipe['confs']] + [str(extra)])
                self.assertEqual(env['KFSW_EXTRA_DTC_OVERLAY_FILE'].split(';'),
                                 [str(GOLDEN.PROFILES / name) for name in recipe['overlays']])
                check.assert_called_once_with(build, recipe['partition'], board)


class GoldenWriterPolicy(unittest.TestCase):
    """golden-update.py must refuse the same builds with and without python -O."""

    WRITER = ('kfsw_fwu_session_golden', 'kfsw_golden_validate', 'kfsw_golden_copy')

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-golden-update-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        nm = self.root / 'bin/nm'
        nm.parent.mkdir()
        nm.write_text('#!/bin/sh\nexec cat "$1"\n')
        nm.chmod(0o755)
        for name, config, symbols in (
                ('off', '# CONFIG_KFSW_GOLDEN_UPDATE is not set\n', ()),
                ('on', 'CONFIG_KFSW_GOLDEN_UPDATE=y\n', self.WRITER),
                ('golden', 'CONFIG_KFSW_GOLDEN_IMAGE=y\n', ())):
            self.write(name, 'app/zephyr/.config', config)
            self.write(name, 'app/zephyr/zephyr.elf',
                       ''.join(f'08000000 T {symbol}\n' for symbol in ('main', *symbols)))
            self.write(name, 'mcuboot/zephyr/.config', 'CONFIG_KFSW_MCUBOOT_HOOK=y\n')

    def write(self, build, name, text):
        path = self.root / build / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def run_check(self, *flags):
        return subprocess.run(
            [sys.executable, *flags, str(REPO / 'tools/ci/golden-update.py'),
             *(str(self.root / name) for name in ('off', 'on', 'golden'))],
            env=dict(os.environ, PATH=f'{self.root / "bin"}:{os.environ["PATH"]}'),
            capture_output=True, text=True, check=False)

    def test_valid_builds_pass(self):
        for flags in ((), ('-O',)):
            with self.subTest(flags=flags):
                result = self.run_check(*flags)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('Golden composition cannot contain', result.stdout)

    def test_policy_violations_fail(self):
        config, elf, boot = 'app/zephyr/.config', 'app/zephyr/zephyr.elf', 'mcuboot/zephyr/.config'
        hook = 'CONFIG_KFSW_MCUBOOT_HOOK=y\n'
        cases = [('off', config, 'CONFIG_KFSW_GOLDEN_UPDATE=y\n', 'CONFIG_KFSW_GOLDEN_UPDATE must be n'),
                 ('on', config, '', 'CONFIG_KFSW_GOLDEN_UPDATE must be y'),
                 ('golden', config, '', 'CONFIG_KFSW_GOLDEN_IMAGE must be y'),
                 ('on', boot, '', 'must set CONFIG_KFSW_MCUBOOT_HOOK')]
        cases += [('off', elf, f'08000000 T {symbol}\n', f'{symbol} must be absent')
                  for symbol in self.WRITER]
        cases += [('on', elf, ''.join(f'08000000 T {other}\n' for other in self.WRITER
                                      if other != symbol), f'{symbol} must be present')
                  for symbol in self.WRITER]
        cases += [('off', boot, hook + f'CONFIG_{symbol}=y\n', f'must not set CONFIG_{symbol}')
                  for symbol in ('MCUBOOT_DOWNGRADE_PREVENTION', 'MCUBOOT_HW_DOWNGRADE_PREVENTION')]
        for build, name, text, expected in cases:
            path = self.root / build / name
            original = path.read_text()
            path.write_text(text)
            for flags in ((), ('-O',)):
                with self.subTest(expected=expected, flags=flags):
                    result = self.run_check(*flags)
                    self.assertEqual(result.returncode, 1, result.stdout)
                    self.assertIn(expected, result.stderr)
            path.write_text(original)


if __name__ == '__main__':
    unittest.main()
