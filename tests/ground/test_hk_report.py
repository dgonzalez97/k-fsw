"""The Yamcs database keeps every bit of a value and every flag of a sample."""

import importlib.util
import io
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest

spec = importlib.util.spec_from_file_location(
    'hk_report', Path(__file__).resolve().parents[2] / 'tools/ground/hk-report.py')
hk_report = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hk_report)

NS = {'x': hk_report.XTCE_NS}


def report(*entries):
    return {'report': 0, 'node': 1, 'name': 'r', 'entries': [
        {'table': 51, 'offset': index * 8, 'parameter': f'p{index}', 'type': kind}
        for index, kind in enumerate(entries)]}


class XtceTests(unittest.TestCase):
    def types(self, *entries):
        root = hk_report.build_xtce([report(*entries)])
        return {node.get('name'): node
                for node in root.find('.//x:ParameterTypeSet', NS)}

    def test_64_bit_integers_say_so(self):
        # Yamcs cuts an engineering value to 32 bits when the type gives no size.
        types = self.types('u64', 'i64', 'u32')
        for name in ('gs_time_type', 'r_p0_type', 'r_p1_type'):
            self.assertEqual(types[name].get('sizeInBits'), '64', name)
        self.assertIn(types['r_p2_type'].get('sizeInBits'), (None, '32'))

    def test_an_unset_clock_is_not_an_incomplete_sample(self):
        flags = self.types('u8')['hk_flags_type']
        labels = {int(node.get('value')): node.get('label')
                  for node in flags.iterfind('.//x:Enumeration', NS)}
        self.assertEqual(labels, {0: 'complete', 1: 'incomplete', 2: 'complete, clock unset',
                                  3: 'incomplete, clock unset'})


class CheckTests(unittest.TestCase):
    def check(self, listing):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'list.txt'
            path.write_text(listing)
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as errors:
                status = hk_report.cmd_check(report('u32'), SimpleNamespace(capture=str(path)))
            return status, errors.getvalue()

    def test_a_parameter_in_another_table(self):
        self.assertEqual(self.check('51  0x00  p0  u32  r  5\n')[0], 0)
        status, errors = self.check('52  0x00  p0  u32  r  5\n')
        self.assertEqual(status, 1)
        self.assertIn('table', errors)
        # A local listing names the table, so there is no number to compare.
        self.assertEqual(self.check('temp_example  0x00  p0  u32  r  5\n')[0], 0)


if __name__ == '__main__':
    unittest.main()
