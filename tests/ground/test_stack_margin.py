"""Replay the L496 console with an older, healthy reading still in resmon show."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / 'hil/stm32/nucleo-l496zg/stack-margin.sh'
REPORT = ('threads: 12 read, 0 unmeasured\r\n'
          'worst_used: 85% on worker\r\n'
          'tightest: 128 of 512 bytes on idle\r\n')
SERIAL = """
import os
import time
from contextlib import nullcontext
from unittest.mock import Mock

time.sleep = lambda seconds: None

def Serial(*args, **kwargs):
    replies = {'status': 'board: nucleo_l496zg/stm32l496xx',
               'resmon show': os.environ['PREVIOUS'],
               'resmon sample': os.environ['SAMPLE']}
    link = Mock()

    def write(data):
        link.read.return_value = replies[data.decode().strip()].encode()

    link.write = write
    return nullcontext(link)
"""


class StackMargin(unittest.TestCase):
    def replay(self, sample, status, marker):
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / 'serial.py'
            fixture.write_text(SERIAL)
            env = dict(os.environ, PYTHONPATH=directory, KFSW_HIL_SHAPE='',
                       KFSW_NUCLEO_CONSOLE=str(fixture), KFSW_STACK_FLOOR_BYTES='128',
                       PREVIOUS=REPORT.replace('128', '256'), SAMPLE=sample)
            result = subprocess.run([SCRIPT], env=env, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        self.assertIn('STACK MARGIN RESULT: ' + marker, result.stdout)

    def test_floor_is_inclusive(self):
        self.replay(REPORT, 0, 'PASS floor=128 tightest=128')

    def test_previous_sweep_cannot_mask_a_failure(self):
        for sample in ('', 'Sweep failed: -61', REPORT + 'Sweep failed: -61', REPORT + REPORT,
                       REPORT.replace('128', '513'), REPORT.replace('85%', '101%'),
                       REPORT.replace('128', '127'), REPORT.replace('12 read', '0 read'),
                       REPORT.replace('0 unmeasured', '1 unmeasured')):
            with self.subTest(sample=sample):
                self.replay(sample, 1, 'FAIL')

    def test_image_without_resmon_skips(self):
        self.replay('resmon: command not found', 0, 'NOT RUN')
