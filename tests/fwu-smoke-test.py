#!/usr/bin/env python3
"""Offline rejection checks for the hosted interruption evidence assertions."""

import copy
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
spec = importlib.util.spec_from_file_location('fwu_link', Path(__file__).parent / 'support/fwu-link.py')
link = importlib.util.module_from_spec(spec)
spec.loader.exec_module(link)


class RecoverySession(unittest.TestCase):
    def setUp(self):
        self.image = bytes((index * 17 + 3) & 255 for index in range(131089))
        self.idle = dict(state='idle', transfer_id='0', generation='0', total_size='0',
                         received='0', committed='0', expected_crc32='00000000',
                         actual_crc32='00000000', swap_scheduled='no')
        self.replayed = dict(self.idle, state='receiving', transfer_id='2', generation='1',
                             total_size='131089', expected_crc32='d6bea7f1',
                             sha256='ee4c95c36dbe4e78f0146daf77eb9feaa14f13cc173cab30cc4824724101f75e')
        self.interruption = dict(checkpoint='erase-1', begin_transfer_id=2)

    def test_idle_or_exact_replayed_begin_after_either_erase(self):
        smoke.check_lite_precondition(self.idle, self.image)
        for checkpoint in ('erase-1', 'erase-80'):
            interruption = dict(self.interruption, checkpoint=checkpoint)
            smoke.check_lite_precondition(self.idle, self.image, interruption)
            smoke.check_lite_precondition(self.replayed, self.image, interruption)

    def test_replayed_begin_is_rejected_without_an_erase_interruption(self):
        for interruption in (None, dict(self.interruption, checkpoint='write-512'),
                             dict(self.interruption, checkpoint='write-65536')):
            with self.subTest(interruption=interruption), self.assertRaises(AssertionError):
                smoke.check_lite_precondition(self.replayed, self.image, interruption)

    def test_every_replayed_begin_field_is_checked(self):
        for field in self.replayed:
            with self.subTest(field=field), self.assertRaises(AssertionError):
                changed = dict(self.replayed, **{field: 'wrong'})
                smoke.check_lite_precondition(changed, self.image, self.interruption)
        for field in self.replayed:
            with self.subTest(missing=field), self.assertRaises(AssertionError):
                changed = dict(self.replayed)
                del changed[field]
                smoke.check_lite_precondition(changed, self.image, self.interruption)

    def test_restart_requires_zero_identity_and_session_fields(self):
        for field in self.idle:
            with self.subTest(field=field), self.assertRaises(AssertionError):
                smoke.check_lite_precondition(dict(self.idle, **{field: 'wrong'}), self.image)

    def test_status_capture_includes_digest_and_ignores_prompt_colours(self):
        target = Mock()
        text = '\r\n'.join(f'{key}: {value}' for key, value in self.replayed.items())
        text += '\r\n\x1b[38;5;36mkfsw-gnd-uhf# \x1b[0m'
        target.command.side_effect = lambda command, pattern: re.search(pattern, text)
        self.assertEqual(smoke.lite_status(target), self.replayed)

    def block(self, stats, blocks, transfer, generation, offset, length):
        payload = bytearray(28 + length + 8)
        payload[:4] = b'\x01\x00\x02\x00'
        for start, value in ((8, transfer), (12, generation), (16, offset)):
            payload[start:start + 4] = value.to_bytes(4, 'big')
        payload[24:26] = length.to_bytes(2, 'big')
        link.observe_request(stats, blocks, payload)

    def coverage(self):
        stats = dict(blocks=0, resent=0, sessions={}, begins=[])
        blocks = set()
        self.block(stats, blocks, 2, 1, 640, 160)
        for offset in range(0, len(self.image), 160):
            self.block(stats, blocks, 9, 1, offset, min(160, len(self.image) - offset))
        return stats, blocks

    def test_completed_session_has_exact_coverage_despite_stale_traffic_and_retries(self):
        stats, blocks = self.coverage()
        self.block(stats, blocks, 9, 1, 0, 160)
        self.assertEqual(stats['blocks'], 821)
        self.assertEqual(stats['resent'], 1)
        self.assertEqual(smoke.check_lite_blocks(stats, dict(transfer_id='9', generation='1'),
                                                len(self.image)), '9:1')

    def test_missing_extra_wrong_length_or_wrong_session_blocks_fail(self):
        stats, _ = self.coverage()
        for mutation in ('missing', 'extra', 'length', 'session', 'generation', 'duplicate'):
            with self.subTest(mutation=mutation), self.assertRaises(AssertionError):
                changed = copy.deepcopy(stats)
                observations = changed['sessions']['9:1']
                if mutation == 'missing':
                    observations.pop(4)
                elif mutation == 'extra':
                    observations.append([len(self.image), 160])
                elif mutation == 'length':
                    observations[-1][1] += 1
                elif mutation in ('session', 'generation'):
                    changed['sessions']['9:2' if mutation == 'generation' else '8:1'] = observations
                    del changed['sessions']['9:1']
                else:
                    observations.append(observations[0])
                smoke.check_lite_blocks(changed, dict(transfer_id='9', generation='1'), len(self.image))

    def test_conflicting_retry_lengths_are_retained_and_rejected(self):
        stats, blocks = self.coverage()
        self.block(stats, blocks, 9, 1, 0, 159)
        with self.assertRaises(AssertionError):
            smoke.check_lite_blocks(stats, dict(transfer_id='9', generation='1'), len(self.image))

    def test_begin_identity_is_recorded_once_across_retries(self):
        stats = dict(begins=[])
        payload = b'\x01\x00\x01\x00' + bytes(4) + (2).to_bytes(4, 'big') + bytes(58)
        for _ in range(3):
            link.observe_request(stats, set(), payload)
        self.assertEqual(stats['begins'], [2])

    def test_missing_file_probe_cannot_change_even_a_valid_empty_session(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / 'candidate.bin'
            path.write_bytes(self.image)
            source = Mock()
            with patch.object(smoke, 'lite_status', side_effect=[self.idle, self.replayed]), \
                    self.assertRaisesRegex(AssertionError, 'Missing-file probe changed'):
                smoke.lite_transfer(source, Mock(), path, len(self.image), False, self.interruption)
            self.assertEqual(len(source.command.call_args_list), 1)
            self.assertIn('missing-image.bin', source.command.call_args.args[0])

    def test_interrupted_ftp_accepts_only_the_precise_unknown_outcome(self):
        message = ('FTP put 16 firmware.bin: outcome-unknown; reconcile image and boot status, '
                   'do not retry\n')
        self.assertIsNotNone(re.search(smoke.INTERRUPTED_FTP_TERMINAL, message))
        for wrong in (message.replace('16', '17'), message.replace('put', 'get'),
                      message.replace('firmware.bin', 'other.bin'),
                      message.replace('do not retry', 'retry'), 'FTP put: PASS\n'):
            with self.subTest(message=wrong):
                self.assertIsNone(re.search(smoke.INTERRUPTED_FTP_TERMINAL, wrong))

    def test_completed_session_cannot_use_an_empty_handle(self):
        for field in ('transfer_id', 'generation'):
            status = dict(transfer_id='9', generation='1')
            status[field] = '0'
            with self.subTest(field=field), self.assertRaises(AssertionError):
                smoke.check_lite_blocks({'sessions': {}}, status, len(self.image))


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

    def ftp_interruption(self):
        node = self.node()
        path = self.work / 'candidate.bin'
        path.write_bytes(bytes(range(32)))
        target = Mock(log=node.log, flash=self.flash)
        observations = iter(('@HIL_CUT write offset=16\n', 'native_sim_reboot: Restarting process.',
                             '@READY new', '@SERVICES ok failures=0',
                             'uart_1 connected to pseudotty: /dev/pts/1'))
        target.wait.side_effect = lambda pattern, *args, **kwargs: re.search(pattern, next(observations))
        target.command.side_effect = [None, ['state: idle\nreceived: 0\nswap_scheduled: no']]
        source = Mock()
        source.send.return_value = 0
        outcome = ('FTP put 16 firmware.bin: outcome-unknown; reconcile image and boot status, '
                   'do not retry\n')
        source.wait.side_effect = lambda pattern, *args, **kwargs: re.search(pattern, outcome)
        with patch.object(smoke, 'stop'):
            return smoke.interrupt_upload(source, target, 'ftp', path, 'write-16', self.geometry,
                                          self.baseline, self.work, Mock())

    def test_unknown_ftp_outcome_still_requires_exact_partial_flash(self):
        data = bytearray(self.baseline)
        data[32:96] = b'\xff' * 64
        data[48:64] = bytes(range(16))
        self.flash.write_bytes(data)
        self.assertIn('outcome-unknown', self.ftp_interruption()['sender'])
        (self.work / 'interruption.json').unlink()
        data[63] ^= 1
        self.flash.write_bytes(data)
        with self.assertRaisesRegex(AssertionError, 'secondary slot differs'):
            self.ftp_interruption()
        self.assertFalse((self.work / 'interruption.json').exists())

    def test_lite_activation_is_sent_once_after_verify_even_with_unknown_outcome(self):
        path = self.work / 'candidate.bin'
        path.write_bytes(bytes(32))
        idle = ('state: idle\ntransfer_id: 0\ngeneration: 0\ntotal_size: 0\nreceived: 0\n'
                'committed: 0\nexpected_crc32: 00000000\nactual_crc32: 00000000\nswap_scheduled: no')
        for outcome in ('Node 16 activation accepted; swap scheduled: no',
                        'Image activation outcome-unknown; reconcile'):
            with self.subTest(outcome=outcome):
                source = Mock()
                source.command.side_effect = [None, ['Upload complete'], None, None, [outcome]]
                target = Mock()
                target.command.side_effect = [[idle], [idle], ['', 'receiving', '32', '32'],
                                              None, None, None]
                smoke.lite_transfer(source, target, path, 32, False)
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
