#!/usr/bin/env python3
"""Offline rejection checks for the hosted interruption evidence assertions."""

import importlib.util
from pathlib import Path
import re
import tempfile
import unittest
from unittest.mock import Mock, patch

from firmware_fixture import NativeNode

spec = importlib.util.spec_from_file_location('fwu_smoke', Path(__file__).with_name('fwu-smoke.py'))
smoke = importlib.util.module_from_spec(spec)
spec.loader.exec_module(smoke)


class InterruptedEvidence(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.work = Path(temporary.name)
        self.flash = self.work / 'flash.bin'
        self.geometry = dict(size=128, start=32, end=96, offset=48, sector=16,
                             guards=[(0, 32), (96, 112)])
        self.baseline = smoke.seed_flash(self.flash, self.geometry)
        self.expected = b'\xff' * 16 + self.baseline[48:96]
        data = bytearray(self.baseline)
        data[32:96] = self.expected
        self.flash.write_bytes(data)

    def compare(self):
        return smoke.compare_flash(self.flash, self.baseline, self.geometry,
                                   self.expected, self.work, 'interrupted')

    def test_exact_partial_erase_and_legitimate_store_changes(self):
        data = bytearray(self.flash.read_bytes())
        data[112:] = b'\x00' * 16
        self.flash.write_bytes(data)
        self.assertTrue(self.compare()['guards_unchanged'])
        self.assertEqual((self.work / 'flash-interrupted.bin').read_bytes(), data)

    def test_guard_corruption_fails_and_keeps_snapshot(self):
        for offset in (0, 31, 96, 111):
            with self.subTest(offset=offset):
                data = bytearray(self.baseline)
                data[32:96] = self.expected
                data[offset] ^= 1
                self.flash.write_bytes(data)
                with self.assertRaisesRegex(AssertionError, 'guard changed'):
                    self.compare()
                self.assertEqual((self.work / 'flash-interrupted.bin').read_bytes(), data)

    def test_wrong_erase_extent_and_prefix_corruption_fail(self):
        for offset in (32, 47, 48, 95):
            with self.subTest(offset=offset):
                data = bytearray(self.baseline)
                data[32:96] = self.expected
                data[offset] ^= 1
                self.flash.write_bytes(data)
                with self.assertRaisesRegex(AssertionError, 'secondary slot differs'):
                    self.compare()

    def test_short_flash_fails(self):
        self.flash.write_bytes(self.flash.read_bytes()[:-1])
        with self.assertRaisesRegex(AssertionError, 'Flash size changed'):
            self.compare()

    def node(self):
        node = NativeNode('/unused', self.work)
        node.log = self.work / 'node.log'
        node.log.write_text('@READY old\n@SERVICES ok failures=0\nuart_1 connected to pseudotty: old\n')
        node.process = Mock()
        node.process.poll.return_value = None
        return node

    def test_stale_startup_does_not_establish_restart(self):
        node = self.node()
        offset = len(node.log.read_text())
        with node.log.open('a') as log:
            log.write('@HIL_CUT erase offset=4096\n')
        with self.assertRaisesRegex(AssertionError, 'missing @READY'):
            node.wait('@READY ', offset, timeout=.01)
        with node.log.open('a') as log:
            log.write('@READY new\n')
        self.assertEqual(node.wait('@READY new', offset)[0], '@READY new')

    def test_lite_activation_is_sent_once_after_verify_even_with_unknown_outcome(self):
        for outcome in ('Node 16 activation accepted; swap scheduled: no',
                        'Image activation outcome-unknown; reconcile'):
            with self.subTest(outcome=outcome):
                source = Mock()
                source.command.side_effect = [None, ['Upload complete'], None, None, [outcome]]
                target = Mock()
                target.command.side_effect = [None, ['', 'receiving', '32', '32'], None, None, None]
                smoke.lite_transfer(source, target, self.work / 'candidate.bin', 32, False)
                commands = [call.args[0] for call in source.command.call_args_list]
                self.assertEqual(commands[-3:], ['fwu_lite flash 16', 'fwu_lite validate 16',
                                                 'fwu_lite flash 16'])
                self.assertEqual(target.command.call_args_list[-1].args[0], 'fwu_lite status')


    def test_wrong_or_missing_checkpoint_cannot_reach_recovery(self):
        for observation in ('@HIL_CUT erase offset=32\n', '@HIL_CUT write offset=16\n', None):
            with self.subTest(observation=observation):
                node = self.node()
                target = Mock(log=node.log)
                source = Mock()
                source.send.return_value = 0
                if observation is None:
                    target.wait.side_effect = AssertionError('missing checkpoint')
                else:
                    target.wait.return_value = re.search(
                        r'@HIL_CUT (erase|write) offset=(\d+)\n', observation)
                with patch.object(smoke, 'stop'), self.assertRaises(AssertionError):
                    smoke.interrupt_upload(source, target, 'ftp', self.work / 'candidate.bin',
                                           'erase-1', self.geometry, self.baseline, self.work, Mock())
                source.wait.assert_not_called()
                self.assertEqual(target.command.call_count, 1)


if __name__ == '__main__':
    unittest.main()
