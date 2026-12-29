#!/usr/bin/env python3
"""Check observed update phases, worktree identity and bounded activation."""

import argparse
from contextlib import ExitStack
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import MagicMock, patch

REPO = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('can_update', REPO / 'tests/hil/fwu/can-update.py')
update = importlib.util.module_from_spec(spec)
spec.loader.exec_module(update)


class Activation(unittest.TestCase):
    def test_acceptance_waits_for_ready_and_scheduled_swap(self):
        ground, board = MagicMock(), MagicMock()
        board.run.side_effect = ['state: activating\nswap_scheduled: no',
                                 'state: ready\nswap_scheduled: yes']
        with patch.object(update.time, 'sleep'):
            update.activate(ground, board)
        ground.run.assert_called_once_with('fwu_lite flash 2 1234', 'Node 2 activation accepted;')
        self.assertEqual(board.run.call_count, 2)

    def test_unknown_activation_outcome_is_not_retried(self):
        ground, board = MagicMock(), MagicMock()
        ground.run.side_effect = RuntimeError('outcome-unknown; reconcile')
        with self.assertRaisesRegex(RuntimeError, 'outcome-unknown'):
            update.activate(ground, board)
        board.run.assert_not_called()
        self.assertEqual(ground.run.call_count, 1)

    def test_no_ready_state_times_out(self):
        ground, board = MagicMock(), MagicMock()
        board.run.return_value = 'state: verified\nswap_scheduled: no'
        with patch.object(update.time, 'monotonic', side_effect=[0, 0, 0, 2]), \
                patch.object(update.time, 'sleep'):
            with self.assertRaisesRegex(RuntimeError, 'reconcile'):
                update.activate(ground, board, timeout=1)
        board.reboot.assert_not_called()


class Sources(unittest.TestCase):
    def test_k_fsw_identity_uses_executing_worktree(self):
        commands = []
        def git(command, **kwargs):
            commands.append(command)
            if 'rev-parse' in command:
                return 'a' * 40 + '\n'
            return b''
        with patch.object(update.subprocess, 'check_output', side_effect=git):
            sources = update.source_identities(Path('/workspace/isolated-checkout'))
        self.assertEqual(set(sources), {'k-fsw', 'kfsw-platform', 'kfsw-services', 'kfsw-comms', 'kfsw-modules'})
        self.assertTrue(all(command[2] == '/workspace/isolated-checkout' for command in commands[:3]))
        self.assertEqual(commands[3][2], '/workspace/kfsw-platform')


class Phases(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-update-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.image = self.root / 'candidate.bin'
        self.image.write_bytes(b'candidate')
        self.args = argparse.Namespace(image=self.image, ground=self.root / 'ground',
            serial='/dev/serial/by-id/fixture', interface='can0', board_prompt='prompt',
            revision='candidate', reboot_pin='1234', stack_check=False)

    def exercise(self, failed_trial=None, failed_confirmation=False):
        board, ground = MagicMock(), MagicMock()
        board.run.return_value = 'state: verified\nswap_scheduled: no'
        def run(command, expected=None, **kwargs):
            if failed_confirmation and command == 'mcuboot confirm':
                raise RuntimeError('confirmation failed')
            return 'state: verified\nswap_scheduled: no'
        board.run.side_effect = run
        trials = 0
        def trial(*unused):
            nonlocal trials
            trials += 1
            if failed_trial == trials:
                raise RuntimeError('trial failed')
        with ExitStack() as stack:
            stack.enter_context(patch.object(update, 'can_state', return_value={
                'linkinfo': {'info_data': {'state': 'ERROR-ACTIVE'}}}))
            for name in ('check_can', 'check_link', 'activate', 'stop_process'):
                stack.enter_context(patch.object(update, name))
            stack.enter_context(patch.object(update, 'source_identities', return_value={}))
            traffic = stack.enter_context(patch.object(update, 'other_traffic'))
            stack.enter_context(patch.object(update, 'Console', side_effect=[board, ground]))
            stack.enter_context(patch.object(update, 'check_trial', side_effect=trial))
            stack.enter_context(patch.object(update, 'remote_revision', side_effect=['baseline', 'baseline', 'candidate']))
            stack.enter_context(patch.object(update.os, 'open', return_value=42))
            stack.enter_context(patch.object(update.os, 'close'))
            stack.enter_context(patch.object(update.termios, 'tcgetattr'))
            stack.enter_context(patch.object(update.termios, 'tcsetattr'))
            stack.enter_context(patch.object(update.serial, 'Serial'))
            stack.enter_context(patch.object(update.subprocess, 'run'))
            stack.enter_context(patch.object(update.subprocess, 'Popen'))
            update.run_test(self.args, self.root)
            traffic.assert_called_once_with('can0')

    def phases(self):
        return json.loads((self.root / 'phases.json').read_text())

    def test_interrupted_phase_write_preserves_previous_observations(self):
        phases = []
        update.record_phase(self.root, phases, 'baseline', confirmed=True)
        previous = (self.root / 'phases.json').read_bytes()
        def interrupted(path, data):
            path.write_bytes(b'partial write')
            raise KeyboardInterrupt()
        with patch.object(Path, 'write_text', autospec=True, side_effect=interrupted):
            with self.assertRaises(KeyboardInterrupt):
                update.record_phase(self.root, phases, 'ftp-trial', confirmed=False)
        self.assertEqual((self.root / 'phases.json').read_bytes(), previous)

    def test_all_phases_record_observed_confirmation(self):
        self.exercise()
        self.assertEqual([phase['phase'] for phase in self.phases()],
                         ['baseline', 'ftp-trial', 'reverted', 'lite-trial', 'confirmed'])
        self.assertEqual([phase['confirmed'] for phase in self.phases()], [True, False, True, False, True])

    def test_failed_trial_preserves_only_prior_phases(self):
        with self.assertRaisesRegex(RuntimeError, 'trial failed'):
            self.exercise(failed_trial=2)
        self.assertEqual([phase['phase'] for phase in self.phases()], ['baseline', 'ftp-trial', 'reverted'])

    def test_first_trial_failure_keeps_only_baseline(self):
        with self.assertRaisesRegex(RuntimeError, 'trial failed'):
            self.exercise(failed_trial=1)
        self.assertEqual([phase['phase'] for phase in self.phases()], ['baseline'])

    def test_failed_confirmation_has_no_confirmed_phase(self):
        with self.assertRaisesRegex(RuntimeError, 'confirmation failed'):
            self.exercise(failed_confirmation=True)
        self.assertEqual(self.phases()[-1]['phase'], 'lite-trial')


if __name__ == '__main__':
    unittest.main()
