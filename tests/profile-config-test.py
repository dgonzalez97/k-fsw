#!/usr/bin/env python3
"""Reject incomplete or contradictory resolved reference configurations."""

import json
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[1]
TOOL = REPO / 'tools/ci/profile-config.py'


def elf_image(counts, bits=64, order='<', edit=None, kind=2):
    """Build a linked image holding one command set per count.

    edit changes the symbol list or the memory words before they are encoded.
    """
    word, letter = bits // 8, 'I' if bits == 32 else 'Q'
    base, definition = 0x10000, 6 * word
    sets = len(counts)
    memory = [base + word * (sets + 2 * index) for index in range(sets)]
    symbols = [['command_sets', base, sets * word]]
    commands = base + word * 3 * sets
    for index, count in enumerate(counts):
        memory += [commands, count]
        symbols += [[f'set_{index}', memory[index], 2 * word],
                    [f'commands_{index}', commands, count * definition]]
        commands += count * definition
    if edit is not None:
        edit(symbols, memory)
    data = struct.pack(f'{order}{len(memory)}{letter}', *memory)
    data = data.ljust(max(commands - base, len(data)), b'\0')

    names, table = b'\0', b'\0' * (16 if bits == 32 else 24)
    for name, address, size in symbols:
        if bits == 32:
            table += struct.pack(order + 'IIIBBH', len(names), address, size, 1, 0, 1)
        else:
            table += struct.pack(order + 'IBBHQQ', len(names), 1, 0, 1, address, size)
        names += name.encode() + b'\0'
    section_names = b'\0.data\0.symtab\0.strtab\0'

    header_size, segment_size, section_size = (52, 32, 40) if bits == 32 else (64, 56, 64)
    offset = header_size + segment_size
    sections, body = [(0,) * 10], b''
    for name, type_, flags, address, content, link, entry in (
            (1, 1, 2, base, data, 0, 0), (7, 2, 0, 0, table, 3, 16 if bits == 32 else 24),
            (15, 3, 0, 0, names, 0, 0), (15, 3, 0, 0, section_names, 0, 0)):
        sections.append((name, type_, flags, address, offset + len(body), len(content),
                         link, 0, 1, entry))
        body += content
    header = (b'\x7fELF' + bytes([bits // 32, 1 if order == '<' else 2, 1]) + b'\0' * 9
              + struct.pack(f'{order}HHI3{letter}I6H', kind, 0, 1, base, header_size,
                            offset + len(body), 0, header_size, segment_size, 1,
                            section_size, len(sections), 4))
    if bits == 32:
        segment = struct.pack(order + '8I', 1, offset, base, base, len(data), len(data), 4, 1)
    else:
        segment = struct.pack(order + 'II6Q', 1, 4, offset, base, base, len(data), len(data), 1)
    return header + segment + body + b''.join(
        struct.pack(f'{order}II4{letter}II2{letter}', *section) for section in sections)


class ProfileConfig(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='kfsw-profile-config-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.config = self.root / '.config'
        self.requirements = self.root / 'profiles.json'
        self.config.write_text(
            '# Automatically generated configuration\n\n'
            'CONFIG_STORAGE=y\n'
            'CONFIG_MBEDTLS_VERSION_4_x=y\n'
            '# CONFIG_EXTRA_SERVICE is not set\n'
            'CONFIG_NODE=2\n'
            'CONFIG_BOARD_TARGET="native_sim/native/64"\n'
            'CONFIG_OFFSET=0x10000\n'
            'CONFIG_ROLE="reference \\"image\\""\n')
        self.spec = {'version': 1, 'common': {'CONFIG_STORAGE': 'y'},
                     'profiles': {'minimal-hosted': {
                         'CONFIG_EXTRA_SERVICE': 'n', 'CONFIG_NODE': '2',
                         'CONFIG_BOARD_TARGET': '"native_sim/native/64"',
                         'CONFIG_OFFSET': '0x10000',
                         'CONFIG_ROLE': '"reference \\"image\\""'}}}

    def run_check(self, *extra, raw_spec=None):
        self.requirements.write_text(json.dumps(self.spec) if raw_spec is None else raw_spec)
        return subprocess.run(
            [sys.executable, str(TOOL), str(self.config), '--profile', 'minimal-hosted',
             '--requirements', str(self.requirements), *extra],
            capture_output=True, text=True, check=False)

    def assert_failure(self, expected, **kwargs):
        result = self.run_check(**kwargs)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(expected, result.stderr)
        self.assertNotIn('PASS', result.stdout)

    def test_resolved_configuration(self):
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('PROFILE CONFIG minimal-hosted: PASS (6 checks)', result.stdout)

    def test_absent_forbidden_symbol_is_disabled(self):
        self.config.write_text(self.config.read_text().replace(
            '# CONFIG_EXTRA_SERVICE is not set\n', ''))
        self.assertEqual(self.run_check().returncode, 0)

    def test_absent_required_symbol_fails(self):
        self.config.write_text(self.config.read_text().replace('CONFIG_STORAGE=y\n', ''))
        self.assert_failure('CONFIG_STORAGE: expected y, got n')

    def test_wrong_board_target_fails(self):
        self.config.write_text(self.config.read_text().replace(
            '"native_sim/native/64"', '"nucleo_f746zg/stm32f746xx"'))
        self.assert_failure('CONFIG_BOARD_TARGET: expected "native_sim/native/64", '
                            'got "nucleo_f746zg/stm32f746xx"')

    def test_forbidden_enabled_and_wrong_values_all_reported(self):
        self.config.write_text('CONFIG_STORAGE=y\nCONFIG_EXTRA_SERVICE=y\n'
                               'CONFIG_NODE=3\nCONFIG_OFFSET=0x20000\nCONFIG_ROLE="other"\n')
        result = self.run_check()
        self.assertEqual(result.returncode, 1)
        for name in ('EXTRA_SERVICE', 'NODE', 'OFFSET', 'ROLE'):
            self.assertIn(f'CONFIG_{name}: expected', result.stderr)
        self.assertNotIn('PASS', result.stdout)

    def test_duplicate_assignment_fails(self):
        with self.config.open('a') as stream:
            stream.write('CONFIG_STORAGE=y\n')
        self.assert_failure('duplicate configuration symbol: CONFIG_STORAGE')

    def test_enabled_and_disabled_duplicate_fails(self):
        with self.config.open('a') as stream:
            stream.write('CONFIG_EXTRA_SERVICE=n\n')
        self.assert_failure('duplicate configuration symbol: CONFIG_EXTRA_SERVICE')

    def test_malformed_configuration_fails(self):
        for line in ('CONFIG_BROKEN', 'CONFIG_BAD=maybe', 'CONFIG_X="unfinished',
                     '# CONFIG_X is not sett', 'unrecognized line'):
            with self.subTest(line=line):
                self.config.write_text(line + '\n')
                self.assert_failure('invalid configuration line 1')

    def test_invalid_specification_shape_fails(self):
        for spec in ({}, {'version': True, 'common': {}, 'profiles': {}},
                     {'version': 1, 'common': {}, 'profiles': {}},
                     {'version': 1, 'common': [], 'profiles': {'minimal-hosted': {}}}):
            with self.subTest(spec=spec):
                self.spec = spec
                self.assert_failure('requirements')

    def test_invalid_symbol_and_value_fail(self):
        for settings in ({'STORAGE': 'y'}, {'CONFIG_STORAGE': True},
                         {'CONFIG_STORAGE': 'maybe'}, {'CONFIG_X': '\n'},
                         {'CONFIG_X': '"unterminated'}):
            with self.subTest(settings=settings):
                self.spec['common'] = settings
                self.assert_failure('invalid requirement')

    def test_duplicate_json_key_fails(self):
        self.assert_failure('duplicate JSON key: version',
                            raw_spec='{"version": 1, "version": 1}')

    def test_profile_cannot_override_common_requirement(self):
        self.spec['profiles']['minimal-hosted']['CONFIG_STORAGE'] = 'n'
        self.assert_failure('repeated requirement: CONFIG_STORAGE')

    def test_unknown_profile_fails(self):
        self.spec['profiles'] = {'other-hosted': {'CONFIG_OTHER': 'n'}}
        self.assert_failure('unknown profile: minimal-hosted')

    def test_unknown_specification_field_fails(self):
        self.spec['ignored'] = {'CONFIG_HIDDEN': 'y'}
        self.assert_failure('requirements')

    def test_missing_config_fails(self):
        self.config.unlink()
        self.assert_failure('No such file')

    def test_missing_requirements_fails(self):
        result = self.run_check('--requirements', str(self.root / 'missing'))
        self.assertEqual(result.returncode, 1)
        self.assertIn('No such file', result.stderr)

    def test_invalid_unselected_profile_also_fails(self):
        self.spec['profiles']['other-hosted'] = {'CONFIG_UNCHECKED': 'maybe'}
        self.assert_failure('invalid requirement')

    def enable_commands(self, capacity='4'):
        with self.config.open('a') as stream:
            stream.write('CONFIG_KFSW_COMMAND=y\n')
            if capacity is not None:
                stream.write(f'CONFIG_KFSW_COMMAND_MAX_COMMANDS={capacity}\n')

    def test_command_count_against_capacity(self):
        self.enable_commands()
        for bits in (32, 64):
            for order in '<>':
                for counts, fits in (((3,), True), ((2, 1, 1), True), ((2, 1, 2), False)):
                    with self.subTest(bits=bits, order=order, counts=counts):
                        (self.root / 'zephyr.elf').write_bytes(elf_image(counts, bits, order))
                        if fits:
                            result = self.run_check()
                            self.assertEqual(result.returncode, 0, result.stderr)
                            self.assertIn(f'{sum(counts)} of 4 commands', result.stdout)
                        else:
                            self.assert_failure('5 commands defined, '
                                                'CONFIG_KFSW_COMMAND_MAX_COMMANDS=4')

    def test_hosted_image_is_read_from_the_linked_program(self):
        self.enable_commands()
        relocatable = elf_image((1,), kind=1)
        (self.root / 'zephyr.elf').write_bytes(relocatable)
        self.assert_failure('not a linked image')
        (self.root / 'zephyr.exe').write_bytes(elf_image((5,)))
        self.assert_failure('5 commands defined')

    def test_missing_capacity_fails(self):
        self.enable_commands(capacity=None)
        (self.root / 'zephyr.elf').write_bytes(elf_image((1,)))
        self.assert_failure('CONFIG_KFSW_COMMAND_MAX_COMMANDS is missing')

    def test_unreadable_command_image_fails(self):
        self.enable_commands()
        self.assert_failure('No such file')
        image = elf_image((1,))
        for content in (b'', b'not an ELF', image[:40], image[:-100]):
            with self.subTest(size=len(content)):
                (self.root / 'zephyr.elf').write_bytes(content)
                self.assert_failure('PROFILE CONFIG: FAIL')

    def test_unsupported_command_layout_fails(self):
        self.enable_commands()

        def rename(symbols, memory):
            symbols[0][0] = 'other_sets'

        def repeat(symbols, memory):
            symbols.append(list(symbols[0]))

        def empty_array(symbols, memory):
            symbols[0][2] = 0

        def partial_pointer(symbols, memory):
            symbols[0][2] -= 1

        def unmapped_array(symbols, memory):
            symbols[0][1] = 0x90000

        def null_set(symbols, memory):
            memory[0] = 0

        def unmapped_set(symbols, memory):
            memory[0] = symbols[1][1] = 0x90000

        def larger_set(symbols, memory):
            symbols[1][2] += 8

        def no_commands(symbols, memory):
            memory[2] = 0

        def empty_set(symbols, memory):
            memory[3] = 0

        def wrong_count(symbols, memory):
            memory[3] = 5

        for edit, expected in ((rename, 'found 0'), (repeat, 'found 2'),
                               (empty_array, 'invalid size'), (partial_pointer, 'invalid size'),
                               (unmapped_array, 'not in the image'),
                               (null_set, 'no command definition set'),
                               (unmapped_set, 'not in the image'),
                               (larger_set, 'no command definition set'),
                               (no_commands, 'malformed'), (empty_set, 'malformed'),
                               (wrong_count, 'malformed')):
            with self.subTest(edit=edit.__name__):
                (self.root / 'zephyr.elf').write_bytes(elf_image((2, 1), edit=edit))
                self.assert_failure(expected)

    def test_invalid_json_fails(self):
        self.assert_failure('PROFILE CONFIG: FAIL', raw_spec='{')


class CommandTickets(unittest.TestCase):
    def test_pico_w_keeps_commands_without_tickets(self):
        # CSPRNG_NEEDED requests entropy, but this RP2040 target has no
        # driver to enable CSPRNG_ENABLED. Ticket allocation returns ENOTSUP.
        configuration = runpy.run_path(str(TOOL))['configuration']
        board = configuration(REPO / 'app/boards/rpi_pico_rp2040_w.conf')
        self.assertEqual(board.get('CONFIG_KFSW_COMMAND_CSP'), 'y')
        self.assertEqual(board.get('CONFIG_KFSW_COMMAND_RETRY'), 'n')


class AuthorityIsolation(unittest.TestCase):
    def test_node_17_is_only_trusted_by_can_bench(self):
        fragment = REPO / 'tests/hil/fwu/can-authority.conf'
        self.assertEqual(fragment.read_text().strip(),
                         'CONFIG_KFSW_AUTHORITY_ACTIVATION="shell,ground@CAN,ground@KISS,ground@ZMQ,obc@CAN,17@CAN"')
        script = (REPO / 'tests/hil/fwu/can-images.sh').read_text()
        self.assertIn('flight_conf="$flight_conf;$fixtures/can-authority.conf"', script)
        for path in (REPO / 'config/profiles').glob('*.conf'):
            self.assertNotIn('17@', path.read_text(), str(path))
        services = REPO.parent / 'kfsw-services'
        for path in services.glob('Kconfig*'):
            self.assertNotIn('17@', path.read_text(), str(path))


if __name__ == '__main__':
    unittest.main()
