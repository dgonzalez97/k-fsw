#!/usr/bin/env python3
"""The identifier check passes a clean workspace and refuses duplicates and strays."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[1]
WORKSPACE = REPO.parent
TOOL = REPO / 'tools/ci/ids.py'
HEADERS = ('kfsw-services/include/kfsw/services/ids.h',
           'kfsw-services/include/kfsw/services/log.h')


class Ids(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='kfsw-ids-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        for header in HEADERS:
            target = self.root / header
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(WORKSPACE / header, target)
        self.write('k-fsw/app/src/tables.c',
                   '#define KFSW_PARAM_TABLE_BOARD 1U\n'
                   '#define KFSW_COMMAND_ID_NOOP 1U\n'
                   'const struct kfsw_param_definition_set board = {\n'
                   '\t.table = KFSW_PARAM_TABLE_BOARD,\n};\n')
        self.write('kfsw-services/include/kfsw/services/fbo.h',
                   '#define KFSW_FBO_PARAM_TABLE_ID 34U\n'
                   '#define KFSW_COMMAND_ID_FBO_RUN 20U\n'
                   'enum kfsw_event_source {\n\tKFSW_EVENT_SOURCE_FBO = 5,\n};\n')
        self.write('kfsw-services/src/fbo_table.c',
                   'const struct kfsw_param_definition_set fbo = {\n'
                   '\t.table = KFSW_FBO_PARAM_TABLE_ID,\n};\n')
        self.write('kfsw-modules/radio/include/radio.h',
                   '#define KFSW_RADIO_PARAM_TABLE_ID 50U\n'
                   '#define KFSW_COMMAND_ID_RADIO_SEND 40U\n')
        self.write('kfsw-modules/radio/src/radio_table.c',
                   'const struct kfsw_param_definition_set radio = {\n'
                   '\t.table = KFSW_RADIO_PARAM_TABLE_ID,\n};\n')

    def write(self, relative, text):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def run_check(self):
        return subprocess.run([sys.executable, str(TOOL), str(self.root)],
                              capture_output=True, text=True, check=False)

    def assert_failure(self, expected):
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('IDS RESULT: FAIL', result.stdout)
        self.assertIn(expected, result.stdout)

    def test_clean_workspace_passes(self):
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('3 param tables, 3 command ids, 1 event sources', result.stdout)

    def test_the_real_workspace_passes(self):
        result = subprocess.run([sys.executable, str(TOOL), str(WORKSPACE)],
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_duplicate_command_across_repositories(self):
        self.write('kfsw-services/include/kfsw/services/other.h',
                   '#define KFSW_COMMAND_ID_OTHER 20U\n')
        self.assert_failure('COMMAND_ID: 20 is given out twice')

    def test_duplicate_table(self):
        self.write('kfsw-services/src/other_table.c',
                   '#define KFSW_OTHER_PARAM_TABLE_ID 34U\n'
                   'const struct kfsw_param_definition_set other = {\n'
                   '\t.table = KFSW_OTHER_PARAM_TABLE_ID,\n};\n')
        self.assert_failure('PARAM_TABLE: 34 is given out twice')

    def test_duplicate_event_source(self):
        self.write('kfsw-services/include/kfsw/services/more.h',
                   'enum more {\n\tKFSW_EVENT_SOURCE_MORE = 5,\n};\n')
        self.assert_failure('EVENT_SOURCE: 5 is given out twice')

    def test_module_number_in_the_service_band(self):
        self.write('kfsw-modules/radio/include/extra.h', '#define KFSW_COMMAND_ID_RADIO_X 30U\n')
        self.assert_failure('outside the MODULE band 40..99 of kfsw-modules')

    def test_literal_table_outside_the_core_band(self):
        self.write('k-fsw/app/src/late.c',
                   'const struct kfsw_param_definition_set late = {\n\t.table = 30U,\n};\n')
        self.assert_failure('outside the CORE band 1..24 of k-fsw')

    def test_duplicate_log_module(self):
        log = self.root / HEADERS[1]
        log.write_text(log.read_text().replace('KFSW_LOG_MODULE_BOOT,',
                                               'KFSW_LOG_MODULE_BOOT = 0,', 1))
        self.assert_failure('LOG_MODULE: 0 is given out twice')

    def test_parameter_member_of_another_type(self):
        for kind, good, bad in (('U32', 'changed', 'changed_text'),
                                ('STRING', 'default_text', 'default_value.u32'),
                                ('DATA', 'validate_data', 'validate')):
            for member, passes in ((good, True), (bad, False)):
                self.write('kfsw-services/src/late_table.c',
                           'const struct kfsw_param_definition late[] = {\n'
                           '\t{\n\t\t.name = "a",\n'
                           f'\t\t.type = KFSW_PARAM_{kind},\n'
                           f'\t\t.{member} = x,\n\t}},\n}};\n')
                with self.subTest(kind=kind, member=member):
                    if passes:
                        self.assertEqual(self.run_check().returncode, 0)
                    else:
                        self.assert_failure(f'a KFSW_PARAM_{kind} parameter sets .'
                                            + member.partition('.')[0])

    def test_tests_and_comments_are_ignored(self):
        self.write('k-fsw/app/tests/fixture.c', '#define KFSW_COMMAND_ID_FIXTURE 1U\n')
        self.write('k-fsw/app/src/note.c', '/*\n#define KFSW_COMMAND_ID_OLD 1U\n*/\n')
        self.assertEqual(self.run_check().returncode, 0)


if __name__ == '__main__':
    unittest.main()
