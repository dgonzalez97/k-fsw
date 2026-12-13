#!/usr/bin/env python3
"""Exercise release manifests with synthetic west projects and build outputs."""

import contextlib
import copy
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import call, patch

REPO = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('release_manifest', REPO / 'tools/release/manifest.py')
manifest = importlib.util.module_from_spec(spec)
spec.loader.exec_module(manifest)


class ManifestTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-manifest-test-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.repo = self.root / 'k-fsw'
        self.repo.mkdir()
        self.builds = self.root / 'builds'
        self.sdk = self.root / 'sdk'
        self.sdk.mkdir()
        (self.sdk / 'sdk_version').write_text('1.0.1\n')
        self.compiler = self.root / 'gcc'
        self.compiler.write_text('#!/bin/sh\necho "fixture gcc 1.0"\n')
        self.compiler.chmod(0o755)
        self.version = '2.0.0+1'
        self.epoch = patch.dict(os.environ, {'SOURCE_DATE_EPOCH': '1234'})
        self.epoch.start()
        self.addCleanup(self.epoch.stop)
        banner = patch.object(manifest, 'check_banner')
        banner.start()
        self.addCleanup(banner.stop)
        self.sources = {'k-fsw': 'a' * 40, 'west': {'zephyr': {'commit': 'b' * 40}}}
        repo_patch = patch.object(manifest, 'REPO', self.repo)
        repo_patch.start()
        self.addCleanup(repo_patch.stop)
        source_patch = patch.object(manifest, 'source_state', return_value=self.sources)
        self.source_state = source_patch.start()
        self.addCleanup(source_patch.stop)
        manifest.prepare(self.builds, self.version, manifest.IMAGES)
        for name in manifest.IMAGES:
            self.make_build(name)
        self.finish()

    def make_build(self, name):
        directory, board, artifact = manifest.IMAGES[name]
        build = self.builds / directory
        app = build / 'app' if artifact.startswith('app/') else build
        (app / 'zephyr').mkdir(parents=True)
        image = build / artifact
        image.write_bytes(b'fixture unsigned image ' + name.encode())
        if name == 'linux':
            source = self.root / 'image.c'
            source.write_text('int main(void) { return 7; }\n')
            subprocess.run(['gcc', '-g', str(source), '-o', str(image)], check=True)
        self.write_cache(app / 'CMakeCache.txt', {
            'APPLICATION_SOURCE_DIR': str(self.repo / 'app'), 'CACHED_BOARD': board,
            'KFSW_IMAGE_VERSION': self.version, 'CMAKE_C_COMPILER': str(self.compiler),
            'CMAKE_OBJCOPY': shutil.which('objcopy'),
            'ZEPHYR_SDK_INSTALL_DIR': str(self.sdk), 'ZEPHYR_TOOLCHAIN_VARIANT': 'zephyr',
            'CONF_FILE': str(self.repo / 'app/prj.conf'),
            'DTC_OVERLAY_FILE': str(self.repo / 'app/boards/board.overlay'),
        })
        if app != build:
            self.write_cache(build / 'CMakeCache.txt', {
                'EXTRA_CONF_FILE': str(self.repo / 'config/profiles/golden.conf'),
                'EXTRA_DTC_OVERLAY_FILE': str(self.repo / 'config/profiles/golden.overlay'),
                'mcuboot_EXTRA_DTC_OVERLAY_FILE': str(self.repo / 'config/profiles/flash.overlay'),
            })
        config = 'CONFIG_BUILD_OUTPUT_STRIP_PATHS=y\nCONFIG_CSP_REPRODUCIBLE_BUILDS=y\n'
        if name.endswith('-golden'):
            config += 'CONFIG_KFSW_GOLDEN_IMAGE=y\n'
        (app / 'zephyr/.config').write_text(config)
        if app != build:
            (build / 'mcuboot/zephyr').mkdir(parents=True)
            (build / 'mcuboot/zephyr/.config').write_text('CONFIG_BOOT_SIGNATURE_TYPE_ECDSA_P256=y\n')

    def write_cache(self, path, values):
        path.write_text('// fixture\n' + '\n'.join(f'{key}:STRING={value}' for key, value in values.items()) + '\n')

    def finish(self, names=None):
        names = names or manifest.IMAGES
        manifest.collect(self.version, self.builds, names, finish=True)
        receipt = self.builds / 'build-inputs.json'
        value = manifest.read_json(receipt)
        value['complete'] = True
        receipt.write_text(json.dumps(value))

    def without_f746(self):
        shutil.rmtree(self.builds / 'ci-golden-nucleo_f746zg')
        receipt = self.builds / 'build-inputs.json'
        value = manifest.read_json(receipt)
        value['inputs']['recipes'] = manifest.recipes(manifest.REQUIRED_IMAGES)
        receipt.write_text(json.dumps(value))

    def collect(self):
        return manifest.collect(self.version, self.builds)

    def cli(self, *args):
        with contextlib.redirect_stdout(io.StringIO()) as output:
            status = manifest.main(list(map(str, args)))
        return status, output.getvalue()

    def write(self, name='manifest.json'):
        output = self.root / name
        status, _ = self.cli('write', '--version', self.version, '--builds', self.builds, '--output', output)
        self.assertEqual(status, 0)
        return output

    def test_stable_sorted_manifest_and_build_metadata(self):
        first = self.write()
        second = self.write('second.json')
        self.assertEqual(first.read_bytes(), second.read_bytes())
        value = json.loads(first.read_text())
        self.assertEqual(value['schema_version'], 2)
        self.assertEqual(value['sources'], self.sources)
        self.assertEqual(set(value['images']), set(manifest.IMAGES))
        self.assertEqual(first.read_text(), json.dumps(value, sort_keys=True, indent=2) + '\n')
        image = value['images']['nucleo_l496zg-golden']
        self.assertEqual(image['profiles'], ['app/prj.conf', 'config/profiles/golden.conf'])
        self.assertEqual(image['overlays'], ['app/boards/board.overlay', 'config/profiles/golden.overlay'])
        self.assertEqual(image['toolchain']['sdk_version'], '1.0.1')
        self.assertEqual(image['toolchain']['compiler'], 'fixture gcc 1.0')
        self.assertEqual(image['toolchain']['compiler_sha256'], manifest.release.sha256(self.compiler))

    def test_optional_f746(self):
        self.without_f746()
        self.assertEqual(set(self.collect()['images']), manifest.REQUIRED_IMAGES)
        output = self.write()
        self.make_build('nucleo_f746zg-golden')
        self.assertEqual(self.cli('verify', output, '--builds', self.builds)[0], 0)

    def test_default_output_and_rebuild_information(self):
        status, _ = self.cli('write', '--version', self.version, '--builds', self.builds)
        self.assertEqual(status, 0)
        output = self.repo / 'release' / f'manifest-{self.version}.json'
        self.assertTrue(output.is_file())
        self.assertEqual(self.cli('info', output, '--field', 'version'), (0, self.version + '\n'))
        status, images = self.cli('info', output, '--field', 'images')
        self.assertEqual(status, 0)
        self.assertEqual(images.splitlines(), sorted(manifest.IMAGES))

    def test_missing_required_artifact_and_incomplete_optional_build(self):
        for name in ('linux', 'nucleo_f746zg-golden'):
            with self.subTest(name=name):
                directory, _, artifact = manifest.IMAGES[name]
                path = self.builds / directory / artifact
                data = path.read_bytes()
                path.unlink()
                with self.assertRaises(FileNotFoundError):
                    self.write()
                self.assertFalse((self.root / 'manifest.json').exists())
                path.write_bytes(data)

    def test_invalid_versions_and_existing_output(self):
        for version in ('', '../escape', 'a/b', 'v' * 41, 'a b', 'a"b'):
            with self.subTest(version=version), self.assertRaises(ValueError):
                manifest.collect(version, self.builds)
        output = self.write()
        before = output.read_bytes()
        with self.assertRaises(FileExistsError):
            self.write()
        self.assertEqual(before, output.read_bytes())

    def test_wrong_checkout_board_version_or_golden(self):
        cache = self.builds / 'linux/CMakeCache.txt'
        original = cache.read_text()
        for old, new in ((str(self.repo / 'app'), '/other/app'),
                         ('native_sim/native/64', 'native_sim/native'),
                         (self.version, 'different')):
            with self.subTest(new=new), self.assertRaises(ValueError):
                cache.write_text(original.replace(old, new))
                self.collect()
        cache.write_text(original)
        config = self.builds / 'linux/zephyr/.config'
        config.write_text(config.read_text() + 'CONFIG_KFSW_GOLDEN_IMAGE=y\n')
        with self.assertRaisesRegex(ValueError, 'Golden'):
            self.collect()

    def test_reproducibility_flags_required(self):
        config = self.builds / 'linux/zephyr/.config'
        config.write_text('CONFIG_CSP_REPRODUCIBLE_BUILDS=y\n')
        with self.assertRaisesRegex(ValueError, 'STRIP_PATHS'):
            self.collect()

    def test_sources_changed_during_collection(self):
        self.source_state.side_effect = [self.sources, {'k-fsw': 'changed'}]
        with self.assertRaisesRegex(ValueError, 'Build inputs changed'):
            self.collect()

    def test_verify_hash_and_metadata_mismatches(self):
        output = self.write()
        self.assertEqual(self.cli('verify', output, '--builds', self.builds)[0], 0)
        image = self.builds / 'linux/zephyr/zephyr.exe'
        source = self.root / 'image.c'
        source.write_text('int main(void) { return 9; }\n')
        subprocess.run(['gcc', '-g', str(source), '-o', str(image)], check=True)
        status, log = self.cli('verify', output, '--builds', self.builds)
        self.assertEqual(status, 1)
        self.assertIn('MISMATCH images.linux.comparison.sha256', log)
        self.assertIn('VERIFY RESULT: FAIL', log)
        changed = copy.deepcopy(self.sources)
        changed['k-fsw'] = 'c' * 40
        self.source_state.return_value = changed
        with self.assertRaisesRegex(ValueError, 'MISMATCH build_inputs.sources.k-fsw'):
            self.cli('verify', output, '--builds', self.builds)

    def test_schema_and_image_set_rejected(self):
        output = self.write()
        original = json.loads(output.read_text())
        for value in ([], {'schema_version': 1}, {'schema_version': True},
                      {**original, 'images': {}},
                      {**original, 'images': {**original['images'], 'unknown': {}}}):
            output.write_text(json.dumps(value))
            with self.assertRaises(ValueError):
                manifest.load_manifest(output)

    def test_receipt_missing_incomplete_changed_and_duplicate_keys(self):
        receipt = self.builds / 'build-inputs.json'
        original = receipt.read_text()
        receipt.unlink()
        with self.assertRaises(FileNotFoundError):
            self.collect()
        for field, value in (('version', 'different'), ('source_date_epoch', '1235'),
                             ('recipes', {}), ('sources', {'k-fsw': 'changed'}),
                             ('build_tools', {})):
            changed = json.loads(original)
            changed['inputs'][field] = value
            receipt.write_text(json.dumps(changed))
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, 'Build inputs changed'):
                self.collect()
        receipt.write_text(original.replace('"complete": true', '"complete": false'))
        with self.assertRaisesRegex(ValueError, 'incomplete'):
            self.collect()
        receipt.write_text('{"schema_version": 1, "schema_version": 1}')
        with self.assertRaisesRegex(ValueError, 'duplicate JSON key'):
            self.collect()
        for value in ([], {'schema_version': True}, {'schema_version': 1, 'inputs': []}):
            receipt.write_text(json.dumps(value))
            with self.assertRaises(ValueError):
                self.collect()

    def test_epoch_validation_and_commit_timestamp_default(self):
        for epoch in ('', '-1', '1.2', 'tomorrow', '253402300800', '1' * 100):
            with self.subTest(epoch=epoch), self.assertRaisesRegex(ValueError, 'SOURCE_DATE_EPOCH'):
                manifest.check_epoch(epoch)
        with patch.dict(os.environ):
            os.environ.pop('SOURCE_DATE_EPOCH', None)
            with patch.object(manifest.release, 'run', side_effect=['5678', 'cmake', 'ninja', 'west']):
                inputs = manifest.build_inputs(self.version, manifest.IMAGES)
            self.assertEqual(inputs['source_date_epoch'], '5678')

    def test_prepare_refuses_existing_directory_and_finish_checks_images(self):
        marker = self.builds / 'marker'
        marker.write_text('preserve')
        with self.assertRaises(FileExistsError):
            manifest.prepare(self.builds, self.version, manifest.IMAGES)
        self.assertEqual(marker.read_text(), 'preserve')
        image = self.builds / 'linux/zephyr/zephyr.exe'
        image.unlink()
        with self.assertRaises(FileNotFoundError):
            self.cli('finish', '--builds', self.builds, '--version', self.version)

    def test_raw_evidence_excluded_but_comparison_metadata_enforced(self):
        output = self.write()
        original = manifest.read_json(output)
        changed = copy.deepcopy(original)
        changed['images']['linux']['sha256'] = 'e' * 64
        changed['images']['linux']['size_bytes'] += 10
        changed['images']['linux']['configuration_sha256'] = {'path': 'f' * 64}
        output.write_text(json.dumps(changed))
        self.assertEqual(self.cli('verify', output, '--builds', self.builds)[0], 0)
        for field, value in (('normalization', 'strip-everything'), ('tool', {}),
                             ('sha256', 'e' * 64), ('size_bytes', 0)):
            changed = copy.deepcopy(original)
            changed['images']['linux']['comparison'][field] = value
            output.write_text(json.dumps(changed))
            status, log = self.cli('verify', output, '--builds', self.builds)
            self.assertEqual(status, 1)
            self.assertIn(f'MISMATCH images.linux.comparison.{field}', log)

    def test_mcu_raw_payload_change_fails_with_field(self):
        output = self.write()
        image = self.builds / 'nucleo_l496zg/zephyr/zephyr.bin'
        image.write_bytes(image.read_bytes() + b'changed')
        status, log = self.cli('verify', output, '--builds', self.builds)
        self.assertEqual(status, 1)
        self.assertIn('MISMATCH images.nucleo_l496zg.comparison.sha256', log)

    def test_verify_rejects_reference_change_during_collection(self):
        output = self.write()
        original_image_state = manifest.image_state
        def image_state(*args):
            output.write_text(output.read_text() + ' ')
            return original_image_state(*args)
        with patch.object(manifest, 'image_state', side_effect=image_state):
            status, log = self.cli('verify', output, '--builds', self.builds)
        self.assertEqual(status, 1)
        self.assertIn('MISMATCH manifest.sha256', log)

    def test_malformed_manifest_and_duplicate_keys(self):
        output = self.root / 'bad.json'
        for value in ('{', '{"schema_version": 2, "schema_version": 2}'):
            output.write_text(value)
            with self.assertRaises(ValueError):
                manifest.load_manifest(output)


class LinuxNormalization(unittest.TestCase):
    def test_debug_paths_and_build_ids_only(self):
        with tempfile.TemporaryDirectory(prefix='kfsw-normalization-') as directory:
            root = Path(directory)
            objcopy = Path(shutil.which('objcopy'))
            originals = []
            comparisons = []
            for name, value in (('first', 7), ('other-long-path', 7), ('code-change', 9)):
                build = root / name
                build.mkdir()
                source = build / 'main.c'
                source.write_text(f'int value = {value}; int main(void) {{ return value; }}\n')
                image = build / 'image'
                subprocess.run(['gcc', '-g', '-Wl,--build-id', str(source), '-o', str(image)], check=True)
                original = image.read_bytes()
                comparisons.append(manifest.linux_comparison(image, objcopy))
                self.assertEqual(image.read_bytes(), original)
                originals.append(original)
            self.assertNotEqual(originals[0], originals[1])
            self.assertEqual(comparisons[0], comparisons[1])
            self.assertNotEqual(comparisons[0]['sha256'], comparisons[2]['sha256'])

    def test_bad_elf_and_failed_tool_rejected(self):
        with tempfile.TemporaryDirectory(prefix='kfsw-normalization-') as directory:
            image = Path(directory) / 'image'
            image.write_bytes(b'not an ELF')
            with self.assertRaisesRegex(ValueError, 'ELF'):
                manifest.linux_comparison(image, Path('/usr/bin/objcopy'))
            image.write_bytes(b'\x7fELF\x02\x01' + b'\0' * 10 + b'\x02\0')
            with self.assertRaises(subprocess.CalledProcessError):
                manifest.linux_comparison(image, Path('/usr/bin/false'))


class SourceTests(unittest.TestCase):
    def test_revision_resolution(self):
        missing = subprocess.CalledProcessError(128, ['git', 'rev-parse'])
        fallback = 'refs/heads/manifest-rev^{commit}'
        cases = (
            ('tag present', 'v4.4.0', ['b' * 40, 'b' * 40], None, False),
            ('tag absent', 'v4.4.0', [missing, 'b' * 40, 'b' * 40], None, True),
            ('branch absent', 'main', [missing, 'b' * 40, 'b' * 40], None, True),
            ('fallback absent', 'v4.4.0', [missing, missing], ValueError, True),
            ('SHA mismatch', 'd' * 40, ['d' * 40, 'b' * 40], ValueError, False),
            ('SHA absent', 'd' * 40, [missing], subprocess.CalledProcessError, False),
            ('uppercase SHA absent', 'D' * 40, [missing], subprocess.CalledProcessError, False),
            ('git unavailable', 'v4.4.0', [FileNotFoundError('git')], FileNotFoundError, False),
            ('fallback mismatch', 'v4.4.0', [missing, 'c' * 40, 'b' * 40], ValueError, True),
            ('tag mismatch', 'v4.4.0', ['c' * 40, 'b' * 40], ValueError, False),
        )
        for name, revision, responses, error, uses_fallback in cases:
            with self.subTest(name=name):
                project = SimpleNamespace(name='zephyr', abspath='/fixture/zephyr', path='zephyr',
                                          url='https://example.test/zephyr', revision=revision)
                west = SimpleNamespace(projects=[None, project], is_active=lambda p: True)
                with patch.object(manifest.Manifest, 'from_file', return_value=west), \
                        patch.object(manifest.release, 'clean_source') as clean, \
                        patch.object(manifest.release, 'sha256', return_value='c' * 64), \
                        patch.object(manifest.release, 'run', side_effect=['a' * 40, *responses]) as run:
                    if error:
                        with self.assertRaises(error) as raised:
                            manifest.source_state()
                        if name == 'fallback absent':
                            self.assertEqual(str(raised.exception),
                                             "zephyr: cannot resolve declared revision 'v4.4.0'; "
                                             'refs/heads/manifest-rev is missing or not a commit')
                            self.assertIs(raised.exception.__cause__, missing)
                        elif error is ValueError:
                            self.assertIn('zephyr: checkout differs', str(raised.exception))
                        self.assertEqual(clean.call_count, 1)
                    else:
                        source = manifest.source_state()['west']['zephyr']
                        self.assertEqual(source['revision'], revision)
                        self.assertEqual(source['commit'], 'b' * 40)
                        self.assertEqual(clean.call_count, 2)
                    expected = [call('git', 'rev-parse', 'HEAD', cwd=manifest.REPO),
                                call('git', 'rev-parse', f'{revision}^{{commit}}',
                                     cwd=Path(project.abspath))]
                    if uses_fallback:
                        expected.append(call('git', 'rev-parse', fallback, cwd=Path(project.abspath)))
                    if len(responses) > (2 if uses_fallback else 1):
                        expected.append(call('git', 'rev-parse', 'HEAD', cwd=Path(project.abspath)))
                    self.assertEqual(run.call_args_list, expected)

    def test_fallback_keeps_dirty_source_failure(self):
        project = SimpleNamespace(name='zephyr', abspath='/fixture/zephyr', revision='v4.4.0')
        west = SimpleNamespace(projects=[None, project], is_active=lambda p: True)
        missing = subprocess.CalledProcessError(128, ['git', 'rev-parse'])
        with patch.object(manifest.Manifest, 'from_file', return_value=west), \
                patch.object(manifest.release, 'patched_files', return_value=set()), \
                patch.object(manifest.release, 'run', side_effect=[
                    '', '', 'a' * 40, missing, 'b' * 40, 'b' * 40, 'file.c\0', '',
                ]), self.assertRaisesRegex(ValueError, 'zephyr: source tree is dirty: file.c'):
            manifest.source_state()

    def test_project_pins_and_active_imports(self):
        project = SimpleNamespace(name='zephyr', abspath='/fixture/zephyr', path='zephyr',
                                  url='https://example.test/zephyr', revision='v4.4.0')
        inactive = SimpleNamespace(name='host-tools')
        west = SimpleNamespace(projects=[None, project, inactive],
                               is_active=lambda p: p is project)
        with patch.object(manifest.Manifest, 'from_file', return_value=west) as load, \
                patch.object(manifest.release, 'clean_source') as clean, \
                patch.object(manifest.release, 'sha256', return_value='c' * 64), \
                patch.object(manifest.release, 'run', side_effect=['a' * 40, 'b' * 40, 'b' * 40]):
            sources = manifest.source_state()
            load.assert_called_once_with(manifest.REPO / 'west.yml')
            self.assertEqual(set(sources['west']), {'zephyr'})
            self.assertEqual(sources['west']['zephyr']['commit'], 'b' * 40)
            self.assertEqual(clean.call_count, 2)
        with patch.object(manifest.Manifest, 'from_file', return_value=west), \
                patch.object(manifest.release, 'clean_source'), \
                patch.object(manifest.release, 'run', side_effect=['a' * 40, 'b' * 40, 'c' * 40]), \
                self.assertRaisesRegex(ValueError, 'checkout differs'):
            manifest.source_state()

    def test_banner_revision_and_dirt_are_checked(self):
        with patch.object(manifest.release, 'run', return_value='b' * 40), \
                self.assertRaisesRegex(ValueError, 'banner.*checkout differs'):
            manifest.check_banner({'k-fsw': 'a' * 40}, ())
        with patch.object(manifest.release, 'run', side_effect=['a' * 40, 'file.c\0', '']), \
                self.assertRaisesRegex(ValueError, 'dirty'):
            manifest.check_banner({'k-fsw': 'a' * 40}, ())


class ShellTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='kfsw-manifest-shell-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.repo = self.root / 'k-fsw'
        self.release = self.repo / 'tools/release'
        self.release.mkdir(parents=True)
        for name in ('verify.sh', 'build.sh'):
            shutil.copy2(REPO / 'tools/release' / name, self.release / name)
        self.env = {**os.environ, 'TRACE': str(self.root / 'trace')}
        self.env.pop('KFSW_VENV_DIR', None)
        self.env.pop('SOURCE_DATE_EPOCH', None)
        self.env.pop('KFSW_VERIFY_OUTPUT', None)
        self.env.pop('KFSW_MANIFEST_INPUT', None)
        self.input = self.root / 'manifest.json'
        self.input.write_text('{}')
        (self.release / 'manifest.py').write_text('''import os, sys
with open(os.environ['TRACE'], 'a') as trace:
    trace.write('manifest ' + repr(sys.argv[1:]) + '\\n')
if sys.argv[1] == 'info':
    print({'version': '2.0.0+1', 'images': os.environ.get('IMAGES', 'linux'),
           'source_date_epoch': '1234'}[sys.argv[-1]])
elif sys.argv[1] == 'prepare':
    import pathlib
    if os.environ.get('PREPARE_EXIT'):
        sys.exit(int(os.environ['PREPARE_EXIT']))
    pathlib.Path(sys.argv[sys.argv.index('--builds') + 1]).mkdir(parents=True)
    print('1234')
else:
    sys.exit(int(os.environ.get('VERIFY_EXIT', '0')))
''')

    def run_script(self, name, *args):
        return subprocess.run(['bash', str(self.release / name), *map(str, args)],
                              env=self.env, text=True, capture_output=True)

    def test_verify_given_builds_and_exit_propagation(self):
        for status in (0, 1, 7):
            self.env['VERIFY_EXIT'] = str(status)
            result = self.run_script('verify.sh', self.input, '--builds', self.root / 'builds')
            self.assertEqual(result.returncode, status, result.stderr)
        log = Path(self.env['TRACE']).read_text()
        self.assertNotIn("'info'", log)
        self.assertIn("'verify'", log)

    def test_verify_rebuild_version_epoch_and_optional_board(self):
        (self.release / 'build.sh').write_text('''#!/bin/bash
echo "build $* epoch=$SOURCE_DATE_EPOCH" >> "$TRACE"
exit "${BUILD_EXIT:-0}"
''')
        result = self.run_script('verify.sh', self.input)
        self.assertEqual(result.returncode, 0, result.stderr)
        trace = Path(self.env['TRACE']).read_text()
        self.assertIn('2.0.0+1 --without-f746 epoch=1234', trace)
        builds = next(line.split()[1] for line in trace.splitlines() if line.startswith('build '))
        self.assertFalse(Path(builds).parent.exists())
        self.env['IMAGES'] = 'nucleo_f746zg-golden'
        self.env['BUILD_EXIT'] = '6'
        result = self.run_script('verify.sh', self.input)
        self.assertEqual(result.returncode, 6, result.stderr)
        self.assertIn('2.0.0+1 epoch=1234', Path(self.env['TRACE']).read_text())

    def test_bad_arguments(self):
        for args in ((), (self.input, '--unknown', 'directory'), (self.input, '--builds')):
            self.assertEqual(self.run_script('verify.sh', *args).returncode, 2)
        for args in ((), ('output', '../bad'), ('output', 'good', '--unknown')):
            self.assertEqual(self.run_script('build.sh', *args).returncode, 2)

    def test_verify_rejects_reference_change_during_rebuild(self):
        (self.release / 'build.sh').write_text('''#!/bin/bash
echo ' ' >> "$KFSW_MANIFEST_INPUT"
''')
        result = self.run_script('verify.sh', self.input)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn('MISMATCH manifest.sha256', result.stderr)

    def test_build_reuses_recipes_and_clears_composition_overrides(self):
        (self.repo / 'tools/build.sh').write_text('''#!/bin/bash
set -eu
[[ -z "${KFSW_SYSBUILD:-}${KFSW_CMAKE_ARGS:-}" ]]
[[ "$KFSW_EXTRA_CONF_FILE" == */release-manifest.conf ]]
mkdir -p "$KFSW_BUILD_DIR"
echo "$1 $KFSW_IMAGE_VERSION $KFSW_PRISTINE $KFSW_MCUBOOT_KEY" >> "$TRACE"
''')
        (self.repo / 'tools/ci').mkdir()
        (self.repo / 'tools/ci/golden.py').write_text('''import os, sys
with open(os.environ['TRACE'], 'a') as trace:
    trace.write('golden ' + ' '.join(sys.argv[1:]) + '\\n')
''')
        self.env.update(KFSW_SYSBUILD='1', KFSW_EXTRA_CONF_FILE='wrong', KFSW_CMAKE_ARGS='wrong')
        output = self.root / 'builds'
        result = self.run_script('build.sh', output, '2.0.0+1')
        self.assertEqual(result.returncode, 0, result.stderr)
        trace = Path(self.env['TRACE']).read_text()
        self.assertIn('linux 2.0.0+1 always', trace)
        self.assertIn('nucleo_l496zg 2.0.0+1 always', trace)
        self.assertIn('--board nucleo_f746zg', trace)
        self.assertIn("manifest ['prepare', '--builds',", trace)
        self.assertIn("manifest ['finish', '--builds',", trace)
        self.assertEqual(self.run_script('build.sh', output, '2.0.0+1').returncode, 1)
        self.env['VERIFY_EXIT'] = '7'
        result = self.run_script('build.sh', self.root / 'failed-builds', '2.0.0+1')
        self.assertEqual(result.returncode, 7, result.stderr)
        self.env['PREPARE_EXIT'] = '8'
        result = self.run_script('build.sh', self.root / 'failed-prepare', '2.0.0+1')
        self.assertEqual(result.returncode, 8, result.stderr)
        self.assertFalse((self.root / 'failed-prepare').exists())


if __name__ == '__main__':
    unittest.main()
