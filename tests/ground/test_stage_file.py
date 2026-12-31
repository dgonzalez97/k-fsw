"""Staging never discards what the flash file already holds."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOL = Path(__file__).resolve().parents[2] / 'tools/ground/stage-file.py'


class StageFileTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.flash = Path(self.temporary.name) / 'flash.bin'
        self.source = Path(self.temporary.name) / 'source.txt'
        self.source.write_text('noop\n')

    def stage(self, *options, offset='0x100000', size='0x40000', name='/a.txt'):
        return subprocess.run(
            [sys.executable, str(TOOL), '--flash', str(self.flash), '--offset', offset,
             '--size', size, *options, str(self.source), name],
            capture_output=True, text=True, timeout=60)

    def test_a_second_file_joins_the_first(self):
        self.assertEqual(self.stage().returncode, 0)
        first = self.flash.read_bytes()
        self.assertEqual(self.stage(name='/dir/b.txt').returncode, 0)
        self.assertNotEqual(self.flash.read_bytes(), first)
        self.assertIn(b'a.txt', self.flash.read_bytes())

    def test_a_partition_that_does_not_mount_is_left_alone(self):
        self.assertEqual(self.stage().returncode, 0)
        before = self.flash.read_bytes()
        result = self.stage('--block-size', '8192')
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertEqual(self.flash.read_bytes(), before)

    def test_a_flash_file_of_another_size_is_left_alone(self):
        before = b'\xff' * 0x200000 + b'kept'
        self.flash.write_bytes(before)
        self.assertNotEqual(self.stage().returncode, 0)
        self.assertEqual(self.flash.read_bytes(), before)

    def test_a_partition_outside_the_flash_is_refused(self):
        self.assertNotEqual(self.stage(offset='0x1f0000').returncode, 0)
        self.assertFalse(self.flash.exists())


if __name__ == '__main__':
    unittest.main()
