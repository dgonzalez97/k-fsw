"""Numeric reply fragments must not accept prefixes of different values."""

from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'hil/resources'))
from Ground import Ground
from firmware_fixture import NativeNode


class Reconnect(unittest.TestCase):
    def test_only_fresh_boot_output_can_reconnect_the_existing_nodes(self):
        with tempfile.TemporaryDirectory() as directory:
            pair = Ground()
            pair.flight = NativeNode('/unused', directory)
            pair.flight.log = Path(directory) / 'node.log'
            old = ('uart_1 connected to pseudotty: /old/pty\n'
                   '@READY uptime_ms=1\n@SERVICES ok failures=0\n')
            pair.flight.log.write_text(old)
            pair.flight.process = Mock()
            pair.flight.process.poll.return_value = 0
            with patch.object(pair, 'stop_bridge'), patch.object(pair, 'start_bridge') as start:
                with self.assertRaises(AssertionError):
                    pair.reconnect_ground_pair(len(old))
                start.assert_not_called()
                pair.flight.log.write_text(old + 'uart_1 connected to pseudotty: /new/pty\n')
                with self.assertRaises(AssertionError):
                    pair.reconnect_ground_pair(len(old))
                start.assert_not_called()
                pair.flight.log.write_text(old + old.replace('/old/pty', '/new/pty'))
                pair.reconnect_ground_pair(len(old))
                start.assert_called_once()
                self.assertEqual(pair.flight.device, '/new/pty')

    def test_bridge_readiness_cannot_be_reused_after_restart(self):
        with tempfile.TemporaryDirectory() as directory:
            pair = Ground()
            pair.output = Path(directory)
            pair.flight = Mock(device='/flight/pty')
            pair.ground = Mock(device='/ground/pty')
            pair.baud = ''
            pair.drop_param_reply = False
            (pair.output / 'bridge.log').write_text('starting data transfer loop\n')
            ready = pair.output / 'link.ready'
            ready.touch()
            process = Mock()
            process.poll.return_value = None
            with (pair.output / 'bridge.log').open('a') as pair.bridge_log, \
                    patch('Ground.subprocess.Popen', return_value=process), \
                    patch('Ground.time.monotonic', side_effect=[0, 0, 6]), \
                    patch('Ground.time.sleep'), self.assertRaises(AssertionError):
                pair.start_bridge()
            self.assertFalse(ready.exists())
            pair.stop_bridge()
            pair.stop_bridge()
            process.terminate.assert_called_once()


class Responses(unittest.TestCase):
    def test_complete_tokens_in_compound_replies(self):
        ground = Ground()
        cases = [
            ('contacts: 1 last_node: 19', 'contacts: 10 last_node: 19', 'contacts: 1'),
            ('1:boot_trial_valid = 0', '1:boot_trial_valid = 01', '1:boot_trial_valid = 0'),
            ('report 0 every 1000 ms', 'report 0 every 10000 ms', 'report 0 every 1000 ms'),
            ('run absent.txt: -2', 'run absent.txt: -20', 'run absent.txt: -2'),
            ('CSP node: 16\nCSP node: 19', 'CSP node: 160', 'CSP node: 16'),
            ('19/14 -> KISS direct', '119/14 -> KISS direct', '19/14 -> KISS direct'),
            ('bytes=256', 'bytes=2560', 'bytes=256'),
            ('selected: 2', 'selected: -2', 'selected: 2'),
            ('selected: 2', 'selected: 2.5', 'selected: 2'),
            ('node: 1', 'last_node: 1', 'node: 1'),
            ('board 0x00', 'board 0x00a', 'board 0x00'),
            ('\x1b[0mnode 19 UHF module: absent',
             '\x1b[0mnode 190 UHF module: absent', 'node 19 UHF module: absent'),
        ]
        for good, bad, expected in cases:
            with self.subTest(expected=expected):
                ground.response_should_contain(good, expected)
                with self.assertRaises(AssertionError):
                    ground.response_should_contain(bad, expected)


if __name__ == '__main__':
    unittest.main()
