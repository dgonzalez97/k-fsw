"""Startup supervision timing captures: parsing, rejection and candidate limits."""

from contextlib import redirect_stdout
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest

TOOL = Path(__file__).resolve().parents[2] / 'tools' / 'startup-supervision-timing.py'
SPEC = importlib.util.spec_from_file_location('startup_supervision_timing', TOOL)
timing = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(timing)

META = """@META fingerprint=abc123
@META profile=native_sim
@META clock=native_sim
@META workload={workload}
"""
BODY = """noise before
@TIMING begin samples=2 overflow=0
@TIMING stage id=1 name=identity budget_ms=1000 duration_ms={identity}
@TIMING stage id=2 name=storage budget_ms=30000 duration_ms=420
@TIMING takeover_ms=3
@TIMING evaluations=40 late_max_ms=1 duration_max_us=80
@TIMING queue_gap_max_ms={gap}
@TIMING end
uart:~$
"""


def capture(workload='fresh', identity=12, gap=251, meta=None, body=None):
    text = (meta if meta is not None else META.format(workload=workload))
    text += body if body is not None else BODY.format(identity=identity, gap=gap)
    return text


def stage_capture(name, budget, duration):
    body = BODY.format(identity=12, gap=251).replace(
        'name=identity budget_ms=1000 duration_ms=12',
        f'name={name} budget_ms={budget} duration_ms={duration}')
    return capture(body=body)


class ParseTest(unittest.TestCase):

    def test_a_complete_capture_is_parsed(self):
        parsed = timing.parse(capture())
        self.assertEqual(parsed['samples'], 2)
        self.assertEqual(parsed['stages'][0],
                         {'id': 1, 'name': 'identity', 'budget_ms': 1000, 'duration_ms': 12})
        self.assertEqual(parsed['queue_gap_max_ms'], 251)
        self.assertEqual(parsed['meta']['workload'], 'fresh')

    def test_an_incomplete_capture_is_rejected(self):
        truncated = capture().split('@TIMING end')[0]
        with self.assertRaisesRegex(timing.CaptureError, 'incomplete'):
            timing.parse(truncated)

    def test_missing_samples_are_rejected(self):
        body = BODY.format(identity=1, gap=1).replace(
            '@TIMING stage id=2 name=storage budget_ms=30000 duration_ms=420\n', '')
        with self.assertRaisesRegex(timing.CaptureError, '2 samples announced, 1 present'):
            timing.parse(capture(body=body))

    def test_overflow_is_rejected(self):
        body = BODY.format(identity=1, gap=1).replace('overflow=0', 'overflow=3')
        with self.assertRaisesRegex(timing.CaptureError, 'overflowed'):
            timing.parse(capture(body=body))

    def test_missing_metadata_is_rejected(self):
        meta = META.format(workload='x').replace('@META clock=native_sim\n', '')
        with self.assertRaisesRegex(timing.CaptureError, 'missing metadata clock'):
            timing.parse(capture(meta=meta))

    def test_no_timing_at_all_is_rejected(self):
        with self.assertRaisesRegex(timing.CaptureError, 'no @TIMING begin'):
            timing.parse(META.format(workload='x'))


class SummaryTest(unittest.TestCase):

    def test_maxima_and_candidates_across_workloads(self):
        captures = [timing.parse(capture('fresh', identity=12, gap=251), 'a'),
                    timing.parse(capture('restored', identity=140, gap=270), 'b')]
        summary = timing.summarise(captures, margin=2.0, step_ms=100)
        identity = summary['stages']['identity']
        self.assertEqual(identity['samples'], 2)
        self.assertEqual(identity['max_ms'], 140)
        self.assertEqual(identity['candidate_ms'], 300)
        self.assertFalse(identity['over_budget'])
        self.assertEqual(summary['stages']['storage']['candidate_ms'], 900)
        self.assertEqual(summary['queue_gap_max_ms'], 270)
        self.assertEqual(summary['queue_deadline_candidate_ms'], 600)
        self.assertEqual(summary['workloads'], ['fresh', 'restored'])
        self.assertIn('proposal', summary['status'])
        self.assertTrue(any('physical watchdog' in item for item in summary['not_covered']))

    def test_mismatched_images_are_not_mixed(self):
        other = META.format(workload='x').replace('abc123', 'def456')
        captures = [timing.parse(capture(), 'a'), timing.parse(capture(meta=other), 'b')]
        with self.assertRaisesRegex(timing.CaptureError, 'fingerprint'):
            timing.summarise(captures)

    def test_a_stage_over_its_budget_is_flagged(self):
        summary = timing.summarise([timing.parse(capture(identity=1500))])
        self.assertTrue(summary['stages']['identity']['over_budget'])

    def summarise_stage(self, name, *samples):
        captures = [timing.parse(stage_capture(name, budget, duration))
                    for budget, duration in samples]
        return timing.summarise(captures)['stages'][name]

    def test_each_sample_is_judged_against_its_own_budget(self):
        # (budget, duration) pairs, with whether any sample broke its own budget.
        cases = [([(1000, 900), (5000, 4000)], False),
                 ([(1000, 1500), (5000, 4000)], True),
                 ([(1000, 1000), (5000, 5000)], False),
                 ([(1000, 1001), (5000, 10)], True)]
        for samples, over_budget in cases:
            for order in (samples, samples[::-1]):
                with self.subTest(order=order):
                    entry = self.summarise_stage('setup', *order)
                    self.assertIs(entry['over_budget'], over_budget)
                    self.assertEqual(entry['samples'], 2)
                    self.assertEqual(entry['max_ms'], max(d for _, d in samples))
                    self.assertIsNone(entry['budget_ms'])
                    self.assertIsNone(entry['candidate_ms'])

    def test_a_budget_seen_again_does_not_hide_the_mix(self):
        entry = self.summarise_stage('setup', (1000, 1), (5000, 1), (1000, 1))
        self.assertIsNone(entry['budget_ms'])
        self.assertIsNone(entry['candidate_ms'])

    def test_boot_delay_never_gets_a_candidate(self):
        uniform = self.summarise_stage('boot_delay', (1500, 520), (1500, 510))
        self.assertEqual(uniform['budget_ms'], 1500)
        self.assertIsNone(uniform['candidate_ms'])
        self.assertFalse(uniform['over_budget'])
        mixed = self.summarise_stage('boot_delay', (1000, 1), (6000, 5010))
        self.assertIsNone(mixed['budget_ms'])
        self.assertIsNone(mixed['candidate_ms'])
        self.assertFalse(mixed['over_budget'])
        self.assertTrue(self.summarise_stage('boot_delay', (1500, 1501))['over_budget'])

    def test_the_command_line_prints_null_for_a_mixed_budget(self):
        with tempfile.TemporaryDirectory(prefix='kfsw-timing-') as root:
            paths = []
            for budget, duration in ((1000, 900), (5000, 4000)):
                paths.append(Path(root) / f'{budget}.txt')
                paths[-1].write_text(stage_capture('setup', budget, duration))
            output = io.StringIO()
            with redirect_stdout(output):
                self.assertEqual(timing.main([str(path) for path in paths]), 0)
        setup = json.loads(output.getvalue())['stages']['setup']
        self.assertIsNone(setup['budget_ms'])
        self.assertIsNone(setup['candidate_ms'])
        self.assertFalse(setup['over_budget'])

    def test_the_command_line_rejects_bad_evidence(self):
        self.assertEqual(timing.main(['/nonexistent/capture.txt']), 1)


if __name__ == '__main__':
    unittest.main()
