"""Gaps and definitions in the store, over the orders a node really sends."""

import importlib.util
from contextlib import redirect_stderr
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[2] / 'tools/ground'
spec = importlib.util.spec_from_file_location('hk_store', TOOLS / 'hk_store.py')
hk_store = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hk_store)

START = 1700000000
REPORT_0 = 'report: 0\nentries: [{type: u8}]\n'


def sample(sequence, seconds=None, report=0, count=1):
    """One collection a second, as the sequence says, unless told otherwise."""
    seconds = START + sequence if seconds is None else seconds
    return struct.pack('>BBHIBB', 1, report, sequence % 65536, seconds, count,
                       0 if seconds else 2) + bytes(count)


class StoreTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.path = Path(self.temporary.name) / 'pass.db'

    def store(self, document=None):
        store = hk_store.Store(self.path, document)
        self.addCleanup(store.close)
        return store

    def gaps(self, *batches):
        """Each batch is one reply, ten seconds after the one before."""
        store = self.store()
        for index, batch in enumerate(batches):
            for frame in batch:
                store.record(1, frame, 10000 * index)
        return store.connection.execute(
            'SELECT after_sequence, before_sequence, missing FROM gap').fetchall()

    def test_a_reply_arrives_newest_first(self):
        # hk_csp.c answers --count 4 with ages 0, 1, 2 and 3.
        self.assertEqual(self.gaps([sample(n) for n in (8, 7, 6, 5)],
                                   [sample(n) for n in (12, 11, 10, 9)]), [])
        self.assertEqual(self.gaps([sample(n, report=1) for n in (8, 7, 4, 3)]), [(4, 7, 2)])

    def test_a_repeated_sample_is_not_a_gap(self):
        self.assertEqual(self.gaps([sample(3), sample(2)], [sample(3), sample(2)],
                                   [sample(4)]), [])

    def test_the_wrap_is_one_step_in_both_orders(self):
        self.assertEqual(self.gaps([sample(n) for n in (65537, 65536, 65535, 65534)]), [])

    def test_a_restart_begins_a_new_series(self):
        later = START + 100000
        self.assertEqual(self.gaps([sample(500), sample(499)],
                                   [sample(1, later + 1), sample(0, later)],
                                   [sample(3, later + 3)]), [(1, 3, 1)])

    def test_a_restart_that_loses_the_clock(self):
        self.assertEqual(self.gaps([sample(500), sample(499)],
                                   [sample(1, 0), sample(0, 0)], [sample(3, 0)]), [(1, 3, 1)])

    def test_a_restart_from_a_high_sequence_begins_a_new_series(self):
        # Going back from 40000 to 0 looks like 25536 steps forward.
        later = START + 40100
        self.assertEqual(self.gaps([sample(40000), sample(39999)],
                                   [sample(1, later + 1), sample(0, later)],
                                   [sample(3, later + 3)]), [(1, 3, 1)])

    def test_a_restart_from_a_high_sequence_without_a_clock(self):
        self.assertEqual(self.gaps([sample(65000, 0), sample(64999, 0)],
                                   [sample(1, 0), sample(0, 0)], [sample(3, 0)]), [(1, 3, 1)])

    def test_a_gap_across_the_wrap_is_still_a_gap(self):
        self.assertEqual(self.gaps([sample(65530), sample(65529)],
                                   [sample(65541), sample(65540)]), [(65530, 4, 9)])
        self.assertEqual(self.gaps([sample(65530, 0, report=1)],
                                   [sample(65541, 0, report=1)])[1:], [(65530, 5, 10)])

    def test_a_long_outage_across_the_wrap_is_still_a_gap(self):
        self.assertEqual(self.gaps([sample(65000)], [sample(66000)]), [(65000, 464, 999)])

    def test_an_older_store_gets_the_corrected_view(self):
        store = self.store()
        store.connection.executescript('DROP VIEW gap; CREATE VIEW gap AS SELECT 1 AS wrong;')
        store.close()
        self.assertEqual(self.gaps([sample(2), sample(1)]), [])

    def test_only_samples_of_its_report_point_at_a_definition(self):
        store = self.store(REPORT_0)
        with redirect_stderr(io.StringIO()) as errors:
            store.record(1, sample(1), 0)
            store.record(1, sample(1, report=1), 0)
            store.record(1, sample(2, count=2), 0)
            store.record(1, sample(3, count=2), 0)
        linked = [row[0] is not None for row in store.connection.execute(
            'SELECT definition FROM sample ORDER BY id')]
        self.assertEqual(linked, [True, False, False, False])
        # Another report is normal on a shared link; another layout is not.
        self.assertEqual(errors.getvalue().count('2 values'), 1)

    def test_a_definition_without_a_report_is_refused(self):
        with self.assertRaises(ValueError):
            hk_store.Store(self.path, 'entries: []\n')


if __name__ == '__main__':
    sys.exit(unittest.main())
