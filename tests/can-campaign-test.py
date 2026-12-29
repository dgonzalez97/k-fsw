#!/usr/bin/env python3
"""Check update campaign identities and restoration without touching hardware."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import MagicMock, patch

REPO = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('can_campaign', REPO / 'tests/hil/fwu/can-campaign.py')
campaign = importlib.util.module_from_spec(spec)
spec.loader.exec_module(campaign)

BASELINE = b'baseline image'
CANDIDATE = b'candidate image'


def flash_with(image):
    data = bytearray(b'\xff' * campaign.FLASH_SIZE)
    data[campaign.PRIMARY:campaign.PRIMARY + len(image)] = image
    return bytes(data)


def braced(command):
    return Path(command.partition('{')[2].partition('}')[0])


class Campaign(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-can-campaign-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / 'before.bin').write_bytes(BASELINE)
        (self.root / 'after.bin').write_bytes(CANDIDATE)
        self.args = argparse.Namespace(baseline=self.root / 'before.bin',
                                       image=self.root / 'after.bin', stlink='ABC123')
        self.board = flash_with(BASELINE)
        self.writes = 0
        self.update_error = None
        self.restore_error = None

    def openocd(self, stlink, log, commands):
        for command in commands:
            if command.startswith('flash erase_address'):
                if self.restore_error:
                    raise self.restore_error
                self.board = b'\xff' * campaign.FLASH_SIZE
            elif command.startswith('flash write_image'):
                self.writes += 1
                data = braced(command).read_bytes()
                start = int(command.split()[-2], 16) - campaign.FLASH_BASE
                self.assertEqual(start % 8, 0)
                for offset in range(0, len(data), 8):
                    self.assertNotEqual(data[offset:offset + 8], b'\xff' * 8, 'erased cell written')
                self.board = self.board[:start] + data + self.board[start + len(data):]
            elif command.startswith('dump_image'):
                braced(command).write_bytes(self.board)

    def update(self, command):
        self.board = flash_with(CANDIDATE)
        output = Path(command[command.index('--output') + 1])
        output.mkdir()
        phases = []
        for name, image, confirmed in [('baseline', 'before', True), ('ftp-trial', 'candidate', False),
                                        ('reverted', 'before', True), ('lite-trial', 'candidate', False),
                                        ('confirmed', 'candidate', True)]:
            phases.append({'phase': name, 'slot1': image, 'confirmed': confirmed,
                           'image_sha256': campaign.sha256(CANDIDATE)})
        (output / 'phases.json').write_text(json.dumps(phases))
        if self.update_error:
            raise self.update_error

    def run_campaign(self):
        output = self.root / 'run'
        shutil.rmtree(output, ignore_errors=True)
        with patch.object(campaign, 'openocd', self.openocd), \
                patch.object(campaign, 'run_process', side_effect=self.update), \
                patch.object(campaign.time, 'sleep'):
            record = campaign.campaign(self.args, [], output)
        self.assertEqual(record, json.loads((output / 'campaign.json').read_text()))
        return record

    def test_success_records_each_identity_and_restores(self):
        record = self.run_campaign()
        self.assertEqual((record['result'], record['restoration']), ('PASS', 'PASS'))
        self.assertTrue(record['baseline_installed'] and record['candidate_installed'])
        self.assertEqual(record['restored_sha256'], record['backup_sha256'])
        self.assertEqual(self.board, flash_with(BASELINE))

    def test_restore_leaves_erased_cells_alone(self):
        flash = bytearray(flash_with(BASELINE))
        flash[0xf0000:0xf0010] = b'storage record!!'
        flash[0xf0020:0xf0024] = b'more'
        flash[-8:] = b'the end!'
        self.board = bytes(flash)
        record = self.run_campaign()
        self.assertEqual(record['restoration'], 'PASS')
        self.assertEqual(self.board, bytes(flash))
        self.assertEqual(self.writes, 4)

    def test_wrong_baseline_starts_nothing(self):
        self.board = flash_with(b'something else')
        record = self.run_campaign()
        self.assertEqual(record['result'], 'FAIL')
        self.assertIn('not needed', record['restoration'])
        self.assertEqual(self.writes, 0)

    def test_failed_or_interrupted_update_still_restores(self):
        for error in (subprocess.CalledProcessError(1, 'update'), KeyboardInterrupt()):
            with self.subTest(error=type(error).__name__):
                self.board = flash_with(BASELINE)
                self.update_error = error
                record = self.run_campaign()
                self.assertEqual((record['result'], record['restoration']), ('FAIL', 'PASS'))
                self.assertNotIn('candidate_installed', record)
                self.assertEqual(self.board, flash_with(BASELINE))

    def test_failed_restore_cannot_pass(self):
        self.restore_error = RuntimeError('probe lost')
        record = self.run_campaign()
        self.assertEqual(record['result'], 'FAIL')
        self.assertIn('restore it by hand', record['restoration'])

    def test_identical_images_are_refused_before_output(self):
        self.args.image = self.args.baseline
        with self.assertRaises(ValueError):
            campaign.campaign(self.args, [], self.root / 'run')
        self.assertFalse((self.root / 'run').exists())

    def test_bad_images_and_arguments_never_touch_hardware(self):
        for data in (b'', b'x' * (campaign.SLOT_SIZE + 1), BASELINE):
            with self.subTest(size=len(data)):
                self.args.image.write_bytes(data)
                with patch.object(campaign, 'openocd') as hardware:
                    with self.assertRaises(ValueError):
                        campaign.campaign(self.args, [], self.root / 'bad')
                    hardware.assert_not_called()
        self.args.image.write_bytes(CANDIDATE)
        for forwarded in (['--image=other'], ['--output', 'elsewhere'], ['--baseline=other']):
            with self.assertRaisesRegex(ValueError, 'Conflicting'):
                campaign.campaign(self.args, forwarded, self.root / 'bad')
        self.args.stlink = 'ABC; shutdown'
        with self.assertRaisesRegex(ValueError, 'serial'):
            campaign.campaign(self.args, [], self.root / 'bad')
        self.assertFalse((self.root / 'bad').exists())

    def test_unsafe_openocd_path_rejected(self):
        for name in ('bad{path', 'bad}path', 'bad\\path', 'bad\npath'):
            with self.subTest(name=name):
                with self.assertRaisesRegex(ValueError, 'OpenOCD paths'):
                    campaign.campaign(self.args, [], self.root / name)

    def test_short_backup_is_refused_before_update(self):
        self.board = self.board[:-1]
        record = self.run_campaign()
        self.assertEqual(record['result'], 'FAIL')
        self.assertIn('readback has', record['errors'][0])
        self.assertEqual(self.writes, 0)

    def test_restore_mismatch_preserves_backup_and_fails(self):
        original = self.openocd
        def corrupt(stlink, log, commands):
            original(stlink, log, commands)
            if log.name == 'restore.log':
                (self.root / 'run/restored.bin').write_bytes(b'wrong')
        with patch.object(self, 'openocd', side_effect=corrupt):
            record = self.run_campaign()
        self.assertEqual(record['result'], 'FAIL')
        self.assertIn('restore it by hand', record['restoration'])
        self.assertEqual((self.root / 'run/backup.bin').read_bytes(), flash_with(BASELINE))

    def test_input_copies_are_used_after_original_changes(self):
        original = self.update
        def update(command):
            self.args.image.write_bytes(b'changed original')
            self.assertEqual(Path(command[command.index('--image') + 1]).read_bytes(), CANDIDATE)
            original(command)
        with patch.object(self, 'update', side_effect=update):
            record = self.run_campaign()
        self.assertEqual(record['result'], 'PASS')
        self.assertEqual([phase['image_sha256'] for phase in record['phases']],
                         [campaign.sha256(data) for data in
                          (BASELINE, CANDIDATE, BASELINE, CANDIDATE, CANDIDATE)])

    def test_failed_update_retains_partial_phase_identities(self):
        original = self.update
        def update(command):
            original(command)
            path = self.root / 'run/update/phases.json'
            path.write_text(json.dumps(json.loads(path.read_text())[:2]))
            raise RuntimeError('trial interrupted')
        with patch.object(self, 'update', side_effect=update):
            record = self.run_campaign()
        self.assertEqual((record['result'], record['restoration']), ('FAIL', 'PASS'))
        self.assertEqual(len(record['phases']), 2)
        self.assertEqual(record['phases'][0]['image_sha256'], campaign.sha256(BASELINE))

    def test_mismatched_phase_candidate_cannot_pass(self):
        original = self.update
        def update(command):
            original(command)
            path = self.root / 'run/update/phases.json'
            phases = json.loads(path.read_text())
            phases[1]['image_sha256'] = '0' * 64
            path.write_text(json.dumps(phases))
        with patch.object(self, 'update', side_effect=update):
            record = self.run_campaign()
        self.assertEqual((record['result'], record['restoration']), ('FAIL', 'PASS'))
        self.assertIn('differs', record['errors'][0])

    def test_updated_process_stops_before_restore_on_interruption(self):
        events = []
        def update(command):
            try:
                raise KeyboardInterrupt()
            finally:
                events.append('stopped')
        original = campaign.restore
        def restore(*args):
            events.append('restore')
            return original(*args)
        with patch.object(self, 'update', side_effect=update), patch.object(campaign, 'restore', side_effect=restore):
            record = self.run_campaign()
        self.assertEqual(events, ['stopped', 'restore'])
        self.assertEqual((record['result'], record['restoration']), ('FAIL', 'PASS'))

    def test_interrupted_phase_capture_still_restores(self):
        self.update_error = KeyboardInterrupt()
        with patch.object(campaign, 'phase_identities', side_effect=KeyboardInterrupt()):
            record = self.run_campaign()
        self.assertEqual((record['result'], record['restoration']), ('FAIL', 'PASS'))
        self.assertIn('phase evidence: KeyboardInterrupt', record['errors'])
        self.assertEqual(self.board, flash_with(BASELINE))

    def test_changed_backup_is_kept_and_never_written(self):
        original = self.update
        def update(command):
            original(command)
            backup = self.root / 'run/backup.bin'
            backup.chmod(0o600)
            backup.write_bytes(b'changed')
        with patch.object(self, 'update', side_effect=update):
            record = self.run_campaign()
        self.assertEqual(record['result'], 'FAIL')
        self.assertIn('Backup changed', record['errors'][-1])
        self.assertEqual(self.writes, 0)

    def test_duplicate_cli_arguments_are_rejected_before_hardware(self):
        result = subprocess.run([sys.executable, str(REPO / 'tests/hil/fwu/can-campaign.py'),
                                 '--baseline', str(self.args.baseline), '--image', str(self.args.image),
                                 '--stlink', 'ABC123', '--output', str(self.root / 'bad'),
                                 '--output=other'], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn('Duplicate campaign argument', result.stderr)
        self.assertFalse((self.root / 'bad').exists())


class Processes(unittest.TestCase):
    def test_timeout_interrupts_and_reaps_updater_and_child(self):
        with tempfile.TemporaryDirectory(prefix='kfsw-campaign-process-') as directory:
            pidfile = Path(directory) / 'child.pid'
            script = ("import subprocess,sys,time\n"
                      "p=subprocess.Popen([sys.executable,'-c','import time; time.sleep(120)'])\n"
                      "open(sys.argv[1],'w').write(str(p.pid))\n"
                      "try: time.sleep(120)\n"
                      "finally:\n"
                      " p.terminate()\n"
                      " p.wait()\n")
            with self.assertRaises(subprocess.TimeoutExpired):
                campaign.run_process([sys.executable, '-c', script, str(pidfile)],
                                     stdout=subprocess.DEVNULL, timeout=1)
            with self.assertRaises(ProcessLookupError):
                os.kill(int(pidfile.read_text()), 0)

    def test_forced_stop_reaps_orphaned_ground_process(self):
        with tempfile.TemporaryDirectory(prefix='kfsw-campaign-orphan-') as directory:
            pidfile = Path(directory) / 'child.pid'
            script = ("import subprocess,sys,time,signal\n"
                      "signal.signal(signal.SIGINT,signal.SIG_IGN)\n"
                      "p=subprocess.Popen([sys.executable,'-c','import signal,time; "
                      "signal.signal(signal.SIGINT,signal.SIG_IGN); time.sleep(120)'])\n"
                      "open(sys.argv[1],'w').write(str(p.pid))\n"
                      "time.sleep(120)\n")
            with patch.object(campaign, 'STOP_TIMEOUT', .1):
                with self.assertRaises(subprocess.TimeoutExpired):
                    campaign.run_process([sys.executable, '-c', script, str(pidfile)],
                                         stdout=subprocess.DEVNULL, timeout=.5)
            with self.assertRaises(ProcessLookupError):
                os.kill(int(pidfile.read_text()), 0)

    def test_forced_stop_waits_after_group_kill(self):
        process = MagicMock(pid=123)
        process.wait.side_effect = [KeyboardInterrupt(), subprocess.TimeoutExpired('update', 10), 0]
        with patch.object(campaign.subprocess, 'Popen', return_value=process), \
                patch.object(campaign.os, 'killpg') as kill:
            with self.assertRaises(KeyboardInterrupt):
                campaign.run_process(['update'])
        self.assertEqual(kill.call_args.args, (123, campaign.signal.SIGKILL))
        self.assertEqual(process.wait.call_count, 3)


if __name__ == '__main__':
    unittest.main()
