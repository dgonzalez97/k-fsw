#!/usr/bin/env python3
"""Check resource-report denominators and missing-evidence behavior."""

import hashlib
import importlib.util
from io import BytesIO
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location('metrics', REPO / 'tools/ci/metrics.py')
metrics = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(metrics)


def router_image(bits=64, writable=True, kind=2):
    """Reuse the profile fixture, marking its data section writable for stacks."""
    from elftools.elf.constants import SH_FLAGS
    from elftools.elf.elffile import ELFFile

    def router(symbols, memory):
        size = 2112 if bits == 32 else 2048
        symbols[:] = [('_k_thread_stack_kfsw_csp_router_thread', 0x10000, size)]

    elf_image = runpy.run_path(str(REPO / 'tests/profile-config-test.py'))['elf_image']
    raw = bytearray(elf_image((100,), bits=bits, edit=router, kind=kind))
    if writable:
        elf = ELFFile(BytesIO(raw))
        # Both little-endian fixture widths put sh_flags eight bytes into the header.
        index = elf.get_section_index('.data')
        raw[elf['e_shoff'] + index * elf['e_shentsize'] + 8] |= SH_FLAGS.SHF_WRITE
    return bytes(raw)


class Metrics(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        for name in metrics.REPOS:
            directory = self.root / name
            if name == 'k-fsw':
                directory /= 'app/src'
            directory.mkdir(parents=True)
            (directory / 'sample.c').write_text('int test(int x) { if (x) return 1; return 0; }\n')
        self.log = self.root / 'native.log'
        self.log.write_text('@READY uptime_ms=0\nthreads: 2 read, 1 unmeasured\n'
                            'tightest: 216 of 256 bytes on idle\n')

    def test_runtime_keeps_unknowns_and_denominators(self):
        report = metrics.runtime_report(self.log)
        self.assertEqual(report['threads_enumerated']['numerator'], 2)
        self.assertEqual(report['threads_enumerated']['denominator'], 3)
        self.assertIsNone(report['threads_ran']['numerator'])
        self.assertEqual(report['threads_ran']['denominator'], 3)
        self.assertEqual(report['stack_margin']['status'], 'not measured')
        self.assertEqual(report['simulator_stack_margin']['numerator'], 216)
        self.assertEqual(report['simulator_stack_margin']['denominator'], 256)

    def test_missing_is_not_zero(self):
        report = metrics.runtime_report(None)
        for row in report.values():
            self.assertEqual(row['status'], 'not measured')
            self.assertIsNone(row['numerator'])
            self.assertIsNone(row['denominator'])

    def test_invalid_or_ambiguous_evidence_is_rejected(self):
        for text in ('', 'kernel: command not found', self.log.read_text() * 2,
                     '@READY\nthreads: 1 read, 0 unmeasured\ntightest: 300 of 256 bytes on idle',
                     '@READY\nthreads: 0 read, 3 unmeasured\ntightest: 0 of 0 bytes on idle'):
            self.log.write_text(text)
            with self.assertRaises(ValueError):
                metrics.runtime_report(self.log)

    def test_source_scan_excludes_comments_literals_and_vendor_code(self):
        source = self.root / 'kfsw-services/sample.c'
        source.write_text('/* malloc(1); */\nchar *s = "k_malloc(2)";\n'
                          'void run(void) { k_malloc(3); }\n'
                          'K_THREAD_DEFINE(worker, 1024, run);\n'
                          'void create(void) { k_thread_create(&dynamic, stack); }\n')
        vendor = source.parent / 'third_party'
        vendor.mkdir()
        (vendor / 'ignored.c').write_text('malloc(2);')
        with patch.dict(sys.modules, {'lizard': None}):
            report = metrics.sources_report(self.root)
        self.assertEqual(report['allocators']['numerator'], 1)
        self.assertEqual(report['allocators']['denominator'], 5)
        self.assertEqual(report['allocators']['sites'][0]['line'], 3)
        self.assertEqual(report['thread_declarations']['sites'][0]['name'], 'worker')
        self.assertEqual(report['thread_declarations']['sites'][1]['name'], '&dynamic')
        self.assertEqual(report['complexity']['status'], 'not measured')
        self.assertIsNone(report['complexity']['numerator'])
        self.assertEqual(len(report['source_sha256']), 5)

    def test_complexity_summary_preserves_function_counts(self):
        functions = [SimpleNamespace(start_line=1, name='small', cyclomatic_complexity=1),
                     SimpleNamespace(start_line=5, name='branched', cyclomatic_complexity=7)]
        analyzer = SimpleNamespace(analyze_file=SimpleNamespace(
            analyze_source_code=lambda name, text: SimpleNamespace(function_list=functions)))
        with patch.dict(sys.modules, {'lizard': analyzer}), patch.object(
                metrics.importlib.metadata, 'version', return_value='fixture'):
            report = metrics.sources_report(self.root)['complexity']
        self.assertEqual(report['numerator'], 40)
        self.assertEqual(report['denominator'], 10)
        self.assertEqual(report['maximum'], 7)
        self.assertEqual(len(report['functions']), 10)

    def test_complexity_uses_functions_as_denominator(self):
        try:
            import lizard  # noqa: F401
        except ImportError:
            self.skipTest('Lizard not installed')
        report = metrics.sources_report(self.root)['complexity']
        self.assertEqual(report['numerator'], 10)
        self.assertEqual(report['denominator'], 5)
        self.assertEqual(report['maximum'], 2)

    def test_cli_writes_report_and_missing_repository_fails(self):
        output = self.root / 'report.json'
        command = [sys.executable, str(REPO / 'tools/ci/metrics.py'),
                   '--workspace', str(self.root), '--native-log', str(self.log),
                   '--output', str(output)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(output.read_text())
        self.assertEqual(report['schema'], 1)
        self.assertNotIn('stack_reservations', report)
        (self.root / 'kfsw-platform/sample.c').unlink()
        result = subprocess.run(command, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 1)
        self.assertIn('no source files', result.stderr)

    @unittest.skipUnless(importlib.util.find_spec('elftools'), 'workspace ELF reader required')
    def test_stack_image_cli_reads_both_widths_without_executing_firmware(self):
        output = self.root / 'report.json'
        command = [sys.executable, str(REPO / 'tools/ci/metrics.py'),
                   '--workspace', str(self.root), '--output', str(output)]
        for bits, target, filename in ((32, 'nucleo_l496zg', 'zephyr.elf'),
                                       (64, 'native_sim/native/64', 'zephyr.exe')):
            image = self.root / str(bits) / filename
            image.parent.mkdir()
            image.with_name('.config').write_text(
                f'CONFIG_BOARD_TARGET="{target}"\nCONFIG_KFSW_CSP_ROUTER_STACK_SIZE=2048\n')

            image.write_bytes(router_image(bits))
            command.extend(['--stack-image', str(image)])
        result = subprocess.run(command, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        reports = json.loads(output.read_text())['stack_reservations']
        self.assertEqual([row['reserved_bytes'] for row in reports], [2112, 2048])
        self.assertEqual([row['target'] for row in reports], ['nucleo_l496zg', 'native_sim/native/64'])
        self.assertEqual([row['stacks'][0]['requested_bytes'] for row in reports], [2048, 2048])
        image.write_bytes(router_image(writable=False))
        readonly = metrics.stack_report(image)
        self.assertIsNone(readonly['reserved_bytes'])
        self.assertEqual(readonly['stacks'][0]['reason'], 'missing stack symbol')
        image.write_bytes(router_image(kind=1))
        with self.assertRaisesRegex(ValueError, 'not a linked image'):
            metrics.stack_report(image)
        image.write_bytes(b'bad image')
        with self.assertRaisesRegex(ValueError, 'invalid ELF'):
            metrics.stack_report(image)

    @unittest.skipUnless(importlib.util.find_spec('elftools'), 'workspace ELF reader required')
    def test_hashes_identify_parsed_inputs_even_if_paths_are_replaced(self):
        image, config = self.root / 'zephyr.exe', self.root / '.config'
        binary = router_image()
        settings = b'CONFIG_KFSW_CSP_ROUTER_STACK_SIZE=2048\n'
        image.write_bytes(binary)
        config.write_bytes(settings)
        original = metrics.stack_reservations

        def replace_files(values, objects):
            image.write_bytes(b'new build')
            config.write_text('CONFIG_KFSW_CSP_ROUTER_STACK_SIZE=4096\n')
            return original(values, objects)

        with patch.object(metrics, 'stack_reservations', replace_files):
            report = metrics.stack_report(image)
        self.assertEqual(report['reserved_bytes'], 2048)
        self.assertEqual(report['image_sha256'], hashlib.sha256(binary).hexdigest())
        self.assertEqual(report['config_sha256'], hashlib.sha256(settings).hexdigest())


class StackReservations(unittest.TestCase):
    router = '_k_thread_stack_kfsw_csp_router_thread'
    config = {'CONFIG_KFSW_CSP_ROUTER_STACK_SIZE': '2048',
              'CONFIG_KFSW_HEALTH_SUPERVISOR_STACK_SIZE': '1536'}

    def test_explicit_and_generated_stacks_follow_enabled_services(self):
        config = {**self.config, 'CONFIG_KFSW_REMEXEC': 'y', 'CONFIG_SHELL_STACK_SIZE': '3072'}
        objects = [('health_stack', 0x1000, 1600), ('remexec_shell_stack', 0x2000, 3136),
                   (self.router, 0x3000, 2112), ('z_main_stack', 0x4000, 4096)]
        report = metrics.stack_reservations(config, objects)
        self.assertEqual(report['reserved_bytes'], 6848)
        self.assertEqual(report['coverage']['numerator'], 3)
        self.assertEqual(report['coverage']['denominator'], 3)
        self.assertEqual({row['service'] for row in report['stacks']},
                         {'csp_router', 'health_supervisor', 'remexec_shell'})
        del config['CONFIG_KFSW_HEALTH_SUPERVISOR_STACK_SIZE']
        report = metrics.stack_reservations(config, objects[1:])
        self.assertEqual(report['reserved_bytes'], 5248)

    def test_aliases_count_once_and_partial_overlap_withholds_total(self):
        router = (self.router, 0x1000, 2112)
        report = metrics.stack_reservations(self.config, [router, ('health_stack', 0x1000, 2112)])
        self.assertEqual(report['reserved_bytes'], 2112)
        report = metrics.stack_reservations(self.config, [router, ('health_stack', 0x1100, 1600)])
        self.assertIsNone(report['reserved_bytes'])
        self.assertIn('overlap', report['reason'])

    def test_incomplete_mapping_preserves_good_rows_and_withholds_total(self):
        good = [(self.router, 0x1000, 2112)]
        for other in ([], [('health_stack', 0x2000, 0)], [('health_stack', 0x2000, 512)],
                      [('health_stack', 0x2000, 1600), ('health_stack', 0x3000, 1600)],
                      [('health_stack', 0x2000, 1600), ('_k_thread_stack_kfsw_new', 0x3000, 64)]):
            with self.subTest(other=other):
                report = metrics.stack_reservations(self.config, good + other)
                self.assertIsNone(report['reserved_bytes'])
                self.assertLess(report['coverage']['numerator'], report['coverage']['denominator'])
                by_name = {row['symbol']: row for row in report['stacks']}
                self.assertEqual(by_name[self.router]['reserved_bytes'], 2112)
                self.assertTrue(any('reason' in row for row in by_name.values()))
        self.assertIsNone(metrics.stack_reservations({}, [])['reserved_bytes'])

    def test_can_receiver_array_includes_each_configured_thread(self):
        config = {'CONFIG_KFSW_CSP_CAN': 'y', 'CONFIG_CSP_CAN_RX_THREAD_NUM': '2',
                  'CONFIG_CSP_CAN_RX_THREAD_STACK_SIZE': '512'}
        objects = [('rx_stack', 0x2000, 1152)]
        report = metrics.stack_reservations(config, objects)
        self.assertEqual(report['reserved_bytes'], 1152)
        row, = report['stacks']
        self.assertEqual((row['service'], row['requested_bytes']), ('csp_can_rx', 1024))
        for key in ('CONFIG_CSP_CAN_RX_THREAD_NUM', 'CONFIG_CSP_CAN_RX_THREAD_STACK_SIZE'):
            for value in ('0', '-1', 'n', ''):
                with self.subTest(key=key, value=value):
                    report = metrics.stack_reservations({**config, key: value}, objects)
                    self.assertIsNone(report['reserved_bytes'])
                    self.assertEqual(report['stacks'][0]['reason'], 'unknown stack request')
        short = metrics.stack_reservations(config, [('rx_stack', 0x2000, 576)])
        self.assertIsNone(short['reserved_bytes'])

    def test_can_and_zmq_receiver_symbols_are_not_interchangeable(self):
        config = {'CONFIG_KFSW_CSP_ZMQ': 'y'}
        objects = [('rx_stack', 0x1000, 4096)]
        self.assertEqual(metrics.stack_reservations(config, objects)['reserved_bytes'], 4096)
        config.update(CONFIG_KFSW_CSP_CAN='y', CONFIG_CSP_CAN_RX_THREAD_NUM='1',
                      CONFIG_CSP_CAN_RX_THREAD_STACK_SIZE='512')
        for linked in (objects, objects + [('rx_stack', 0x3000, 576)]):
            report = metrics.stack_reservations(config, linked)
            self.assertIsNone(report['reserved_bytes'])
            self.assertEqual(report['coverage']['denominator'], 2)
            self.assertTrue(all(row['reason'] == 'ambiguous stack symbol'
                                for row in report['stacks']))

    def test_two_services_sharing_a_local_name_are_ambiguous(self):
        config = {'CONFIG_KFSW_TEMP_EXAMPLE_STACK_SIZE': '1536',
                  'CONFIG_KFSW_SENSOR_WORKQUEUE_STACK_SIZE': '1536'}
        report = metrics.stack_reservations(config, [('sensor_stack', 0x1000, 1536)])
        self.assertIsNone(report['reserved_bytes'])
        self.assertEqual(report['coverage']['numerator'], 0)
        self.assertEqual(report['coverage']['denominator'], 2)


if __name__ == '__main__':
    unittest.main()
