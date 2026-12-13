#!/usr/bin/env python3
"""Exercise requirement schema and test reference failures."""

import copy
from collections import Counter
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[1]
TOOL = REPO / 'tools/requirement_trace.py'
SPEC = importlib.util.spec_from_file_location('requirement_trace', TOOL)
TRACE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(TRACE)


class Requirements(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-requirements-')
        self.addCleanup(temporary.cleanup)
        self.path = Path(temporary.name) / 'requirements.json'
        self.spec = json.loads((REPO / 'tests/requirements/release/requirements.json').read_text())

    def check(self, raw=None):
        self.path.write_text(json.dumps(self.spec) if raw is None else raw)
        return subprocess.run([sys.executable, str(TOOL), str(self.path)],
                              capture_output=True, text=True, check=False)

    def test_valid(self):
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('PASS', result.stdout)

    def test_legacy_hil_kind(self):
        self.spec['requirements'][0]['verification'][0]['kind'] = 'hil'
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_invalid_schema(self):
        for spec in ({}, {'version': True, 'requirements': []},
                     {'version': 2, 'requirements': []},
                     {'version': 1, 'requirements': []}):
            with self.subTest(spec=spec):
                self.spec = spec
                self.assertEqual(self.check().returncode, 1)

    def test_invalid_requirement(self):
        original = copy.deepcopy(self.spec)
        for field, value in (('id', 'bad'), ('description', ' '), ('verification', []),
                             ('verification', [{'kind': 'flight', 'test': 'tests/release-test.py'}]),
                             ('extra', 'ignored')):
            with self.subTest(field=field, value=value):
                self.spec = copy.deepcopy(original)
                self.spec['requirements'][0][field] = value
                self.assertEqual(self.check().returncode, 1)

    def test_missing_field(self):
        del self.spec['requirements'][0]['verification']
        self.assertEqual(self.check().returncode, 1)

    def test_duplicate_identifier(self):
        self.spec['requirements'].append(self.spec['requirements'][0])
        result = self.check()
        self.assertEqual(result.returncode, 1)
        self.assertIn('duplicate requirement', result.stderr)

    def test_invalid_test_reference(self):
        for name in ('tests/missing.py', 'tests/../tools/release.py', '/etc/passwd',
                     'tests/ground', 'tests//release-test.py'):
            with self.subTest(name=name):
                self.spec['requirements'][0]['verification'][0]['test'] = name
                result = self.check()
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertNotIn('PASS', result.stdout)

    def test_invalid_json_and_duplicate_keys(self):
        for raw in ('{', '{"version":1,"version":1,"requirements":[]}'):
            with self.subTest(raw=raw):
                self.assertEqual(self.check(raw).returncode, 1)

    def test_missing_file(self):
        result = subprocess.run([sys.executable, str(TOOL), str(self.path)],
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 1)

    def test_flowdown_matrix_and_counts_match_manifest(self):
        records = TRACE.load_requirements(
            REPO / 'tests/requirements/boot-update/requirements.json')['requirements']
        document = (REPO / 'docs/testing/boot-update-flowdown.md').read_text()
        matrix = document.split('## Traceability matrix\n', 1)[1].split('\n## ', 1)[0]
        rows = [line for line in matrix.splitlines() if '**KFSW-' in line]
        self.assertEqual(len(rows), len(records))
        counts = Counter()
        for record in records:
            with self.subTest(identifier=record['id']):
                row = next(line for line in rows if f"**{record['id']}**" in line)
                existing = any(v['test'] != 'none' for v in record['verification'])
                missing = any(v['test'] == 'none' for v in record['verification'])
                disposition = record['disposition']
                if disposition == 'deviation':
                    status = 'DEVIATION'
                elif disposition == 'not_applicable':
                    status = 'not applicable'
                else:
                    status = 'partially' if existing and missing else 'gap' if missing else 'covered'
                counts[status] += 1
                self.assertTrue(row.endswith(f'| {status} |'), row)
                for verification in record['verification']:
                    if verification['test'] != 'none':
                        self.assertIn(verification['test'], row)
                        self.assertIn(verification['case'], row)
                    elif disposition == 'applicable':
                        self.assertIn(verification['reason'], document)
                for parent in record['parents']:
                    self.assertIn(parent.get('requirement', parent['section']), row)
        count_table = document.split('## Counts\n', 1)[1].split('## Traceability matrix', 1)[0]
        for status, count in counts.items():
            self.assertIn(f'| {status} | {count} |', count_table)
        parents = {(p['document'], p['section'], p.get('requirement'))
                   for record in records for p in record['parents']}
        self.assertIn(f'| Total unique parents | {len(parents)} |', count_table)
        gaps = [v for record in records if record['disposition'] == 'applicable'
                for v in record['verification'] if v['test'] == 'none']
        self.assertIn(f'{len(gaps)} missing verification entries', count_table)
        backlog = document.split('## Verification backlog\n', 1)[1].split('\n## ', 1)[0]
        self.assertEqual(sum(line.startswith('- KFSW-') for line in backlog.splitlines()),
                         len(gaps))
        rfc = {requirement for doc, section, requirement in parents if doc == 'RFC 9124'}
        self.assertEqual(len(rfc), 35)
        self.assertEqual(sum(name.startswith('REQ.SEC.') for name in rfc), 21)
        self.assertEqual(sum(name.startswith('REQ.USE.') for name in rfc), 14)


class Flowdown(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-flowdown-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.path = self.root / 'requirements.json'
        self.unit = self.root / 'tests/unit/demo/src/main.c'
        self.unit.parent.mkdir(parents=True)
        self.unit.write_text('/* ZTEST(demo, fake) */\n'
                             'const char *s = "ZTEST(demo, string)";\n'
                             '// ZTEST(demo, commented)\n'
                             'ZTEST( demo,\n good ) {}\n')
        robot = self.root / 'tests/hil/demo.robot'
        robot.parent.mkdir(parents=True)
        robot.write_text('*** Settings ***\nDocumentation    Description\n'
                         '*** Test Cases ***\nReal Case\n'
                         '    [Tags]    physical\n    No Operation\n'
                         'Hosted Case\n    [Tags]    software\n    No Operation\n'
                         '*** Keywords ***\nNot A Case\n    No Operation\n')
        self.record = {
            'id': 'KFSW-BOOT-001', 'description': 'Check the image.',
            'parents': [{'document': 'RFC 9019', 'section': '4.1'}],
            'disposition': 'applicable',
            'verification': [{'kind': 'software', 'test': 'tests/unit/demo/src/main.c',
                              'suite': 'demo', 'case': 'good'}],
        }

    def check(self):
        self.path.write_text(json.dumps({'version': 1, 'requirements': [self.record]}))
        return TRACE.load_requirements(self.path, root=self.root)

    def test_valid_unit_and_physical_robot(self):
        self.record['verification'].append({
            'kind': 'physical', 'test': 'tests/hil/demo.robot',
            'suite': 'Demo', 'case': 'Real Case'})
        self.check()
        self.record['verification'][1]['kind'] = 'hil'
        self.check()

    def test_hosted_robot_is_software(self):
        self.record['verification'] = [{
            'kind': 'software', 'test': 'tests/hil/demo.robot',
            'suite': 'Demo', 'case': 'Hosted Case'}]
        self.check()
        self.record['verification'][0]['kind'] = 'physical'
        with self.assertRaises(ValueError):
            self.check()

    def test_justified_gap_and_exemptions(self):
        self.record['verification'] = [{'kind': 'physical', 'test': 'none',
                                        'reason': 'Boot / Reject Bad Image is missing.'}]
        self.check()
        for disposition in ('not_applicable', 'deviation'):
            self.record['disposition'] = disposition
            self.record['rationale'] = 'The selected product omits this mechanism.'
            if disposition == 'deviation':
                self.record['decision'] = 'B019, owner 2026-12-05'
            self.check()

    def test_missing_flowdown_fields(self):
        for field in ('parents', 'disposition'):
            with self.subTest(field=field):
                value = self.record.pop(field)
                with self.assertRaises(ValueError):
                    self.check()
                self.record[field] = value

    def test_invalid_parent(self):
        for parents in ([], [{'document': 'RFC 9019'}],
                        [{'document': ' ', 'section': '4'}],
                        [{'document': 'RFC 9019', 'section': '4', 'extra': True}]):
            with self.subTest(parents=parents):
                self.record['parents'] = parents
                with self.assertRaises(ValueError):
                    self.check()

    def test_unjustified_exemptions(self):
        for disposition in ('deviation', 'not_applicable'):
            self.record['disposition'] = disposition
            with self.assertRaises(ValueError):
                self.check()
        self.record['rationale'] = 'No guard.'
        self.record['disposition'] = 'deviation'
        with self.assertRaises(ValueError):
            self.check()

    def test_invalid_gap(self):
        for reason in (None, '', ' '):
            self.record['verification'] = [{'kind': 'software', 'test': 'none'}]
            if reason is not None:
                self.record['verification'][0]['reason'] = reason
            with self.assertRaises(ValueError):
                self.check()

    def test_missing_or_mismatched_selector(self):
        original = copy.deepcopy(self.record['verification'][0])
        for change in ({'suite': 'other'}, {'case': 'missing'}, {'case': 'fake'},
                       {'case': 'string'}, {'case': 'commented'}, {'test': 'tests/hil/demo.robot',
                        'suite': 'Demo', 'case': 'Not A Case'}):
            with self.subTest(change=change):
                self.record['verification'][0] = original | change
                with self.assertRaises(ValueError):
                    self.check()
        for field in ('suite', 'case'):
            self.record['verification'][0] = dict(original)
            del self.record['verification'][0][field]
            with self.assertRaises(ValueError):
                self.check()

    def test_robot_suite_and_kind(self):
        for suite, kind in (('Other', 'physical'), ('Demo', 'software')):
            self.record['verification'] = [{'kind': kind, 'test': 'tests/hil/demo.robot',
                                            'suite': suite, 'case': 'Real Case'}]
            with self.assertRaises(ValueError):
                self.check()

    def test_selector_rejects_other_file_types(self):
        other = self.root / 'tests/fixture.txt'
        other.write_text('ZTEST(demo, good)')
        self.record['verification'][0]['test'] = 'tests/fixture.txt'
        with self.assertRaises(ValueError):
            self.check()

    def test_python_selector_requires_one_class_method_and_software_kind(self):
        other = self.root / 'tests/profile.py'
        other.write_text('import unittest\nclass GoldenProfile(unittest.TestCase):\n    def test_profile(self): pass\n')
        selector = {'kind': 'software', 'test': 'tests/profile.py',
                    'suite': 'GoldenProfile', 'case': 'test_profile'}
        self.record['verification'] = [selector]
        self.check()
        for change in ({'suite': 'Missing'}, {'case': 'test_missing'},
                       {'kind': 'physical'}):
            with self.subTest(change=change):
                self.record['verification'] = [selector | change]
                with self.assertRaises(ValueError):
                    self.check()
        self.record['verification'] = [selector]
        other.write_text('import unittest\nclass GoldenProfile(unittest.TestCase):\n    def test_profile(self): pass\n'
                         '    def test_profile(self): pass\n')
        with self.assertRaises(ValueError):
            self.check()

    def test_python_selector_rejects_non_testcase_and_invalid_syntax(self):
        other = self.root / 'tests/profile.py'
        self.record['verification'] = [{'kind': 'software', 'test': 'tests/profile.py',
                                        'suite': 'GoldenProfile', 'case': 'test_profile'}]
        for source in ('class GoldenProfile:\n    def test_profile(self): pass\n',
                       'class GoldenProfile(:\n'):
            with self.subTest(source=source):
                other.write_text(source)
                with self.assertRaises(ValueError):
                    self.check()
        self.path.write_text(json.dumps({'version': 1, 'requirements': [self.record]}))
        load = TRACE.load_requirements
        with patch.object(TRACE, 'load_requirements',
                          side_effect=lambda path: load(path, root=self.root)), \
                patch.object(sys, 'argv', [str(TOOL), str(self.path)]), \
                patch('sys.stderr') as stderr:
            self.assertEqual(TRACE.main(), 1)
            message = stderr.write.call_args_list[0].args[0]
            self.assertIn('REQUIREMENTS: FAIL', message)
            self.assertIn('invalid Python selector source', message)

    def test_duplicate_declaration_is_ambiguous(self):
        self.unit.write_text('ZTEST(demo, good) {}\nZTEST(demo, good) {}\n')
        with self.assertRaises(ValueError):
            self.check()

    def test_duplicate_robot_case_is_ambiguous(self):
        (self.root / 'tests/hil/demo.robot').write_text(
            '*** Test Cases ***\nReal Case\n    [Tags]    physical\n'
            'Real Case\n    [Tags]    physical\n')
        self.record['verification'] = [{'kind': 'physical', 'test': 'tests/hil/demo.robot',
                                        'suite': 'Demo', 'case': 'Real Case'}]
        with self.assertRaises(ValueError):
            self.check()

    def test_conflicting_robot_evidence_tags(self):
        (self.root / 'tests/hil/demo.robot').write_text(
            '*** Test Cases ***\nReal Case\n    [Tags]    physical    software\n')
        self.record['verification'] = [{'kind': 'physical', 'test': 'tests/hil/demo.robot',
                                        'suite': 'Demo', 'case': 'Real Case'}]
        with self.assertRaises(ValueError):
            self.check()

    def test_unknown_verification_field_and_incomplete_selector(self):
        original = copy.deepcopy(self.record['verification'][0])
        for change in ({'extra': True}, {'reason': 'This is not a gap.'},
                       {'kind': 'physical'}):
            self.record['verification'][0] = original | change
            with self.assertRaises(ValueError):
                self.check()
        self.record['verification'] = [{'kind': 'software', 'test': 'none',
                                        'reason': 'Missing test.', 'suite': 'demo', 'case': 'good'}]
        with self.assertRaises(ValueError):
            self.check()

    def test_symlink_cannot_escape_tests(self):
        external = self.root / 'external.c'
        external.write_text('ZTEST(demo, good) {}')
        self.unit.unlink()
        self.unit.symlink_to(external)
        with self.assertRaises(ValueError):
            self.check()


class PublicRequirements(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-public-requirements-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.path = self.root / 'requirements.json'
        self.unit = self.root / 'tests/unit/demo/src/main.c'
        self.unit.parent.mkdir(parents=True)
        self.unit.write_text('ZTEST(demo, good) {}\n')
        (self.root / 'tests/hil').mkdir()
        self.record = {'id': 'BOOT-010', 'description': 'A public obligation.',
                       'status': 'derived', 'verification': [{
                           'kind': 'software', 'test': 'tests/unit/demo/src/main.c',
                           'scenario': 'kfsw.demo', 'suite': 'demo', 'case': 'good'}]}
        self.scenarios = self.unit.parent.parent / 'testcase.yaml'
        self.scenarios.write_text('tests:\n  kfsw.demo:\n    tags: [unit]\n')

    def check(self):
        self.path.write_text(json.dumps({'version': 1, 'requirements': [self.record]}))
        return TRACE.load_requirements(self.path, root=self.root)

    def test_all_r1_families_and_legacy_records(self):
        for identifier in ('BOOT-010', 'RECOV-010', 'WDG-010', 'HEALTH-020', 'FILE-010',
                           'KFSW-RELEASE-004'):
            with self.subTest(identifier=identifier):
                self.record['id'] = identifier
                self.check()

    def test_r1_status_and_structured_scenario_are_required(self):
        self.check()
        del self.record['status']
        with self.assertRaises(ValueError):
            self.check()
        self.record['status'] = 'confirmed'
        with self.assertRaises(ValueError):
            self.check()
        self.record['status'] = 'derived'
        verification = self.record['verification'][0]
        del verification['scenario']
        verification['configuration'] = 'kfsw.demo, native 64-bit'
        with self.assertRaisesRegex(ValueError, 'scenario'):
            self.check()

    def test_wrong_removed_or_external_scenario_is_rejected(self):
        self.record['verification'][0]['scenario'] = 'kfsw.other'
        with self.assertRaisesRegex(ValueError, 'scenario'):
            self.check()
        self.record['verification'][0]['scenario'] = 'kfsw.demo'
        self.scenarios.unlink()
        with self.assertRaises(ValueError):
            self.check()
        external = self.root / 'external.yaml'
        external.write_text('tests:\n  kfsw.demo: {}\n')
        self.scenarios.symlink_to(external)
        with self.assertRaises(ValueError):
            self.check()

    def test_malformed_and_duplicate_scenarios_are_rejected(self):
        for source in ('tests: null\n', 'tests: [kfsw.demo]\n',
                       'tests:\n  kfsw.demo: null\n',
                       'tests:\n  kfsw.demo: {}\n  kfsw.demo: {}\n',
                       'tests: [\n'):
            with self.subTest(source=source):
                self.scenarios.write_text(source)
                with self.assertRaises((ValueError, TRACE.yaml.YAMLError)):
                    self.check()

    def test_robot_inherited_tags_and_default_overrides(self):
        robot = self.root / 'tests/hil/demo.robot'
        robot.write_text('*** Settings ***\nTest Tags    software\n'
                         'Default Tags    physical\n*** Test Cases ***\n'
                         'Hosted Case\n    [Tags]    storage\n    No Operation\n')
        self.record['verification'] = [{'kind': 'software', 'test': 'tests/hil/demo.robot',
                                        'suite': 'Demo', 'case': 'Hosted Case'}]
        self.check()
        robot.write_text(robot.read_text().replace('    [Tags]    storage\n', ''))
        with self.assertRaises(ValueError):
            self.check()

    def test_scenario_rejects_non_c_and_gap(self):
        for verification in (
            {'kind': 'software', 'test': 'none', 'reason': 'Missing', 'scenario': 'kfsw.demo'},
            {'kind': 'software', 'test': 'tests/hil/demo.robot', 'suite': 'Demo',
             'case': 'Hosted Case', 'scenario': 'kfsw.demo'},
        ):
            self.record['verification'] = [verification]
            with self.assertRaises(ValueError):
                self.check()

    def test_complete_check_and_generation(self):
        folder = self.root / 'tests/requirements/demo'
        folder.mkdir(parents=True)
        self.path = folder / 'requirements.json'
        self.check()
        page = self.root / 'docs/requirements/index.md'
        command = [sys.executable, str(TOOL), '--root', str(self.root)]
        def run(mode):
            return subprocess.run(command + [mode], capture_output=True, text=True, check=False)
        self.assertEqual(run('--check').returncode, 1)
        self.assertFalse(page.exists())
        result = run('--write')
        self.assertEqual(result.returncode, 0, result.stderr)
        original = page.read_bytes()
        self.assertEqual(run('--check').returncode, 0)
        self.assertEqual(page.read_bytes(), original)
        self.assertEqual(run('--write').returncode, 0)
        self.assertEqual(page.read_bytes(), original)
        page.write_text(page.read_text() + 'Manual edit\n')
        edited = page.read_bytes()
        self.assertEqual(run('--check').returncode, 1)
        self.assertEqual(page.read_bytes(), edited)
        self.assertEqual(run('--write').returncode, 0)
        self.unit.write_text('ZTEST(demo, renamed) {}\n')
        result = run('--check')
        self.assertEqual(result.returncode, 1)
        self.assertIn('selector', result.stderr)
        self.unit.write_text('ZTEST(demo, good) {}\n')
        other = folder.parent / 'other'
        other.mkdir()
        (other / 'requirements.json').write_bytes(self.path.read_bytes())
        result = run('--check')
        self.assertEqual(result.returncode, 1)
        self.assertIn('duplicate requirement', result.stderr)

    def test_metadata_rendering_and_malformed_fields(self):
        records = self.check()
        records.update(component='demo', title='Demo', summary='Summary.',
                       behaviour=['It runs.'], acceptance=['Observe a run.'],
                       failure_modes=[{'mode': 'Stops', 'detection': 'Timeout', 'recovery': 'Reboot'}])
        records['requirements'][0]['verification'].append({
            'kind': 'physical', 'test': 'none', 'reason': 'Observe hardware | reset.\nKeep evidence.'})
        self.path.write_text(json.dumps(records))
        TRACE.load_requirements(self.path, root=self.root)
        page = TRACE.render([(Path('tests/requirements/demo/requirements.json'), records)])
        self.assertIn('### Demo: behaviour', page)
        self.assertIn('| Stops | Timeout | Reboot |', page)
        self.assertIn('scenario `kfsw.demo`', page)
        self.assertIn('Missing physical verification: Observe hardware \\| reset.<br>Keep evidence.', page)
        for field, value in (('title', ' '), ('behaviour', []), ('failure_modes', [{}])):
            with self.subTest(field=field):
                malformed = dict(records, **{field: value})
                self.path.write_text(json.dumps(malformed))
                with self.assertRaises(ValueError):
                    TRACE.load_requirements(self.path, root=self.root)

    def test_r1_inventory_and_historical_gaps(self):
        missing = set()
        for component, count in (('bootloader', 14), ('watchdog', 13), ('filesystem', 11)):
            records = TRACE.load_requirements(REPO / f'tests/requirements/{component}/requirements.json')
            self.assertEqual(len(records['requirements']), count)
            for record in records['requirements']:
                self.assertEqual(record['status'], 'derived')
                self.assertNotEqual(record['id'], 'FILE-040')
                if any(v['test'] == 'none' for v in record['verification']):
                    missing.add(record['id'])
        self.assertTrue({'BOOT-090', 'RECOV-050', 'RECOV-060', 'FILE-080',
                         'WDG-090', 'WDG-100'} <= missing)
        self.assertFalse({'WDG-060', 'FILE-060'} & missing)


if __name__ == '__main__':
    unittest.main()
