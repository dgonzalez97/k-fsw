#!/usr/bin/env python3
"""Test release evidence orchestration with synthetic build artifacts."""

import importlib.util
from io import StringIO
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / 'tools'))
spec = importlib.util.spec_from_file_location('release', REPO / 'tools/release.py')
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)


class SourceValidation(unittest.TestCase):
    def test_freeze_and_check_west_pins_and_tags(self):
        commit = 'a' * 40
        project = SimpleNamespace(name='dep', path='dep', url='fixture', abspath='/fixture/dep')
        for revision in (commit, commit.upper(), 'v4.4.0'):
            project.revision = revision
            with self.subTest(revision=revision), patch.object(release, 'projects', return_value=[project]), \
                    patch.object(release, 'run', return_value=commit), patch.object(release, 'clean_source'), \
                    patch.dict(release.os.environ, {'KFSW_RELEASE_SOURCE': commit}), \
                    patch.object(sys, 'argv', ['release.py', 'freeze']), patch.object(sys, 'stdout', StringIO()) as out:
                release.main()
                frozen = release.yaml.safe_load(out.getvalue())
                self.assertEqual(release.source_state(frozen), {'k-fsw': commit, 'dep': commit})

    def test_wrong_checkout_cannot_be_frozen_or_approved_by_a_matching_snapshot(self):
        head = 'b' * 40
        project = SimpleNamespace(name='dep', path='dep', url='fixture', abspath='/fixture/dep', revision='a' * 40)
        frozen = {'manifest': {'projects': [{'name': 'dep', 'path': 'dep', 'url': 'fixture', 'revision': head}]}}
        with patch.object(release, 'projects', return_value=[project]), \
                patch.object(release, 'run', return_value=head), patch.object(release, 'clean_source'), \
                patch.dict(release.os.environ, {'KFSW_RELEASE_SOURCE': head}), \
                patch.object(sys, 'argv', ['release.py', 'freeze']):
            with self.assertRaisesRegex(ValueError, 'dep: .*west pin'):
                release.main()
            with self.assertRaisesRegex(ValueError, 'dep: .*west pin'):
                release.source_state(frozen)

    def test_nul_filenames_and_explicit_untracked_outputs(self):
        output = 'release/manifest-v2.json'
        for staged, untracked, allowed, valid in (
                ('', output + '\0', (), False),
                ('', output + '\0', (output,), True),
                (output + '\0', '', (output,), False),
                ('two words.c\0line\nbreak.c\0', '', (), False),
                ('', output + '\0other.c\0', (output,), False)):
            with self.subTest(staged=staged, untracked=untracked), \
                    patch.object(release, 'run', side_effect=[staged, untracked]), \
                    patch.object(release, 'patched_files', return_value=set()):
                if valid:
                    release.clean_source('k-fsw', Path('/fixture'), allowed_outputs=allowed)
                else:
                    with self.assertRaisesRegex(ValueError, 'dirty'):
                        release.clean_source('k-fsw', Path('/fixture'), allowed_outputs=allowed)

    def test_nul_command_output_preserves_filename_whitespace(self):
        with patch.object(release.subprocess, 'check_output', return_value=' file\n\0'):
            self.assertEqual(release.run('git', 'diff', '-z'), ' file\n\0')

    def test_b085_requires_full_sha_and_frozen_project_set(self):
        with patch.object(release, 'projects', return_value=[]), \
                patch.dict(release.os.environ, {'KFSW_RELEASE_SOURCE': 'short'}), \
                self.assertRaisesRegex(ValueError, 'full commit SHA'):
            release.source_state({'manifest': {'projects': []}})
        with patch.object(release, 'projects', return_value=[]), \
                self.assertRaisesRegex(ValueError, 'every active'):
            release.source_state({'manifest': {'projects': [{'name': 'missing'}]}})


class ReleaseEvidence(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-release-test-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.output = self.root / 'release'
        self.manifest = self.root / 'frozen.yml'
        self.manifest.write_text('fixture manifest\n')
        self.inputs = {'compiler': 'fixture gcc', 'compiler_sha256': 'c' * 64,
                       'sdk_version': 'fixture sdk', 'cmake': 'fixture cmake',
                       'west': 'fixture west', 'python': sys.version, 'ninja': 'fixture ninja',
                       'sources': {'k-fsw': 'a' * 40}, 'manifest_sha256': release.sha256(self.manifest)}
        self.build_failure = False
        self.missing_config = False
        for name, value in (
                ('check_inputs', self.inputs), ('run', 'v1.0.0'),
                ('verify_build', 'b' * 64)):
            mocked = patch.object(release, name, return_value=value)
            setattr(self, name, mocked.start())
            self.addCleanup(mocked.stop)
        mocked = patch.object(release.subprocess, 'run', side_effect=self.build)
        mocked.start()
        self.addCleanup(mocked.stop)
        mocked = patch.dict(release.os.environ, {'KFSW_RELEASE_MANIFEST': str(self.manifest)})
        mocked.start()
        self.addCleanup(mocked.stop)

    def build(self, *args, **kwargs):
        if self.build_failure:
            raise subprocess.CalledProcessError(1, args[0])
        directory = 'KFSW_GOLDEN_BUILD_DIR' if Path(args[0][1]).name == 'golden.sh' else 'KFSW_BUILD_DIR'
        self.make_build(Path(kwargs['env'][directory]))

    def make_build(self, build):
        for part in ('app', 'mcuboot'):
            source = build / part / 'zephyr'
            source.mkdir(parents=True)
            if not self.missing_config:
                (source / '.config').write_text(f'CONFIG_{part.upper()}=y\n')
            for name in ('zephyr.bin', 'zephyr.signed.bin'):
                (source / name).write_bytes(b'fixture image')

    def bundle(self):
        return json.loads((self.output / 'artifacts/release.json').read_text())

    def test_successful_bundle(self):
        release.build_release(self.output, 'fixture')
        bundle = self.bundle()
        self.assertEqual(bundle['status'], 'PASS')
        self.assertEqual(bundle['hil'], 'NOT RUN')
        self.assertEqual(bundle['target'], 'fixture')
        for key, value in self.inputs.items():
            self.assertEqual(bundle[key], value)
        self.assertEqual(bundle['results']['recovery'], 'NOT APPLICABLE')
        for name in ('requirements', 'inputs', 'build-a', 'build-b', 'reproducibility', 'final_inputs'):
            self.assertEqual(bundle['results'][name], 'PASS')
        self.assertEqual(set(bundle['configuration_sha256']), {'build-a', 'build-b'})
        for build, configs in bundle['configuration_sha256'].items():
            for relative, digest in configs.items():
                self.assertEqual(digest, release.sha256(self.output / build / relative))
        for relative, digest in bundle['artifacts'].items():
            self.assertEqual(digest, release.sha256(self.output / 'artifacts' / relative))
        self.assertIn('requirements.json', bundle['artifacts'])
        self.assertIn('requirements.schema.json', bundle['artifacts'])
        self.assertIn('app/.config', bundle['artifacts'])
        self.assertNotIn('current_check', bundle)

    def assert_failed(self, stage, error=ValueError, target='fixture'):
        with self.assertRaises(error):
            release.build_release(self.output, target)
        bundle = self.bundle()
        self.assertEqual(bundle['status'], 'FAIL')
        self.assertEqual(bundle['results'][stage], 'FAIL')
        self.assertEqual(bundle['hil'], 'NOT RUN')
        self.assertIn('error', bundle)
        return bundle

    def test_bad_inputs(self):
        self.check_inputs.side_effect = ValueError('bad input')
        bundle = self.assert_failed('inputs')
        self.assertEqual(bundle['results']['build-a'], 'NOT RUN')

    def test_build_failure(self):
        self.build_failure = True
        self.assert_failed('build-a', subprocess.CalledProcessError)

    def test_signature_failure(self):
        self.verify_build.side_effect = ValueError('bad signature')
        self.assert_failed('build-a')

    def test_missing_configuration(self):
        self.missing_config = True
        self.assert_failed('build-a', FileNotFoundError)

    def test_payload_mismatch(self):
        self.verify_build.side_effect = ['a' * 64, 'b' * 64]
        bundle = self.assert_failed('reproducibility')
        self.assertEqual(bundle['results']['recovery'], 'NOT RUN')

    def test_inputs_change_after_recovery(self):
        self.check_inputs.side_effect = [self.inputs] * 3 + [dict(self.inputs, compiler='changed')]
        self.assert_failed('final_inputs')

    def test_recovery_configuration(self):
        release.build_release(self.output, 'nucleo_l496zg')
        self.verify_build.assert_called_with(self.output / 'build-golden', self.inputs)
        bundle = self.bundle()
        self.assertEqual(bundle['results']['recovery'], 'PASS')
        self.assertIn('build-golden', bundle['configuration_sha256'])
        self.assertIn(bundle['recovery_image'], bundle['artifacts'])

    def test_missing_l496_profile_cannot_skip_recovery(self):
        with patch.object(release, 'REPO', self.root):
            bundle = self.assert_failed('recovery', target='nucleo_l496zg')
        self.assertIn('nucleo-golden.conf', bundle['error'])

    def test_recovery_verification_failure_stops_packaging(self):
        self.verify_build.side_effect = ['b' * 64, 'b' * 64, ValueError('bad recovery signature')]
        bundle = self.assert_failed('recovery', target='nucleo_l496zg')
        self.assertIn('bad recovery signature', bundle['error'])
        self.assertEqual(bundle['results']['final_inputs'], 'NOT RUN')
        self.assertNotIn('kfsw-nucleo_l496zg-recovery.signed.bin', bundle['artifacts'])

    def test_invalid_requirements(self):
        with patch.object(release, 'load_requirements', side_effect=ValueError('bad requirements')):
            self.assert_failed('requirements')
        self.check_inputs.assert_not_called()

    def test_invalid_python_selector_marks_requirements_failed(self):
        import requirement_trace
        source = self.root / 'broken.py'
        source.write_text('class Broken(:\n')
        def load_broken():
            requirement_trace.check_selector(source, {
                'kind': 'software', 'suite': 'Broken', 'case': 'test_broken'}, 'fixture')
        with patch.object(release, 'load_requirements', side_effect=load_broken):
            bundle = self.assert_failed('requirements')
        self.assertIn('invalid Python selector source', bundle['error'])
        self.check_inputs.assert_not_called()

    def test_existing_output_preserved(self):
        self.output.mkdir()
        marker = self.output / 'marker'
        marker.write_text('preserve')
        with self.assertRaises(FileExistsError):
            release.build_release(self.output, 'fixture')
        self.assertEqual(marker.read_text(), 'preserve')
        self.check_inputs.assert_not_called()


if __name__ == '__main__':
    unittest.main()
