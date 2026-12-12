#!/usr/bin/env python3
"""Exercise the Golden gate against resolved configuration fixtures."""

import importlib.util
from pathlib import Path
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


if __name__ == '__main__':
    unittest.main()
