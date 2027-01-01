#!/usr/bin/env python3
"""Exercise the Golden gate against resolved configuration fixtures."""

import importlib.util
import os
from pathlib import Path
import struct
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


class GoldenImage(unittest.TestCase):
    start = 0x08080000

    def image(self):
        image = bytearray(64)
        struct.pack_into("<IIHHI", image, 0, 0x96F3B83D, 0, 32, 8, 16)
        struct.pack_into("<I", image, 36, self.start + 41)
        struct.pack_into("<HH", image, 48, 0x6908, 8)
        struct.pack_into("<HH", image, 56, 0x6907, 8)
        return image

    def test_exact_fit_and_padding(self):
        for padding in (b"", b"\xff" * 16):
            self.assertEqual(GOLDEN.check_l496_image(self.image() + padding, self.start), [])

    def test_every_truncation_is_rejected_without_unpack_errors(self):
        image = self.image()
        for length in range(len(image)):
            with self.subTest(length=length):
                self.assertTrue(GOLDEN.check_l496_image(image[:length], self.start))

    def test_invalid_framing(self):
        for offset, fmt, value in ((0, "I", 0), (8, "H", 31), (10, "H", 65535),
                                   (12, "I", 7), (12, "I", 0xffffffff),
                                   (48, "H", 0), (50, "H", 7),
                                   (56, "H", 0), (58, "H", 3), (58, "H", 9)):
            with self.subTest(offset=offset, value=value):
                image = self.image()
                struct.pack_into("<" + fmt, image, offset, value)
                self.assertTrue(GOLDEN.check_l496_image(image, self.start))

    def test_optional_protected_directory(self):
        image = self.image()
        del image[48:56]
        struct.pack_into("<H", image, 10, 0)
        self.assertEqual(GOLDEN.check_l496_image(image, self.start), [])

    def test_unsupported_image_flags(self):
        for flag in (4, 8, 16, 0x200, 0x400, 0x800):
            with self.subTest(flag=flag):
                image = self.image()
                struct.pack_into("<I", image, 16, flag)
                self.assertTrue(GOLDEN.check_l496_image(image, self.start))

    def test_thumb_target_must_be_inside_body(self):
        for relative in (31, 32, 33, 47, 49):
            with self.subTest(relative=relative):
                image = self.image()
                struct.pack_into("<I", image, 36, self.start + relative)
                failures = GOLDEN.check_l496_image(image, self.start)
                self.assertEqual(bool(failures), relative not in (33, 47))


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

    def test_f746_sector_capacity(self):
        for value in ("1", "2", "3", "8", "invalid", ""):
            with self.subTest(value=value):
                self.config.write_text(f"CONFIG_BOOT_MAX_IMG_SECTORS={value}\n")
                failures = GOLDEN.check_f746_sectors(self.config, 0x10000, 0x30000)
                self.assertEqual(bool(failures), value not in ("3", "8"))
        self.config.write_text("CONFIG_BOOT_MAX_IMG_SECTORS_AUTO=y\n")
        self.assertTrue(GOLDEN.check_f746_sectors(self.config, 0x10000, 0x30000))

    def test_f746_partial_erase_sector(self):
        self.config.write_text("CONFIG_BOOT_MAX_IMG_SECTORS=8\n")
        for start, size in ((0x10001, 0x2ffff), (0x10000, 0x2ffff), (0x10000, 0)):
            self.assertTrue(GOLDEN.check_f746_sectors(self.config, start, size))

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
