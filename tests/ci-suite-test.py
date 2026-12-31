#!/usr/bin/env python3
"""Exercise CI selection and board accounting without hardware."""

import fcntl
import fnmatch
import hashlib
import json
import os
import re
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[1]
ROOT_SETUP = ('<kw name="Set Suite Metadata" owner="BuiltIn" type="SETUP">'
              '<status status="PASS"/></kw>')


class Suites(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='kfsw-ci-suite-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.repo = self.root / 'k-fsw'
        self.ci = self.repo / 'tools/ci'
        self.ci.mkdir(parents=True)
        self.env = {'LC_ALL': 'C'}
        self.env['TRACE'] = str(self.root / 'trace')
        self.env['HOME'] = str(self.root / 'home')
        Path(self.env['HOME']).mkdir()
        self.lock_file = self.root / 'fixture.lock'
        self.env['KFSW_HIL_LOCK_FILE'] = str(self.lock_file)
        self.binary = self.root / 'bin'
        self.binary.mkdir()
        for command in ('bash', 'env', 'python3', 'readlink', 'dirname', 'mktemp',
                        'rm', 'tr', 'cat', 'grep', 'sed', 'mkdir', 'date', 'find',
                        'flock', 'sleep', 'sort', 'stat'):
            (self.binary / command).symlink_to(shutil.which(command))
        self.env['PATH'] = str(self.binary)
        self.stub_paths = set()
        for command in ('west', 'openocd', 'ip', 'pyocd', 'STM32_Programmer_CLI',
                        'JLinkExe', 'candump', 'cansend', 'stty', 'picocom'):
            self.script(self.binary / command,
                        f'echo "FORBIDDEN {command} $*" >> "$TRACE"; exit 99')
        for name in ('all.sh', 'board.sh', 'unit.sh', 'unit-parts.py', 'asan.sh', 'ubsan.sh', 'robot-counts.py'):
            shutil.copy2(REPO / 'tools/ci' / name, self.ci / name)

    def script(self, path, body):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('#!/usr/bin/env bash\nset -eu\n' + body + '\n')
        path.chmod(0o755)

    def stub(self, relative, body=''):
        self.stub_paths.add(relative)
        path = self.repo / relative
        if path.suffix == '.py':
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('import os, sys\n'
                            'with open(os.environ["TRACE"], "a") as trace:\n'
                            f'    trace.write({relative!r} + " " + " ".join(sys.argv[1:]) + "\\n")\n')
        else:
            self.script(path, f'echo "{relative} $*" >> "$TRACE"\n' + body)

    def trace(self):
        path = Path(self.env['TRACE'])
        return path.read_text().splitlines() if path.exists() else []

    def run_script(self, name, *args):
        Path(self.env['TRACE']).unlink(missing_ok=True)
        result = subprocess.run([str(self.ci / name), *args], env=self.env,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if name == 'board.sh':
            for line in self.trace():
                self.assertIn(line.split()[0], self.stub_paths | {'lsusb'}, line)
        return result

    def test_unit_parts_add_up(self):
        tool = REPO / 'tools/ci/unit-parts.py'

        def run(*args):
            return subprocess.run([sys.executable, str(tool), *map(str, args)], text=True,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

        report = self.root / 'testplan.json'
        report.write_text(json.dumps({'testsuites': [
            {'name': 'a', 'platform': 'p', 'status': 'passed'},
            {'name': 'b', 'platform': 'p', 'status': 'None'},
            {'name': 'c', 'platform': 'p', 'status': 'filtered'}]}))
        plan = self.root / 'plan.txt'
        self.assertEqual(run('list', report, plan).returncode, 0)
        self.assertEqual(plan.read_text(), 'a p\nb p\n')
        parts = []
        for name, text in (('one', 'a p\n'), ('two', 'b p\n'), ('extra', 'd p\n'), ('none', '')):
            path = self.root / name
            path.write_text(text)
            parts.append(path)
        one, two, extra, none = parts
        self.assertEqual(run('check', plan, one, two).returncode, 0)
        for wrong, message in (((one,), 'never ran: b p'), ((one, two, two), 'ran 2 times: b p'),
                               ((one, two, extra), 'not in the plan: d p')):
            result = run('check', plan, *wrong)
            self.assertEqual(result.returncode, 1)
            self.assertIn(message, result.stdout)
        self.assertEqual(run('check', none, none).returncode, 1)
        plan.write_text('a p\na p\n')
        self.assertIn('duplicate in plan', run('check', plan, one).stdout)

    def test_split_results_require_executed_suites(self):
        tool = REPO / 'tools/ci/unit-parts.py'
        report = self.root / 'twister.json'
        part = self.root / 'part.txt'
        suite = dict(name='example', platform='native_sim/native')
        for status in ('None', 'failed', 'error', 'not run', 'blocked', None, 'passed'):
            report.write_text(json.dumps({'testsuites': [
                suite | {'status': status},
                dict(name='other', platform='another', status='filtered')]}))
            result = subprocess.run([sys.executable, tool, 'passed', report, part],
                                    text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            with self.subTest(status=status):
                if status == 'passed':
                    self.assertEqual(result.returncode, 0, result.stdout)
                    self.assertEqual(part.read_text(), 'example native_sim/native\n')
                else:
                    self.assertEqual(result.returncode, 1, result.stdout)
                    self.assertIn('example', result.stdout)
                    self.assertFalse(part.exists())

    def twister_success(self, directory):
        report = {"testsuites": [dict(name="example", platform="native", status="passed")]}
        # unit.sh tells two reports apart by inode and time, so let the clock move.
        return f"""mkdir -p "{directory}"
sleep 0.05
echo '{json.dumps(report)}' > "{directory}/twister.json"
"""

    def test_unit_requires_a_fresh_nonempty_report(self):
        self.script(self.repo / 'tools/_common.sh', 'KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"')
        out = self.root / 'build/twister'
        out.mkdir(parents=True)
        self.script(self.binary / 'west', 'exit 0')
        args = ('-s', 'example')
        for stale in (False, True):
            with self.subTest(stale=stale):
                if stale:
                    (out / 'twister.json').write_text(json.dumps({'testsuites': [
                        dict(name='example', platform='native', status='passed')]}))
                result = self.run_script('unit.sh', *args)
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertNotIn('RESULT: PASS', result.stdout)
        for entries in ([], [{'status': 'filtered'}], [{'status': 'skipped'}]):
            with self.subTest(entries=entries):
                content = json.dumps(dict(testsuites=entries))
                self.script(self.binary / 'west', f"""echo '{content}' > "{out}/twister.json" """)
                result = self.run_script('unit.sh', *args)
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn('no suites', result.stdout)
        custom = self.root / 'custom output'
        self.script(self.binary / 'west', self.twister_success(custom).replace(
            '/twister.json', '/custom_run.json'))
        result = self.run_script('unit.sh', '-vo', str(custom), '--report-name=custom',
                                 '--report-suffix', 'run', *args)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('RESULT: PASS', result.stdout)
        for flag in ('-vu', '--no-update'):
            result = self.run_script('unit.sh', flag, *args)
            self.assertNotIn('RESULT: PASS', result.stdout)

    def test_twister_selection_and_limits(self):
        self.script(self.repo / 'tools/_common.sh', 'KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"')
        self.script(self.binary / 'west', """
echo "$CMAKE_BUILD_PARALLEL_LEVEL" >> "$TRACE"
printf '%s\\n' "$@" >> "$TRACE"
while [[ "$1" != --outdir ]]; do shift; done
""" + self.twister_success('$2') + """
exit "${WEST_STATUS:-0}"
""")
        self.env.update(KFSW_JOBS='3', KFSW_OUTPUT_ROOT=str(self.root / 'out one'))
        for script, mode in [('unit', 'twister'), ('asan', 'asan'), ('ubsan', 'ubsan')]:
            result = self.run_script(script + '.sh', '--dry-run')
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertNotIn('RESULT: PASS', result.stdout)
            args = self.trace()
            self.assertEqual(args[0], '1')
            self.assertEqual(args[args.index('--jobs') + 1], '3')
            self.assertEqual(args[args.index('--outdir') + 1], self.env['KFSW_OUTPUT_ROOT'] + '/' + mode)
            self.assertIn('native_sim/native/64', args)
            self.assertEqual('native_sim/native' in args, script != 'asan')
            if script != 'unit':
                self.assertIn('--enable-' + script, args)
        result = self.run_script('unit.sh', '-p', 'native_sim/native', '--build-only')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertNotIn('native_sim/native/64', self.trace())
        self.assertNotIn('RESULT: PASS', result.stdout)
        result = self.run_script('unit.sh', '-vvpnative_sim/native', '-y')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertNotIn('native_sim/native/64', self.trace())
        result = self.run_script('unit.sh', '-vspyO', '-p', 'native_sim/native')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('RESULT: PASS', result.stdout)
        for mode, error in [('asan', 'ERROR: AddressSanitizer: bad write'),
                            ('ubsan', 'runtime error: overflow')]:
            log = Path(self.env['KFSW_OUTPUT_ROOT']) / mode / 'handler.log'
            log.write_text(error)
            result = self.run_script(mode + '.sh', '-s', 'a')
            self.assertEqual(result.returncode, 1, result.stdout)
            self.assertIn(error, result.stdout)
            log.unlink()
        self.env['WEST_STATUS'] = '7'
        for script in ('asan.sh', 'ubsan.sh', 'unit.sh'):
            result = self.run_script(script, '-s', 'a')
            self.assertNotEqual(result.returncode, 0)
            self.assertNotIn('RESULT: PASS', result.stdout)

    def test_sanitizer_scans_logs_only(self):
        self.script(self.repo / 'tools/_common.sh', 'KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"')
        out = self.root / 'build/asan'
        self.script(self.binary / 'west', self.twister_success(out))
        suite = out / 'native sim/host_gnu/example'
        (suite / 'CMakeFiles').mkdir(parents=True)
        error = 'ERROR: LeakSanitizer: detected memory leaks'
        (suite / 'build.ninja').write_text(error)
        (suite / 'CMakeFiles/CMakeOutput.log').write_text(error)
        result = self.run_script('asan.sh', '-s', 'example')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('ASAN RESULT: PASS', result.stdout)

        for log in (suite / 'handler_stderr.log', suite / 'simulator.log', out / 'twister.log'):
            with self.subTest(log=log):
                log.write_text(error)
                result = self.run_script('asan.sh', '-s', 'example')
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn('ASAN RESULT: FAIL', result.stdout)
                self.assertIn(error, result.stdout)
                log.unlink()
        (suite / 'handler.log').write_text(error)
        (suite / 'handler_stderr.log').write_text(error)
        result = self.run_script('asan.sh', '-s', 'example')
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertEqual(result.stdout.count(error), 1, result.stdout)

    def test_sanitizer_scan_error_fails_run(self):
        self.script(self.repo / 'tools/_common.sh', 'KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"')
        self.script(self.binary / 'west', self.twister_success(self.root / 'build/ubsan'))
        (self.binary / 'grep').unlink()
        self.script(self.binary / 'grep', 'echo "cannot read logs" >&2; exit 2')
        result = self.run_script('ubsan.sh', '-s', 'example')
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('cannot read logs', result.stdout)
        self.assertNotIn('RESULT: PASS', result.stdout)

    def test_twister_inspection_ignores_stale_results(self):
        self.script(self.repo / 'tools/_common.sh', 'KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"')
        self.stub('tests/unit/services_fwu/check_recovery.py')
        self.script(self.binary / 'west', 'exit 0')
        out = self.root / 'build/asan'
        stale = out / 'native/kfsw.services.fwu.recovery/zephyr'
        stale.mkdir(parents=True)
        (stale / '.config').touch()
        (stale / 'handler.log').write_text('ERROR: AddressSanitizer: old run')
        for flags in [('-vy',), ('-vvb',), ('-iyv',), ('-vEout.json',), ('-czimage.elf',),
                      ('--list-tests',), ('--list-tags',), ('--test-tree',), ('--cmake-only',),
                      ('--report-summary', '3'), ('-E', 'out.json'), ('--save-tests=out.json',),
                      ('-z', 'image.elf'), ('-zimage.elf',), ('--size', 'image.elf'),
                      ('--size=image.elf',), ('--generate-hardware-map', 'map.yml'),
                      ('--generate-hardware-map=map.yml',)]:
            result = self.run_script('asan.sh', *flags)
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertEqual(self.trace(), [])
            self.assertNotIn('RESULT: PASS', result.stdout)
        for flags in [('-O', 'other'), ('-vOother',), ('-ybO', 'other'), ('--outdir=other',)]:
            result = self.run_script('unit.sh', *flags)
            self.assertEqual(result.returncode, 2)
            self.assertIn('KFSW_TWISTER_OUT_DIR', result.stdout)

    def test_recovery_check_runs_only_where_its_build_is(self):
        self.script(self.repo / 'tools/_common.sh', 'KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"')
        self.stub('tests/unit/services_fwu/check_recovery.py')
        suite = self.root / 'build/twister/native/kfsw.services.fwu.recovery'
        west = self.twister_success(self.root / 'build/twister')
        self.script(self.binary / 'west', west + f'mkdir -p {suite}')
        result = self.run_script('unit.sh', '--subset', '1/4')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('NOT RUN', result.stdout)
        self.assertEqual(self.trace(), [])
        self.assertEqual(self.run_script('unit.sh').returncode, 1)

        self.script(self.binary / 'west', west + f'mkdir -p {suite}/zephyr; echo > {suite}/zephyr/.config')
        for args in ((), ('--subset', '2/4')):
            result = self.run_script('unit.sh', *args)
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertEqual(self.trace(),
                             [f'tests/unit/services_fwu/check_recovery.py {suite}'])

    def common_fixture(self):
        for name in ('tools/_common.sh', 'config/targets/linux.env'):
            (self.repo / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(REPO / name, self.repo / name)

    def test_build_job_defaults_and_overrides(self):
        self.common_fixture()
        self.script(self.binary / 'nproc', 'echo "$CPUS"')
        self.script(self.ci / 'jobs.sh', """
source "$(dirname "$0")/../_common.sh" linux
echo "$KFSW_JOBS ${CMAKE_BUILD_PARALLEL_LEVEL:-unset}"
""")
        for cpus, ci, jobs, expected in (
                ('1', '', '', '1 1'), ('3', '', '', '1 1'), ('16', '', '', '2 2'),
                ('16', 'false', '', '2 2'), ('16', 'true', '', '8 8'), ('16', '1', '', '8 8'),
                ('16', '', '5', '5 5'), ('16', 'true', '3', '3 3'), ('16', '', '0', '0 unset')):
            with self.subTest(cpus=cpus, ci=ci, jobs=jobs):
                self.env.update(CPUS=cpus, CI=ci, KFSW_JOBS=jobs)
                result = self.run_script('jobs.sh')
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertEqual(result.stdout.strip(), expected)
        self.env['KFSW_JOBS'] = '-1'
        self.assertEqual(self.run_script('jobs.sh').returncode, 2)

    def compact_fixture(self):
        self.common_fixture()
        for name in ('tools/ci/compact.sh', 'tools/ci/unit-cases.py'):
            shutil.copy2(REPO / name, self.repo / name)
        self.env.update(KFSW_JOBS='2', KFSW_TWISTER_OUT_DIR=str(self.root / 'old'),
                        KFSW_RESTART_RECEIPT=str(self.root / 'old.rev'))
        self.script(self.binary / 'git', 'echo fake-head')
        self.stub('tests/unit/services_fwu/check_recovery.py')
        self.stub('tests/boot-budget-smoke.sh', 'echo "${BOOT_HEAD:-fake-head}" > "$KFSW_BOOT_BUDGET_RECEIPT"')

        def suite(name, source, skip):
            return dict(name=name, path='k-fsw/tests/unit/' + source, platform='native_sim/native/64',
                        status='passed', testcases=[dict(identifier=name + '.ok', status='passed'),
                                                   dict(identifier=name + '.' + skip, status='skipped')])

        recovery = suite('kfsw.services.fwu.recovery', 'services_fwu',
                         'services_fwu_restart.restart_is_idle_with_partial_image')
        boot = suite('kfsw.services.boot_budget', 'services_boot_budget', 'boot_budget.hosted_prepare')
        plan = [dict(entry, status='None') for entry in (recovery, boot)]
        for name, entries in [('plan', plan), ('recovery', [recovery]), ('bulk', [boot])]:
            entries += [dict(status='filtered'), dict(status='skipped')]
            (self.root / 'home' / name).write_text(json.dumps(dict(testsuites=entries)))
        self.script(self.binary / 'west', """
echo "$*" >> "$TRACE"
while [[ "$1" != --outdir ]]; do shift; done
out="$2"
mkdir -p "$out"
case "$out" in
    */plan)
        if [[ -z "${NO_PLAN:-}" ]]; then cat "$HOME/plan" > "$out/testplan.json"; fi ;;
    */recovery)
        cat "$HOME/recovery" > "$out/twister.json"
        if [[ -z "${NO_RESTART:-}" ]]; then
            dir="$out/native/kfsw.services.fwu.recovery/zephyr"
            mkdir -p "$dir"
            echo > "$dir/.config"
            echo > "$dir/recovery.obj"
        fi ;;
    */bulk)
        cat "$HOME/bulk" > "$out/twister.json"
        echo "${SANITIZER_ERROR:-}" > "$out/handler_stderr.log" ;;
    *) exit 99 ;;
esac
""")

    def test_compact_runs_each_part_once(self):
        self.compact_fixture()
        self.assertFalse((self.root / 'build').exists())
        for args in ((), ('unit',), ('ubsan',), ('asan',)):
            mode = args[0] if args else 'unit'
            result = self.run_script('compact.sh', *args)
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertIn('UNIT CASES: 2 configurations', result.stdout)
            self.assertIn('COMPACT RESULT: PASS', result.stdout)
            plan, recovery, check, bulk, boot = self.trace()
            self.assertIn('--dry-run', plan)
            self.assertIn('-s kfsw.services.fwu.recovery', recovery)
            self.assertIn('check_recovery.py', check)
            self.assertIn('boot-budget-smoke.sh', boot)
            for command in (plan, recovery, bulk):
                self.assertNotIn('--clobber-output', command)
                self.assertEqual('--runtime-artifact-cleanup=pass' in command, command == bulk)
                if mode != 'unit':
                    self.assertIn('--enable-' + mode, command)
            pattern = bulk.split('--test-pattern ')[1].split()[0]
            self.assertIsNone(re.search(pattern, 'kfsw.services.fwu.recovery'))
            self.assertIsNotNone(re.search(pattern, 'kfsw.services.fwu.recovery.other'))
        self.assertEqual(len(list((self.root / 'build').glob('compact-unit.*'))), 2)
        self.assertFalse((self.root / 'old.rev').exists())

    def test_compact_prunes_private_objects_only_after_verification(self):
        self.compact_fixture()
        root = self.root / 'out one'
        previous = root / 'compact-unit.abcdef/recovery'
        previous.mkdir(parents=True)
        (previous / 'old.o').write_text('keep')
        self.env.update(KFSW_OUTPUT_ROOT=str(root), KFSW_BUILD_DIR=str(previous))
        (self.binary / 'ln').symlink_to(shutil.which('ln'))
        self.stub('tests/boot-budget-smoke.sh', """
[[ "$KFSW_BUILD_DIR" == "$KFSW_OUTPUT_ROOT/linux" ]]
dir="$KFSW_OUTPUT_ROOT/tests/boot-budget"
mkdir -p "$dir"
ln -s "$KFSW_OUTPUT_ROOT/../compact-unit.abcdef/recovery" "$dir/previous"
echo > "$KFSW_OUTPUT_ROOT/bulk/keep.o"
mkdir -p "$KFSW_OUTPUT_ROOT/bulk/native/suite/CMakeFiles"
echo > "$KFSW_OUTPUT_ROOT/bulk/native/suite/build.ninja"
echo > "$KFSW_OUTPUT_ROOT/bulk/native/suite/CMakeFiles/rules.ninja"
echo > "$KFSW_OUTPUT_ROOT/bulk/native/suite/CMakeFiles/keep.ninja"
echo > "$dir/build.ninja"
echo > "$dir/boot.o"
echo > "$dir/libboot.a"
echo > "$dir/zephyr.exe"
echo > "$dir/build.log"
echo "${BOOT_HEAD:-fake-head}" > "$KFSW_BOOT_BUDGET_RECEIPT"
""")
        for passed in (False, True):
            self.env['BOOT_HEAD'] = 'fake-head' if passed else 'stale'
            result = self.run_script('compact.sh')
            self.assertEqual(result.returncode, 0 if passed else 1, result.stdout)
            out = Path(result.stdout.splitlines()[0].removeprefix('COMPACT: '))
            self.assertEqual(out.parent, root)
            for name in ('recovery/native/kfsw.services.fwu.recovery/zephyr/recovery.obj',
                         'tests/boot-budget/boot.o', 'tests/boot-budget/libboot.a',
                         'bulk/native/suite/build.ninja', 'bulk/native/suite/CMakeFiles/rules.ninja'):
                self.assertEqual((out / name).exists(), not passed, name)
            for name in ('plan/testplan.json', 'recovery/twister.json', 'bulk/twister.json',
                         'restart.rev', 'boot-budget.rev', 'bulk/handler_stderr.log', 'bulk/keep.o',
                         'tests/boot-budget/zephyr.exe', 'tests/boot-budget/build.log',
                         'tests/boot-budget/build.ninja', 'bulk/native/suite/CMakeFiles/keep.ninja'):
                self.assertTrue((out / name).is_file(), name)
            self.assertEqual((previous / 'old.o').read_text(), 'keep')

    def test_compact_rejects_bad_options_and_missing_evidence(self):
        self.compact_fixture()
        for args in (('',), ('../board',), ('unit', '--clobber-output')):
            self.assertEqual(self.run_script('compact.sh', *args).returncode, 2)
            self.assertEqual(self.trace(), [])
        root = self.root / 'out one'
        self.assertFalse(root.exists())
        self.env['KFSW_OUTPUT_ROOT'] = str(root)
        for key, value, error in [('NO_PLAN', '1', 'missing Twister plan'),
                                  ('NO_RESTART', '1', 'missing FWU restart receipt'),
                                  ('BOOT_HEAD', 'stale', 'stale boot budget receipt'),
                                  ('SANITIZER_ERROR', 'runtime error: bad shift', 'bad shift')]:
            self.env[key] = value
            result = self.run_script('compact.sh', 'ubsan')
            del self.env[key]
            self.assertEqual(result.returncode, 1, result.stdout)
            self.assertIn(error, result.stdout)
            self.assertNotIn('COMPACT RESULT: PASS', result.stdout)
        self.assertTrue(any('bad shift' in p.read_text() for p in root.glob('*/bulk/handler_stderr.log')))
        plan = self.root / 'home/plan'
        report = json.loads(plan.read_text())
        report['testsuites'][1]['testcases'].append(dict(identifier='kfsw.services.boot_budget.missing'))
        plan.write_text(json.dumps(report))
        result = self.run_script('compact.sh')
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn('missing pass:', result.stdout)
        shutil.copy2(self.root / 'home/recovery', self.root / 'home/bulk')
        result = self.run_script('compact.sh')
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn('duplicate suite', result.stdout)

    def test_optimized_python_cannot_issue_a_false_boot_receipt(self):
        wrapper = self.repo / 'tests/boot-budget-smoke.sh'
        wrapper.parent.mkdir()
        shutil.copy2(REPO / 'tests/boot-budget-smoke.sh', wrapper)
        self.script(self.repo / 'tools/_common.sh', f'KFSW_REPO_DIR="{self.repo}"')
        self.script(self.binary / 'west', 'exit 0')
        self.script(self.binary / 'git', 'echo fake-head')
        receipt = self.root / 'boot.rev'
        self.env.update(KFSW_OUTPUT_ROOT=str(self.root), PYTHONOPTIMIZE='1',
                        KFSW_BOOT_BUDGET_RECEIPT=str(receipt))
        for marker, code, error in [('MODEL: prepared', 5, 'exit 5'),
                                    ('MODEL: prepared_extra', 0, 'expected'),
                                    ('MODEL: prepared', 0, '2 MiB native flash')]:
            with self.subTest(marker=marker, code=code):
                self.script(self.root / 'tests/boot-budget/zephyr/zephyr.exe',
                            f': > "${{2#-flash=}}"; echo "{marker}"; exit {code}')
                result = self.run_script(wrapper)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertNotIn('RESULT: PASS', result.stdout)
                self.assertIn(error, result.stdout)
                self.assertFalse(receipt.exists())

    def test_recovery_reports_cleaned_build_before_invoking_compiler(self):
        build = self.root / 'recovery'
        zephyr = build / 'zephyr'
        zephyr.mkdir(parents=True)
        (zephyr / '.config').write_text('CONFIG_KFSW_FWU_RECOVERY=y\n')
        check = REPO / 'tests/unit/services_fwu/check_recovery.py'
        for available in (zephyr / 'zephyr.exe', build / 'compile_commands.json'):
            with self.subTest(available=available.name):
                available.touch()
                result = self.run_script(Path(sys.executable), check, build)
                available.unlink()
                self.assertEqual(result.returncode, 2, result.stdout)
                self.assertIn('without --runtime-artifact-cleanup', result.stdout)
                self.assertNotIn('Traceback', result.stdout)

    def test_recovery_rejects_bad_flash_and_sanitizer_output_under_optimization(self):
        build = self.root / 'recovery'
        zephyr = build / 'zephyr'
        zephyr.mkdir(parents=True)
        (zephyr / '.config').write_text('CONFIG_KFSW_FWU_RECOVERY=y\n')
        self.script(self.binary / 'cc', 'echo "swap offset updater mode secondary-slot services '
                    'target primary A execute from permanent Golden must not overlap '
                    'requires MCUboot outside native tests" >&2; exit 1')
        (build / 'compile_commands.json').write_text(json.dumps([
            dict(file='/src/fwu/fwu.c', directory=str(build), command='cc -o fwu.o')]))
        self.env['PYTHONOPTIMIZE'] = '1'
        for data, error in [('0', ''), ('(i * 31 + 7) & 255', 'runtime error: overflow')]:
            with self.subTest(error=error):
                self.script(zephyr / 'zephyr.exe', f"""
python3 -c 'import sys; open(sys.argv[1], "wb").write(bytes(0xc000) + bytes({data} for i in range(4096)))' "${{1#-flash=}}"
echo " PASS - ${{2##*::}} in 0.000 seconds"
echo "PROJECT EXECUTION SUCCESSFUL"
echo "{error}" >&2
""")
                result = self.run_script(Path(sys.executable), REPO / 'tests/unit/services_fwu/check_recovery.py', build)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn(error or 'partial image', result.stdout)

    def test_selection(self):
        stages = ('build', 'metrics', 'quality', 'unit', 'coverage', 'integration', 'csp-v1',
                  'valgrind', 'robot', 'docs', 'board')
        for stage in stages:
            self.script(self.ci / f'{stage}.sh', f'echo {stage} >> "$TRACE"')
        self.script(self.ci / 'golden.py', 'exit 0')
        (self.ci / 'golden.py').write_text('pass\n')
        for name in ('tools/zephyr-patch.sh', 'tests/zephyr-patch.sh', 'tools/docs/icd-source.py'):
            self.script(self.repo / name, 'exit 0')
        binary = self.root / 'bin'
        self.script(binary / 'west', 'exit 0')
        for args in (('--suite', 'unknown'), ('--suite',), ('extra',),
                     ('--suite', 'board', 'extra')):
            result = self.run_script('all.sh', *args)
            self.assertEqual(result.returncode, 2, result.stdout)
            self.assertFalse(Path(self.env['TRACE']).exists())
        for args, expected in (((), stages[:-1]), (('--suite', 'software'), stages[:-1]),
                               (('--suite', 'board'), stages)):
            result = self.run_script('all.sh', *args)
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertEqual(Path(self.env['TRACE']).read_text().splitlines(), list(expected))
            Path(self.env['TRACE']).unlink()

    def test_stages_ignore_inherited_profile_directory(self):
        self.env.update(KFSW_BUILD_DIR=str(self.root / 'saved profile'),
                        KFSW_OUTPUT_ROOT=str(self.root / 'ci outputs'))
        check = '[[ -z "${KFSW_BUILD_DIR:-}" && "$KFSW_OUTPUT_ROOT" == */"ci outputs" ]]'
        self.stub('tools/ci/quality.sh', check)
        self.stub('tools/build.sh', check)
        shutil.copy2(REPO / 'tools/ci/build.sh', self.ci / 'build.sh')
        for script, args in [('all.sh', ('--stage', 'quality')), ('build.sh', ())]:
            with self.subTest(script=script):
                result = self.run_script(script, *args)
                self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(self.trace(), ['tools/build.sh linux', 'tools/build.sh nucleo_l496zg'])

    def test_standalone_stages_keep_linux_images_separate(self):
        output = self.root / 'ci outputs'
        self.env.update(KFSW_BUILD_DIR=str(self.root / 'saved profile'), KFSW_OUTPUT_ROOT=str(output))
        # Stop integration after its two builds, before the first ground test.
        self.script(self.binary / 'socat', 'exit 99')
        self.script(self.binary / 'python3-checks', 'exit 73')
        self.env['KFSW_PYTHON'] = str(self.binary / 'python3-checks')
        for path in ('tools/hil/test_descriptions.py', 'tests/hil-scenarios-test.py',
                     'tools/ci/robot-counts.py'):
            self.stub(path)
        self.env['KFSW_TEMPERATURE_IMAGE'] = '/stale/executable'
        self.stub('tests/hil/run.sh', """
if [[ "$1" != --dryrun ]]; then
    echo "temperature $KFSW_TEMPERATURE_IMAGE" >> "$TRACE"
fi""")
        for script in ('integration.sh', 'robot.sh', 'build.sh'):
            shutil.copy2(REPO / 'tools/ci' / script, self.ci)
        for script in ('build-linux-node2.sh', 'csp-version.sh'):
            shutil.copy2(REPO / 'tests' / script, self.repo / 'tests')
        self.script(self.repo / 'tools/build.sh', '''
[[ "$KFSW_PRISTINE" == always && "$1" == linux ]]
dir="${KFSW_BUILD_DIR:-$KFSW_OUTPUT_ROOT/$1}"
echo "image $dir|$KFSW_EXTRA_CONF_FILE|${KFSW_EXTRA_DTC_OVERLAY_FILE:-}" >> "$TRACE"''')
        config = self.repo / 'tests/config'
        images = [
            f'image {output}/linux|{config}/param-fixtures.conf;{config}/uart-link-test.conf;'
            f'{self.repo}/config/profiles/linux-temperature.conf|',
            f'image {output}/tests/linux-node2|{config}/linux-node2.conf;{config}/uart-link-test.conf|',
            f'image {output}/tests/linux-recovery|{config}/linux-rx-stall.conf|{config}/linux-watchdog.overlay',
        ]
        for script, status, expected in [('integration.sh', 73, images[:2]), ('robot.sh', 0, images)]:
            with self.subTest(script=script):
                result = self.run_script(script)
                self.assertEqual(result.returncode, status, result.stdout)
                trace = self.trace()
                self.assertEqual([line for line in trace if line.startswith('image ')], expected)
                if script == 'robot.sh':
                    self.assertIn(f'temperature {output}/linux/zephyr/zephyr.exe', trace)

    def test_preview_and_selected_stages(self):
        for args in [(), ('--suite', 'board')]:
            result = self.run_script('all.sh', '--plan', *args)
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertIn('quality', result.stdout)
            self.assertEqual('board' in result.stdout, bool(args))
            self.assertNotIn('RESULT: PASS', result.stdout)
            self.assertEqual(self.trace(), [])
        for stage in ('quality', 'docs', 'unit'):
            self.stub(f'tools/ci/{stage}.sh')
        for args in [('--stage',), ('--stage', 'board'), ('--stage', '../build'),
                     ('--stage', 'quality', '--stage', 'unknown'),
                     ('--stage', 'quality', '--suite', 'board'),
                     ('--suite', 'board', '--stage', 'quality'),
                     ('--suite', 'board', '--suite', 'software')]:
            result = self.run_script('all.sh', *args)
            self.assertEqual(result.returncode, 2, result.stdout)
            self.assertEqual(self.trace(), [])
        stages = ('--stage', 'docs', '--stage', 'quality', '--stage', 'docs')
        result = self.run_script('all.sh', *stages, '--plan')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(self.trace(), [])
        self.assertLess(result.stdout.index('quality'), result.stdout.index('docs'))
        self.assertNotIn('unit', result.stdout)
        result = self.run_script('all.sh', *stages)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(self.trace(), ['tools/ci/quality.sh ', 'tools/ci/docs.sh '])
        self.assertIn('2/2', result.stdout)
        self.stub('tools/ci/quality.sh', 'exit 9')
        result = self.run_script('all.sh', *stages)
        self.assertEqual(result.returncode, 9, result.stdout)
        self.assertEqual(self.trace(), ['tools/ci/quality.sh '])
        self.assertIn('quality', result.stdout)
        self.assertNotIn('RESULT: PASS', result.stdout)

    def board_fixture(self):
        self.script(self.repo / 'tools/_common.sh',
                    'KFSW_ROOT="$(dirname "$KFSW_REPO_DIR")"\nexport KFSW_BUILD_DIR=wrong-target')
        board = (self.ci / 'board.sh').read_text()
        paths = {'tests/hil/' + name for name in re.findall(r'\$hil/([\w./-]+)', board)}
        paths.update('tools/' + name for name in
                     re.findall(r'\$KFSW_REPO_DIR/tools/([\w./-]+\.sh)', board))
        paths.update('testbench/' + name for name in
                     re.findall(r'\$KFSW_REPO_DIR/testbench/([\w./-]+\.py)', board))
        self.assertTrue({'tests/hil/preflight.sh', 'tests/hil/run.sh',
                         'tests/hil/mcuboot/rollback.sh', 'tools/f746-proof.sh'} <= paths)
        for relative in paths - {'tools/_common.sh'}:
            self.stub(relative)
        shutil.copy2(REPO / 'tests/hil/shapes.sh', self.repo / 'tests/hil/shapes.sh')
        self.stub('tests/hil/preflight.sh', '''
case "${1:-}" in
  '') exit 0 ;;
  --export)
    echo KFSW_STLINK_SERIAL=selected
    echo KFSW_L496_STLINK=selected
    exit 0 ;;
  board) [[ "${ATTACHED:-0}" == 1 ]] && exit 0 ;;
  *) [[ "${ALL_ATTACHED:-0}" == 1 ]] && exit 0 ;;
esac
echo "needs absent $1 device" >&2
exit 1''')
        self.stub('tests/hil/run.sh', '''
[[ -z "${KFSW_BUILD_DIR:-}" ]]
source "$(dirname "$0")/shapes.sh"
kfsw_lock_fixture ROBOT
mkdir -p "$KFSW_ROBOT_OUT_DIR"
printf '<robot><suite name="Board">ROOT_SETUP<meta name="KFSW execution">executed</meta><test name="case"><status status="%s">fixture reason</status></test><test name="absent F746"><status status="SKIP">F746 not attached</status></test><status status="PASS"/></suite></robot>' "${ROBOT_STATUS:-PASS}" > "$KFSW_ROBOT_OUT_DIR/output.xml"
[[ "${ROBOT_STATUS:-PASS}" != FAIL ]]'''.replace('ROOT_SETUP', ROOT_SETUP))
        for name in ('watchdog/watchdog-reset.sh', 'health/health-reset.sh'):
            self.stub('tests/hil/' + name, 'echo "NOT RUN: fixture baseline unavailable"')
        binary = self.root / 'bin'
        self.script(binary / 'lsusb', 'echo "lsusb $*" >> "$TRACE"')
        self.script(binary / 'ip',
                    'echo "ip $*" >> "$TRACE"; echo "can state ERROR-ACTIVE"')
        self.stub_paths.add('ip')
        target = self.repo / 'config/targets/frdm_k64f.env'
        target.parent.mkdir(parents=True)
        target.write_text('KFSW_USB_FLASH_ID=0d28:0204\n')

    def test_absent_boards(self):
        self.board_fixture()
        result = self.run_script('board.sh')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('BOARD RESULT: NOT RUN', result.stdout)
        self.assertTrue(all(line.split()[0] in {'tests/hil/preflight.sh', 'lsusb'}
                            for line in self.trace()))
        self.assertNotIn('PASS', result.stdout)
        for name in ('board', 'board-uart', 'board-can', 'radio', 'watchdog', 'health',
                     'mcuboot', 'golden-auto', 'golden-hang-trial', 'golden-hang-confirmed',
                     'golden-corrupt', 'golden-recovery', 'limits-can', 'can-mesh',
                     'can-acceptance', 'radio-crypto', 'frdm-shell', 'f746-proof',
                     'pico-shell', 'button-acceptance'):
            self.assertIn(f'BOARD: {name} NOT RUN:', result.stdout)

    def test_busy_fixture_stops_before_preflight(self):
        self.board_fixture()
        with self.lock_file.open('a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = self.run_script('board.sh')
            self.assertEqual(result.returncode, 75, result.stdout)
            self.assertIn('BOARD: fixture busy', result.stdout)
            self.assertEqual(self.trace(), [])

        result = self.run_script('board.sh')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('BOARD RESULT: NOT RUN', result.stdout)
        self.assertTrue(self.trace())

    def test_relative_fixture_lock_stops_before_preflight(self):
        self.board_fixture()
        self.env['KFSW_HIL_LOCK_FILE'] = 'fixture.lock'
        result = subprocess.run([self.ci / 'board.sh'], cwd=self.root, env=self.env,
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('absolute fixture lock path', result.stderr)
        self.assertFalse(self.lock_file.exists())
        self.assertEqual(self.trace(), [])

    def test_board_cannot_delete_its_own_lock(self):
        self.board_fixture()
        output = self.root / 'build/robot/board'
        output.parent.mkdir(parents=True)
        output.symlink_to(self.root / 'reports', target_is_directory=True)
        lock = self.root / 'reports/board/fixture.lock'
        lock.parent.mkdir(parents=True)
        lock.write_text('keep\n')
        self.env.update(ATTACHED='1', KFSW_HIL_LOCK_FILE=str(lock))
        result = self.run_script('board.sh')
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn('outside the Robot output directory', result.stdout)
        self.assertEqual(self.trace(), [])
        self.assertEqual(lock.read_text(), 'keep\n')

    def test_robot_results(self):
        self.board_fixture()
        self.env['ATTACHED'] = '1'
        for status, code, verdict in (('PASS', 0, 'PASS'), ('SKIP', 0, 'NOT RUN'),
                                      ('FAIL', 1, 'FAIL')):
            self.env['ROBOT_STATUS'] = status
            result = self.run_script('board.sh')
            self.assertEqual(result.returncode, code, result.stdout)
            self.assertIn(f'BOARD RESULT: {verdict}', result.stdout)
            self.assertIn('BOARD: board-uart NOT RUN: needs absent board-uart device', result.stdout)
            self.assertIn('absent F746: F746 not attached', result.stdout)
            if status == 'SKIP':
                self.assertIn('case: fixture reason', result.stdout)
                self.assertNotIn('BOARD RESULT: PASS', result.stdout)

    def key_fixture(self):
        self.board_fixture()
        key = Path(self.env['HOME']) / '.config/kfsw/mcuboot-signing-key.pem'
        key.parent.mkdir(parents=True)
        key.write_text('fixture')
        self.env['ATTACHED'] = '1'

    def test_key_cases(self):
        self.key_fixture()
        self.env.update(KFSW_STLINK_SERIAL='other', KFSW_L496_STLINK='selected')
        self.stub('tests/hil/mcuboot/rollback.sh',
                  '[[ "$KFSW_HIL_SHAPE" == board && "$KFSW_STLINK_SERIAL" == selected ]]')
        self.env['ALL_ATTACHED'] = '1'
        baseline = self.root / 'baseline'
        self.script(baseline, 'exit 99')
        for name in ('KFSW_FWU_CAN_ACCEPTANCE_READY', 'KFSW_RADIO_CRYPTO_READY'):
            self.env[name] = '1'
        for name in ('KFSW_FWU_CAN_GROUND', 'KFSW_FWU_CAN_IMAGE', 'KFSW_FWU_CAN_FLASH',
                     'KFSW_RADIO_CRYPTO_GROUND', 'KFSW_RADIO_CRYPTO_KEY_FILE'):
            self.env[name] = str(baseline)
        self.env.update(KFSW_DEBUG_SERIAL='/absent/debug', KFSW_RADIO_SERIAL='/absent/radio',
                        KFSW_CAN_INTERFACE='absent-can')
        result = self.run_script('board.sh')
        self.assertEqual(result.returncode, 0, result.stdout)
        for name in ('tests/hil/mcuboot/rollback.sh', 'tools/f746-proof.sh',
                     'tests/hil/golden-recovery-smoke.sh', 'tests/hil/limits/released-over-can.sh',
                     'tests/hil/fwu/can-acceptance.py', 'testbench/radio-uhf/holybro/crypto-smoke.py'):
            self.assertTrue(any(line.startswith(name + ' ') for line in self.trace()))

    def test_missing_case_scripts(self):
        self.key_fixture()
        for name in ('tests/hil/mcuboot/rollback.sh', 'tools/f746-proof.sh'):
            (self.repo / name).unlink()
        result = self.run_script('board.sh')
        self.assertEqual(result.returncode, 0, result.stdout)
        for name in ('tests/hil/mcuboot/rollback.sh', 'tools/f746-proof.sh'):
            self.assertIn('missing ' + name, result.stdout)
        self.assertNotIn('exit 127', result.stdout)

    def test_missing_tool(self):
        self.key_fixture()
        (self.binary / 'openocd').unlink()
        result = self.run_script('board.sh')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('BOARD: mcuboot NOT RUN: openocd is not installed', result.stdout)
        self.assertFalse(any(line.startswith('tests/hil/mcuboot/rollback.sh ')
                             for line in self.trace()))
        self.env['ALL_ATTACHED'] = '1'
        (self.binary / 'ip').unlink()
        result = self.run_script('board.sh')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('BOARD: board-can NOT RUN: ip is not installed', result.stdout)

    def test_focused_unit_selection(self):
        self.board_fixture()
        output = self.root / 'twister'
        self.script(self.binary / 'west', self.twister_success(output))
        output.mkdir()
        self.env['KFSW_TWISTER_OUT_DIR'] = str(output)
        result = self.run_script('unit.sh', '-s', 'kfsw.services.fwu')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('NOT RUN: selection has no recovery build', result.stdout)
        result = self.run_script('unit.sh')
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn('did not produce the FWU recovery build', result.stdout)

    def test_robot_acceptance_requires_named_evidence_and_unfiltered_runs(self):
        shutil.copy2(REPO / 'tools/ci/robot.sh', self.ci)
        for path in ('tools/hil/test_descriptions.py', 'tests/hil/software-preflight.py',
                     'tests/hil-scenarios-test.py', 'tools/ci/build.sh', 'tests/build-linux-node2.sh',
                     'tools/build.sh'):
            self.stub(path)
        self.stub('tests/hil/run.sh', '''
echo "options $* ${ROBOT_OPTIONS:-none}" >> "$TRACE"
mkdir -p "$KFSW_ROBOT_OUT_DIR"
echo "$REPORT" > "$KFSW_ROBOT_OUT_DIR/output.xml"''')
        manifest = self.repo / 'tests/requirements/software.json'
        manifest.parent.mkdir()
        case = dict(id='startup', suite=['Hosted'], test='Ready', source='tests/hil/boot.robot')
        manifest.write_text(json.dumps(dict(version=1, required=[case])))
        self.env['ROBOT_OPTIONS'] = '--test Other'
        self.env['REPORT'] = (f'<robot><suite name="Hosted">{ROOT_SETUP}'
                              '<meta name="KFSW execution">executed</meta>'
                              '<test name="Other"><status status="PASS"/></test>'
                              '<status status="PASS"/></suite></robot>')
        result = self.run_script('robot.sh')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('options --exclude physical --test Other', self.trace())
        self.assertNotIn('REQUIRED CASE', result.stdout)

        self.env['KFSW_ROBOT_ACCEPTANCE'] = '1'
        result = self.run_script('robot.sh')
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn('REQUIRED CASE: FAIL startup', result.stdout)
        self.assertNotIn('ROBOT RESULT: PASS', result.stdout)
        self.assertIn('options --dryrun none', self.trace())
        self.assertIn('options --exclude physical none', self.trace())

        self.env['REPORT'] = self.env['REPORT'].replace('Other', 'Ready')
        result = self.run_script('robot.sh')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('REQUIRED CASES: PASS 1', result.stdout)

    def test_software_acceptance_counts(self):
        result_file = self.root / 'output.xml'
        result_file.write_text(f'<robot><suite name="Hosted">{ROOT_SETUP}<meta name="KFSW execution">executed</meta><test name="optional">'
                               '<status status="SKIP">missing tool</status>'
                               '</test><status status="SKIP"/></suite></robot>')
        for acceptance, expected in (('0', 0), ('1', 1)):
            self.env['KFSW_ROBOT_ACCEPTANCE'] = acceptance
            result = subprocess.run([sys.executable, str(self.ci / 'robot-counts.py'),
                                     str(result_file)], env=self.env, capture_output=True, text=True)
            self.assertEqual(result.returncode, expected, result.stdout)
            self.assertIn('executed=0 skipped=1 failed=0', result.stdout)

    def test_proof_failure(self):
        self.board_fixture()
        key = self.root / 'not-a-key'
        key.write_text('fixture')
        self.env['KFSW_MCUBOOT_KEY'] = str(key)
        self.stub('tools/f746-proof.sh', 'exit 7')
        result = self.run_script('board.sh')
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn('f746-proof (exit 7)', result.stdout)
        with self.lock_file.open('a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)


class StaticAnalysis(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='kfsw-analysis-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.repo = self.root / 'arbitrary checkout [1]'
        self.ci = self.repo / 'tools/ci'
        self.ci.mkdir(parents=True)
        self.binary = self.root / 'bin'
        self.binary.mkdir()
        for command in ('bash', 'env', 'python3', 'readlink', 'dirname', 'rm', 'mkdir',
                        'cat', 'sed', 'grep', 'tail', 'nproc', 'git', 'mktemp'):
            (self.binary / command).symlink_to(shutil.which(command))
        self.env = dict(PATH=str(self.binary), LC_ALL='C',
                        KFSW_OUTPUT_ROOT=str(self.root / 'output'))
        for name in ('codechecker.sh', 'codechecker-merge.py', 'shellcheck.sh'):
            shutil.copy2(REPO / 'tools/ci' / name, self.ci / name)
        (self.repo / 'tools/_common.sh').write_text(
            f'KFSW_REPO_DIR={str(self.repo)!r}\nKFSW_ROOT={str(self.root)!r}\n'
            'KFSW_BUILD_DIR="$KFSW_OUTPUT_ROOT/nucleo_l496zg"\n'
            'ZEPHYR_BOARD=nucleo_l496zg\n')
        self.script(self.repo / 'tools/build.sh', 'exit 99')
        self.script(self.binary / 'clang-tidy', 'exit 0')
        self.script(self.binary / 'CodeChecker', '''
case "$1" in
    analyze)
        echo "$*" > "$KFSW_OUTPUT_ROOT/arguments"
        echo "Total analyzed compilation commands: ${ANALYSED:-1}"
        echo "Skipped compilation commands: ${SKIPPED:-0}"
        [[ ${UNIT_FAILED:-0} == 0 ]] || echo '[ERROR] - Analyzing test.c failed!'
        exit "${ANALYZE_STATUS:-0}"
        ;;
    parse)
        if [[ $# == 2 ]]; then
            printf '%s\\n' "${REPORT:-}"
        fi
        exit "${PARSE_STATUS:-0}"
        ;;
    *) exit 99 ;;
esac''')
        self.twister = self.root / 'twister'
        self.database = self.twister / 'variant/compile_commands.json'
        self.database.parent.mkdir(parents=True)
        self.source = self.repo / 'tests/unit/sample.c'
        self.source.parent.mkdir(parents=True)
        self.source.write_text('int test;\n')
        self.entry = dict(directory=str(self.root), file=str(self.source),
                          arguments=['cc', '-DONE=1', '-c', str(self.source)])
        self.database.write_text(json.dumps([self.entry]))

    def script(self, path, body):
        path.write_text('#!/usr/bin/env bash\nset -eu\n' + body + '\n')
        path.chmod(0o755)

    def run_analysis(self):
        return subprocess.run([str(self.ci / 'codechecker.sh'), '--tests-only',
                               str(self.twister)], env=self.env, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=10)

    def test_application_worktree_findings_preserve_severity_policy(self):
        build = Path(self.env['KFSW_OUTPUT_ROOT']) / 'nucleo_l496zg'
        build.mkdir(parents=True)
        (build / 'compile_commands.json').write_text(json.dumps([self.entry]))
        self.script(self.repo / 'tools/build.sh', 'exit 0')
        self.script(self.binary / 'west', '''
while [[ $1 != -d ]]; do shift; done
mkdir -p "$2"
echo '[]' > "$2/compile_commands.json"''')
        self.script(self.binary / 'cmake', 'exit 0')
        for path, severity, expected in (
                (self.repo / 'app/src/main.c', 'MEDIUM', 1),
                (self.repo / 'app/src/main.c', 'LOW', 0),
                (self.root / 'kfsw-services/src/main.c', 'MEDIUM', 1),
                (self.root / 'kfsw-services/src/main.c', 'LOW', 0),
                (self.root / 'kfsw-comms/third_party/main.c', 'HIGH', 0)):
            with self.subTest(path=path, severity=severity):
                self.env['REPORT'] = f'[{severity}] {path}:1:1: fixture [checker]'
                self.env['PARSE_STATUS'] = '2'
                result = subprocess.run([str(self.ci / 'codechecker.sh')], env=self.env,
                                        text=True, capture_output=True, timeout=10)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                arguments = (Path(self.env['KFSW_OUTPUT_ROOT']) / 'arguments').read_text()
                self.assertIn('--keep-gcc-intrin', arguments)

    def test_worktree_findings_and_dependency_policy(self):
        for path, severity, expected in (
                (self.source, 'MEDIUM', 1), (self.source, 'LOW', 1),
                (self.root / 'kfsw-services/src/sample.c', 'HIGH', 1),
                (self.repo / 'tests/third_party/sample.c', 'HIGH', 0),
                (self.root / 'zephyr/sample.c', 'HIGH', 0),
                (self.root / 'other/tests/sample.c', 'HIGH', 0)):
            with self.subTest(path=path, severity=severity):
                self.env['REPORT'] = f'[{severity}] {path}:1:1: fixture [checker]'
                result = self.run_analysis()
                self.assertEqual(result.returncode, expected, result.stdout)

    def test_symlinked_dependency_findings(self):
        dependency = self.root / 'kfsw-services'
        checkout = self.root / 'shared-services'
        (checkout / 'src').mkdir(parents=True)
        dependency.symlink_to(checkout, target_is_directory=True)
        for root in (dependency, checkout):
            with self.subTest(root=root):
                self.env['REPORT'] = f'[HIGH] {root}/src/sample.c:1:1: fixture [checker]'
                result = self.run_analysis()
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn(self.env['REPORT'], result.stdout)

    def test_database_variants_and_owned_translation_units(self):
        entries = [self.entry, dict(self.entry, arguments=['cc', '-DTWO=1', '-c',
                                                          str(self.source)]),
                   dict(self.entry, directory=str(self.twister)),
                   dict(self.entry, file=str(self.root / 'kfsw-services/src/sample.c')),
                   dict(self.entry, file=str(self.repo / 'tests/third_party/sample.c')),
                   dict(self.entry, file=str(self.source.with_suffix('.cpp')))]
        self.database.write_text(json.dumps(entries))
        other = self.twister / 'second/compile_commands.json'
        other.parent.mkdir()
        other.write_text(json.dumps([self.entry]))
        self.env['ANALYSED'] = '3'
        result = self.run_analysis()
        self.assertEqual(result.returncode, 0, result.stdout)
        output = Path(self.env['KFSW_OUTPUT_ROOT'])
        selected = json.loads((output / 'codechecker-tests/compile_commands.json').read_text())
        self.assertEqual(selected, entries[:3])
        arguments = (output / 'arguments').read_text()
        skip_patterns = (output / 'codechecker-tests/skip.txt').read_text().splitlines()
        self.assertTrue(any(pattern.startswith('+') and
                            fnmatch.fnmatch(str(self.source), pattern[1:])
                            for pattern in skip_patterns))
        self.assertIn('--compile-uniqueing none', arguments)
        self.assertIn('--keep-gcc-intrin', arguments)
        self.assertIn('--analyzer-config clang-tidy:cc-verbatim-args-file=', arguments)
        profile_args = shlex.split((output / 'codechecker-tests/tidyargs.txt').read_text())
        profile = json.loads(profile_args[0].removeprefix('-config='))
        self.assertEqual(profile['Checks'].split(',')[0], '-*')
        for check in ('bugprone-sizeof-expression', 'bugprone-suspicious-memset-usage',
                      'bugprone-misplaced-widening-cast', 'clang-analyzer-core.*'):
            self.assertIn(check, profile['Checks'].split(','))

    def test_bad_or_empty_databases_fail_before_analysis(self):
        empty_command = dict(self.entry)
        del empty_command['arguments']
        empty_command['command'] = ' '
        for content in ('{', '{}', '[]', '[{}]', '[{"file": 1}]',
                        json.dumps([dict(self.entry, arguments=[])]),
                        json.dumps([dict(self.entry, arguments=[''])]),
                        json.dumps([empty_command]),
                        json.dumps([dict(self.entry, directory=1)]),
                        json.dumps([dict(self.entry, file='/outside/tests/sample.c')])):
            with self.subTest(content=content):
                self.database.write_text(content)
                result = self.run_analysis()
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertNotIn('RESULT: PASS', result.stdout)
        self.database.unlink()
        self.assertNotEqual(self.run_analysis().returncode, 0)

    def test_only_selected_cmake_commands_need_tokenizing(self):
        merge = runpy.run_path(str(self.ci / 'codechecker-merge.py'))['merge']
        selected = {'directory': str(self.root), 'file': str(self.source),
                    'command': shlex.join(self.entry['arguments'])}
        dependency = {'directory': str(self.root), 'file': 'zephyr/src/main.c'}
        entries = [self.entry, selected,
                   dict(dependency, command='cc -c zephyr/src/main.c'),
                   dict(dependency, command=r'cc -DVERSION="\"build 1\"" -c zephyr/src/main.c')]
        self.database.write_text(json.dumps(entries))
        with mock.patch.object(shlex, 'split', wraps=shlex.split) as split:
            self.assertEqual(merge([self.database], self.repo / 'tests'), [self.entry])
        split.assert_called_once_with(selected['command'])
        self.assertEqual(merge([self.database]), [self.entry, *entries[2:]])

    def test_malformed_excluded_entries_still_fail_before_analysis(self):
        dependency = {'directory': str(self.root), 'file': 'zephyr/src/main.c'}
        for fields in ({}, {'arguments': []}, {'arguments': ['cc', 1]},
                       {'arguments': ['']}, {'command': ' '}, {'command': '"" -c x.c'},
                       {'command': 'cc "missing quote'}, {'command': 'cc \\'},
                       {'command': "cc 'missing quote"}, {'command': 1},
                       {'directory': 'relative', 'command': 'cc -c x.c'}):
            with self.subTest(fields=fields):
                self.database.write_text(json.dumps([self.entry, dependency | fields]))
                result = self.run_analysis()
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn(str(self.database), result.stdout)
                self.assertFalse((Path(self.env['KFSW_OUTPUT_ROOT']) / 'arguments').exists())

    def test_relative_paths_are_resolved_in_each_build_directory(self):
        outside = self.root / 'zephyr'
        outside.mkdir()
        (self.repo / 'tests/unit/link.c').symlink_to(outside / 'sample.c')
        (outside / 'link.c').symlink_to(self.source)
        selected = dict(self.entry, directory=str(outside), file='link.c')
        entries = [dict(selected, directory=str(self.source.parent)), selected,
                   dict(selected, file=str(self.source))]
        self.database.write_text(json.dumps(entries))
        result = self.run_analysis()
        self.assertEqual(result.returncode, 0, result.stdout)
        output = Path(self.env['KFSW_OUTPUT_ROOT']) / 'codechecker-tests/compile_commands.json'
        self.assertEqual(json.loads(output.read_text()), [selected])

    def test_relative_sources_and_command_strings(self):
        entry = dict(directory=str(self.repo), file='tests/unit/sample.c',
                     command='cc -c tests/unit/sample.c')
        self.database.write_text(json.dumps([entry]))
        result = self.run_analysis()
        self.assertEqual(result.returncode, 0, result.stdout)
        selected = Path(self.env['KFSW_OUTPUT_ROOT']) / 'codechecker-tests/compile_commands.json'
        self.assertEqual(json.loads(selected.read_text()), [entry])

    def test_analysis_cannot_remove_its_input_or_pass_without_a_checker(self):
        (self.binary / 'CodeChecker').unlink()
        self.assertNotEqual(self.run_analysis().returncode, 0)
        self.script(self.binary / 'CodeChecker', 'exit 99')
        self.twister = Path(self.env['KFSW_OUTPUT_ROOT']) / 'codechecker-tests'
        self.twister.mkdir(parents=True, exist_ok=True)
        marker = self.twister / 'input'
        marker.write_text('preserve')
        self.assertNotEqual(self.run_analysis().returncode, 0)
        self.assertEqual(marker.read_text(), 'preserve')

    def test_analyzer_and_parser_failures_cannot_pass(self):
        for setting in (dict(ANALYZE_STATUS='7'), dict(ANALYSED='0'),
                        dict(UNIT_FAILED='1'), dict(PARSE_STATUS='1'),
                        dict(ANALYSED='1', SKIPPED='1'), dict(ANALYSED='2'),
                        dict(ANALYSED='bogus')):
            with self.subTest(setting=setting):
                self.env.update(setting)
                result = self.run_analysis()
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertNotIn('RESULT: PASS', result.stdout)
                for key in setting:
                    del self.env[key]

    def test_shellcheck_selection_and_failures(self):
        for name, body in (('tools/entrypoint', '#!/usr/bin/env bash\necho ok\n'),
                           ('tests/sample.sh', '#!/bin/sh\necho ok\n'),
                           ('testbench/radio-uhf/sample.sh', '#!/bin/sh\necho ok\n'),
                           ('tools/not-shell', '#!/usr/bin/env python3\npass\n'),
                           ('tools/third_party/ignored.sh', '#!/bin/sh\nexit 0\n')):
            path = self.repo / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(body)
        subprocess.run(['git', 'init', '-q', str(self.repo)], check=True)
        subprocess.run(['git', '-C', str(self.repo), 'add', '.'], check=True)
        gitlink = 'tests/platform/submodule with spaces'
        subprocess.run(['git', '-C', str(self.repo), 'update-index', '--add',
                        '--cacheinfo', '160000,' + '1' * 40 + ',' + gitlink], check=True)
        (self.repo / gitlink).mkdir(parents=True)
        (self.repo / 'tools/untracked.sh').write_text('#!/bin/sh\nexit 99\n')
        self.env['CAPTURE'] = str(self.root / 'shellcheck-arguments')
        self.script(self.binary / 'shellcheck',
                    'printf "%s\\n" "$@" > "$CAPTURE"\nexit "${CHECK_STATUS:-0}"')
        def run():
            return subprocess.run([str(self.ci / 'shellcheck.sh')], env=self.env,
                                  text=True, capture_output=True, timeout=10)
        result = run()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        arguments = Path(self.env['CAPTURE']).read_text().splitlines()
        self.assertIn('--severity=warning', arguments)
        self.assertIn('tools/entrypoint', arguments)
        self.assertIn('tests/sample.sh', arguments)
        self.assertIn('testbench/radio-uhf/sample.sh', arguments)
        self.assertNotIn('tools/not-shell', arguments)
        self.assertNotIn('tools/untracked.sh', arguments)
        self.assertNotIn('tools/third_party/ignored.sh', arguments)
        self.assertNotIn(gitlink, arguments)
        (self.repo / gitlink).rmdir()
        self.assertEqual(run().returncode, 0)
        missing = self.repo / 'tests/sample.sh'
        missing.unlink()
        result = run()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Missing tracked file: tests/sample.sh', result.stderr)
        missing.write_text('#!/bin/sh\necho ok\n')
        self.env['CHECK_STATUS'] = '1'
        self.assertNotEqual(run().returncode, 0)
        (self.binary / 'shellcheck').unlink()
        self.assertNotEqual(run().returncode, 0)

    @unittest.skipUnless(shutil.which('shellcheck'), 'ShellCheck is not installed')
    def test_shellcheck_rejects_unassigned_variable(self):
        (self.binary / 'shellcheck').symlink_to(shutil.which('shellcheck'))
        path = self.repo / 'tests/fixture.sh'
        path.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(['git', 'init', '-q', str(self.repo)], check=True)
        path.write_text('#!/bin/sh\nvalue="two words"\nprintf "%s\\n" "$value"\n')
        subprocess.run(['git', '-C', str(self.repo), 'add', 'tests/fixture.sh'], check=True)
        command = [str(self.ci / 'shellcheck.sh')]
        result = subprocess.run(command, env=self.env, text=True, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        path.write_text(path.read_text().replace('value="two words"\n', ''))
        result = subprocess.run(command, env=self.env, text=True, capture_output=True, timeout=10)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('SC2154', result.stdout)


class RequiredEvidence(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='kfsw-required-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.report = self.root / 'output.xml'
        self.manifest = self.root / 'required.json'
        self.case = {'id': 'startup', 'suite': ['Hil', 'Boot'], 'test': 'Ready',
                     'source': 'tests/hil/boot.robot'}
        self.selection = {'version': 1, 'required': [self.case]}
        self.manifest.write_text(json.dumps(self.selection))

    def write_report(self, cases):
        root = ET.Element('robot')
        suites = {}
        for identity, status in cases:
            parent = root
            for depth, name in enumerate(identity[:-1], 1):
                path = tuple(identity[:depth])
                if path not in suites:
                    suite = ET.SubElement(parent, 'suite', name=name)
                    if parent is root:
                        suite.append(ET.fromstring(ROOT_SETUP))
                        ET.SubElement(suite, 'meta', name='KFSW execution').text = 'executed'
                    ET.SubElement(suite, 'status', status='PASS')
                    suites[path] = suite
                parent = suites[path]
            test = ET.SubElement(parent, 'test', name=identity[-1])
            ET.SubElement(test, 'status', status=status)
        ET.ElementTree(root).write(self.report)
        return root

    def check(self, *options, required=True):
        arguments = [sys.executable, str(REPO / 'tools/ci/robot-counts.py'), str(self.report)]
        if required:
            arguments += ['--required', str(self.manifest)]
        return subprocess.run(arguments + list(options), text=True, capture_output=True,
                              env=dict(os.environ, KFSW_ROBOT_ACCEPTANCE='0'), timeout=5)

    def test_only_executed_reports_count(self):
        for marker in ('preview', 'missing', 'duplicate'):
            root = self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS')])
            suite = root.find('suite')
            meta = suite.find('meta')
            if marker == 'missing':
                suite.remove(meta)
            elif marker == 'duplicate':
                suite.append(ET.fromstring(ET.tostring(meta)))
            else:
                meta.text = marker
            ET.ElementTree(root).write(self.report)
            with self.subTest(marker=marker):
                self.assertEqual(self.check().returncode, 1)
                self.assertEqual(self.check(required=False).returncode, 1)
                self.assertEqual(self.check('--board', required=False).returncode, 1)

    def test_dry_run_cannot_override_execution_metadata(self):
        hil = self.root / 'hil'
        hil.mkdir()
        shutil.copy(REPO / 'tests/hil/__init__.robot', hil)
        (hil / 'boot.robot').write_text('*** Test Cases ***\nReady\n    No Operation\n'
                                        '*** Keywords ***\nPrepare Board Fixture\n    No Operation\n')
        python = REPO.parent / '.venv/bin/python'
        for flags, expected in (([], 0), (['--dryrun'], 1)):
            with self.subTest(flags=flags):
                result = subprocess.run(
                    [python if python.is_file() else sys.executable, '-m', 'robot',
                     '--outputdir', self.root, '--report', 'NONE', '--log', 'NONE',
                     '--metadata', 'KFSW execution:executed', *flags, hil],
                    env=dict(os.environ, ROBOT_OPTIONS=''), text=True, capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(self.check().returncode, expected)
                self.assertEqual(self.check('--board', required=False).returncode, expected)

    def test_complete_selection(self):
        self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS'),
                           (('Hil', 'Optional', 'Other'), 'SKIP')])
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('REQUIRED CASES: PASS 1', result.stdout)

    def test_board_rejects_hosted_selection_without_image_binding(self):
        self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS')])
        self.assertEqual(self.check('--board').returncode, 0)  # Legacy untyped manifest.
        self.selection['evidence_kind'] = 'physical'
        self.manifest.write_text(json.dumps(self.selection))
        self.assertEqual(self.check('--board').returncode, 0)
        self.selection['evidence_kind'] = 'hosted'
        self.manifest.write_text(json.dumps(self.selection))
        result = self.check('--board')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('hosted', result.stderr)
        self.assertNotIn('REQUIRED CASES: PASS', result.stdout)

    def test_required_case_must_be_present_and_pass_once(self):
        for states in ([], ['SKIP'], ['FAIL'], ['PASS', 'PASS'], ['PASS', 'SKIP']):
            with self.subTest(states=states):
                self.write_report([(('Hil', 'Optional', 'Other'), 'PASS')] +
                                  [(('Hil', 'Boot', 'Ready'), state) for state in states])
                result = self.check('--board')
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn('startup', result.stdout)

    def test_equal_test_names_in_different_suites_are_distinct(self):
        self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS'),
                           (('Hil', 'Other', 'Ready'), 'SKIP')])
        self.assertEqual(self.check().returncode, 0)
        self.write_report([(('Hil', 'Other', 'Ready'), 'PASS')])
        self.assertEqual(self.check().returncode, 1)
        self.write_report([(('Hil.Boot', 'Ready'), 'PASS')])
        self.assertEqual(self.check().returncode, 1)

    def test_explicit_empty_manifest_does_not_disable_the_gate(self):
        self.write_report([(('Hil', 'Optional', 'Other'), 'PASS')])
        result = self.check('--required', '')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('ROBOT COUNTS ERROR', result.stderr)

    def test_duplicate_suite_paths_are_ambiguous(self):
        root = self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS')])
        suite = root.find('suite/suite')
        root.find('suite').append(ET.fromstring(ET.tostring(suite)))
        ET.ElementTree(root).write(self.report)
        self.assertEqual(self.check().returncode, 1)

    def test_malformed_reports_fail(self):
        reports = ['<robot>', '<results/>', '<robot/>',
                   '<bogus><test name="Ready"><status status="PASS"/></test></bogus>',
                   '<robot><suite><test name="Ready"><status status="PASS"/>'
                   '</test></suite></robot>']
        for xml in reports:
            with self.subTest(xml=xml):
                self.report.write_text(xml)
                self.assertEqual(self.check().returncode, 1)
                self.assertEqual(self.check(required=False).returncode, 1)
                self.assertEqual(self.check('--board', required=False).returncode, 1)
        for state in ('', 'NOT RUN', 'UNKNOWN'):
            self.write_report([(('Hil', 'Boot', 'Ready'), state)])
            self.assertEqual(self.check().returncode, 1)
            self.assertEqual(self.check(required=False).returncode, 1)
        for bad_status in ('missing', 'duplicate'):
            root = self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS')])
            test = root.find('.//test')
            if bad_status == 'missing':
                test.remove(test.find('status'))
            else:
                ET.SubElement(test, 'status', status='PASS')
            ET.ElementTree(root).write(self.report)
            self.assertEqual(self.check().returncode, 1)
            self.assertEqual(self.check(required=False).returncode, 1)
        self.report.unlink()
        self.assertEqual(self.check().returncode, 1)

    def test_failed_suite_cannot_be_accepted(self):
        for status in ('FAIL', 'SKIP'):
            with self.subTest(status=status):
                root = self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS')])
                root.find('suite/status').set('status', status)
                ET.ElementTree(root).write(self.report)
                self.assertEqual(self.check().returncode, 1)
                self.assertEqual(self.check(required=False).returncode, 1)
                self.assertEqual(self.check('--board', required=False).returncode, 1)

    def test_malformed_or_empty_manifests_fail(self):
        self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS')])
        for manifest in ([], {}, {'version': True, 'required': [self.case]},
                         {'version': 2, 'required': [self.case]},
                         {'version': 1, 'required': []},
                         {'version': 1, 'required': [self.case, self.case]},
                         {'version': 1, 'required': [self.case, dict(self.case, id='other')]},
                         {'version': 1, 'required': [self.case, dict(self.case, test='Other')]},
                         {'version': 1, 'required': [dict(self.case, suite='Hil.Boot')]},
                         {'version': 1, 'required': [dict(self.case, test='')]},
                         {'version': 1, 'required': [dict(self.case, test=None)]}):
            with self.subTest(manifest=manifest):
                self.manifest.write_text(json.dumps(manifest))
                self.assertEqual(self.check().returncode, 1)
        for text in ('{', '{"version": 1, "version": 1, "required": []}'):
            self.manifest.write_text(text)
            self.assertEqual(self.check().returncode, 1)
        self.manifest.unlink()
        self.assertEqual(self.check().returncode, 1)

    def test_defaults_keep_optional_and_empty_report_behavior(self):
        self.write_report([(('Hil', 'Optional', 'Other'), 'SKIP')])
        self.assertEqual(self.check(required=False).returncode, 0)
        self.assertEqual(self.check('--board', required=False).returncode, 3)
        self.report.write_text(f'<robot><suite name="Empty">{ROOT_SETUP}<meta name="KFSW execution">executed</meta><status status="SKIP"/></suite></robot>')
        self.assertEqual(self.check(required=False).returncode, 0)
        self.assertEqual(self.check('--board', required=False).returncode, 3)

    def test_seed_manifest_references_exist(self):
        identifiers = set()
        for path in sorted((REPO / 'tests/requirements').glob('*.json')):
            manifest = json.loads(path.read_text())
            for case in manifest['required']:
                self.assertNotIn(case['id'], identifiers)
                identifiers.add(case['id'])
                source = REPO / case['source']
                self.assertTrue(source.is_file(), source)
                self.assertEqual(source.read_text().splitlines().count(case['test']), 1)
                self.assertEqual(case['suite'], ['Hil', source.stem.replace('_', ' ').title()])
            self.manifest.write_text(json.dumps(manifest))
            self.write_report([(tuple(case['suite']) + (case['test'],), 'PASS')
                               for case in manifest['required']])
            self.assertEqual(self.check().returncode, 0)
        interrupted = {f'fwu.interrupted.{protocol}.{boundary}'
                       for protocol in ('ftp', 'lite')
                       for boundary in ('erase-1', 'erase-80', 'write-512', 'write-65536')}
        self.assertTrue(interrupted <= identifiers)
        self.assertEqual(len(identifiers), 6 + len(interrupted))
        mapping = REPO / 'tests/requirements/README.md'
        for target in re.findall(r'\]\(([^)]+)\)', mapping.read_text()):
            self.assertTrue((mapping.parent / target).is_file(), target)
        health_case = 'test_a_component_is_late_before_it_is_overdue'
        self.assertIn(health_case, mapping.read_text())
        self.assertIn(f'ZTEST(services_health, {health_case})',
                      (REPO / 'tests/unit/services_health/src/main.c').read_text())

    def binding_fixture(self):
        self.write_report([(('Hil', 'Boot', 'Ready'), 'PASS')])
        self.selection['evidence_kind'] = 'hosted'
        self.manifest.write_text(json.dumps(self.selection))
        self.image = self.root / 'zephyr.exe'
        self.image.write_bytes(b'fixture executable image')
        self.config = self.root / '.config'
        self.config.write_bytes(b'CONFIG_KFSW_PARAM_TEST_DEFINITIONS=y\n')
        self.context = self.root / 'expected-context.json'
        self.expected = {
            'version': 1, 'sources': {'k-fsw': 'a' * 40, 'kfsw-services': 'b' * 40},
            'snapshot_sha256': 'c' * 64, 'profile': 'linux-robot',
            'config_sha256': hashlib.sha256(self.config.read_bytes()).hexdigest(),
            'evidence_kind': 'hosted',
        }
        self.context.write_text(json.dumps(self.expected))
        self.binding = self.root / 'binding.json'
        self.record = {
            'version': 1, 'context': self.expected,
            'report_sha256': hashlib.sha256(self.report.read_bytes()).hexdigest(),
            'image_sha256': hashlib.sha256(self.image.read_bytes()).hexdigest(),
        }
        self.binding.write_text(json.dumps(self.record))

    def check_binding(self, *options, required=True):
        return self.check('--binding', str(self.binding), '--image', str(self.image),
                          '--context', str(self.context), '--config', str(self.config),
                          *options, required=required)

    def test_matching_image_binding(self):
        self.binding_fixture()
        result = self.check_binding()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('IMAGE BINDING: PASS', result.stdout)
        # Clean contexts may omit a snapshot; omission does not prove cleanliness.
        del self.expected['snapshot_sha256']
        self.context.write_text(json.dumps(self.expected))
        self.binding.write_text(json.dumps(self.record))
        self.assertEqual(self.check_binding().returncode, 0)

    def test_image_binding_checks_actual_files(self):
        for artifact in ('report', 'image', 'config'):
            with self.subTest(artifact=artifact):
                self.binding_fixture()
                path = getattr(self, artifact)
                changed = b'\n<!--changed-->\n' if artifact == 'report' else b'\nchanged'
                path.write_bytes(path.read_bytes() + changed)
                result = self.check_binding()
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn('sha256', result.stderr)
                path.unlink()
                self.assertEqual(self.check_binding().returncode, 1)

    def test_image_binding_matches_independent_context(self):
        replacements = {
            'sources': {'k-fsw': 'd' * 40, 'kfsw-services': 'b' * 40},
            'snapshot_sha256': 'd' * 64, 'profile': 'different-profile',
            'config_sha256': 'e' * 64, 'evidence_kind': 'physical',
        }
        for key, value in replacements.items():
            with self.subTest(key=key):
                self.binding_fixture()
                record = json.loads(self.binding.read_text())
                record['context'][key] = value
                self.binding.write_text(json.dumps(record))
                result = self.check_binding()
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)

    def test_hosted_binding_cannot_satisfy_physical_selection(self):
        self.binding_fixture()
        self.selection['evidence_kind'] = 'physical'
        self.manifest.write_text(json.dumps(self.selection))
        self.assertEqual(self.check_binding().returncode, 1)
        self.selection['evidence_kind'] = 'hosted'
        self.manifest.write_text(json.dumps(self.selection))
        self.assertEqual(self.check_binding('--board').returncode, 1)
        del self.selection['evidence_kind']
        self.manifest.write_text(json.dumps(self.selection))
        self.assertEqual(self.check_binding().returncode, 1)

    def test_malformed_image_bindings_fail(self):
        self.binding_fixture()
        for key in self.record:
            record = dict(self.record)
            del record[key]
            self.binding.write_text(json.dumps(record))
            self.assertEqual(self.check_binding().returncode, 1)
        for key, value in (('version', True), ('version', 2), ('extra', 1),
                           ('report_sha256', ''), ('image_sha256', 'A' * 64),
                           ('report_sha256', True), ('context', [])):
            with self.subTest(key=key, value=value):
                self.binding.write_text(json.dumps(dict(self.record, **{key: value})))
                self.assertEqual(self.check_binding().returncode, 1)
        for content in ('{', '[]', '{"version":1,"version":1}'):
            self.binding.write_text(content)
            self.assertEqual(self.check_binding().returncode, 1)
        self.binding.unlink()
        self.assertEqual(self.check_binding().returncode, 1)

    def test_malformed_expected_context_fails(self):
        self.binding_fixture()
        for key, value in (('version', True), ('sources', {}),
                           ('sources', {'k-fsw': 'short'}),
                           ('sources', {'other': 'a' * 40}),
                           ('snapshot_sha256', None), ('profile', ''),
                           ('config_sha256', 'wrong'), ('evidence_kind', 'unknown'),
                           ('extra', True)):
            with self.subTest(key=key, value=value):
                self.context.write_text(json.dumps(dict(self.expected, **{key: value})))
                self.assertEqual(self.check_binding().returncode, 1)
        self.context.unlink()
        self.assertEqual(self.check_binding().returncode, 1)

    def test_binding_options_require_a_complete_selection(self):
        self.binding_fixture()
        self.assertEqual(self.check('--binding', str(self.binding)).returncode, 2)
        self.assertEqual(self.check('--image', str(self.image)).returncode, 2)
        self.assertEqual(self.check_binding(required=False).returncode, 2)

    def test_binding_does_not_replace_required_case_checks(self):
        self.binding_fixture()
        self.write_report([(('Hil', 'Boot', 'Ready'), 'SKIP')])
        self.record['report_sha256'] = hashlib.sha256(self.report.read_bytes()).hexdigest()
        self.binding.write_text(json.dumps(self.record))
        self.assertEqual(self.check_binding().returncode, 1)


if __name__ == '__main__':
    unittest.main(verbosity=2)
