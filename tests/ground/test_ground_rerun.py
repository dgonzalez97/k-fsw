"""Repeated hosted Robot cases must keep separate logs and simulated flash."""

from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'hil/resources'))
from Ground import Ground


class GroundRerun(unittest.TestCase):
    def test_same_robot_output_preserves_previous_run(self):
        with (tempfile.TemporaryDirectory() as root, patch('Ground.subprocess.run'),
              patch('Ground.NativeNode') as node, patch.object(Ground, 'start_bridge'),
              patch.object(Ground, 'ground_command')):
            output = Path(root) / 'ground-watchdog'
            pair = Ground()
            pair.open_ground_pair(str(output))
            pair.close_ground_pair()
            first = pair.output
            (first / 'bridge.log').write_text('previous bridge')
            (first / 'ground.bin').write_bytes(b'old flash')

            pair.open_ground_pair(str(output))
            pair.close_ground_pair()
            self.assertNotEqual(pair.output, first)
            self.assertEqual(pair.output.parent, output)
            self.assertEqual(node.call_args.args[2], pair.output / 'ground.bin')
            self.assertFalse((pair.output / 'ground.bin').exists())
            self.assertEqual((pair.output / 'bridge.log').read_text(), '')
            self.assertEqual((first / 'ground.bin').read_bytes(), b'old flash')
            self.assertEqual((first / 'bridge.log').read_text(), 'previous bridge')
