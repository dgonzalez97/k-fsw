#!/usr/bin/env python3
"""Check resolved Kconfig selections and command capacity for a reference image."""

import argparse
from contextlib import contextmanager
import json
from pathlib import Path
import re
import struct
import sys

SYMBOL = r'CONFIG_[A-Za-z0-9_]+'


def unique_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f'duplicate JSON key: {key}')
        result[key] = value
    return result


def valid_value(value):
    if not isinstance(value, str):
        return False
    if re.fullmatch(r'y|m|n|-?(?:0|[1-9][0-9]*)|0x[0-9a-fA-F]+', value):
        return True
    try:
        return value.startswith('"') and isinstance(json.loads(value), str)
    except ValueError:
        return False


def settings(values):
    if not isinstance(values, dict) or not values:
        raise ValueError('requirements settings must be a nonempty object')
    for name, value in values.items():
        if not re.fullmatch(SYMBOL, name) or not valid_value(value):
            raise ValueError(f'invalid requirement: {name}={value!r}')
    return values


def requirements(path, profile):
    with path.open() as source:
        spec = json.load(source, object_pairs_hook=unique_keys)
    if (not isinstance(spec, dict) or set(spec) != {'version', 'common', 'profiles'}
            or type(spec['version']) is not int or spec['version'] != 1
            or not isinstance(spec['profiles'], dict) or not spec['profiles']):
        raise ValueError('requirements need version 1, common settings and profiles')
    common = settings(spec['common'])
    for name, values in spec['profiles'].items():
        if not re.fullmatch(r'[a-z0-9]+(?:-[a-z0-9]+)*', name):
            raise ValueError(f'invalid requirements profile: {name}')
        settings(values)
        repeated = common.keys() & values.keys()
        if repeated:
            raise ValueError(f'repeated requirement: {sorted(repeated)[0]}')
    if profile not in spec['profiles']:
        raise ValueError(f'unknown profile: {profile}')
    return common | spec['profiles'][profile]


def configuration(path):
    result = {}
    for number, line in enumerate(path.read_text().splitlines(), 1):
        match = re.fullmatch(rf'({SYMBOL})=(.*)', line)
        if match is not None and valid_value(match[2]):
            name, value = match.groups()
        else:
            match = re.fullmatch(rf'# ({SYMBOL}) is not set', line)
            if match is not None:
                name, value = match[1], 'n'
            elif not line.strip() or (line.startswith('#') and not line.startswith('# CONFIG_')):
                continue
            else:
                raise ValueError(f'invalid configuration line {number}: {line}')
        if name in result:
            raise ValueError(f'duplicate configuration symbol: {name}')
        result[name] = value
    return result


@contextmanager
def linked_image(image):
    """Provide the final ELF and its symbol table while the file is open."""
    try:
        from elftools.common.exceptions import ELFError
        from elftools.elf.elffile import ELFFile
    except ImportError as error:
        raise ValueError(f'{error}; run with the workspace .venv/bin/python') from error

    try:
        with image.open('rb') as stream:
            elf = ELFFile(stream)
            if elf['e_type'] != 'ET_EXEC':
                raise ValueError(f'{image}: not a linked image')
            table = elf.get_section_by_name('.symtab')
            if table is None or table['sh_type'] != 'SHT_SYMTAB':
                raise ValueError(f'{image}: no symbol table')
            yield elf, table
    except ELFError as error:
        raise ValueError(f'{image}: invalid ELF: {error}') from error


def command_count(image):
    """Count the commands in the sets that main.c passes to kfsw_command_init()."""
    with linked_image(image) as (elf, table):
        objects = [(symbol.name, symbol['st_value'], symbol['st_size'])
                   for symbol in table.iter_symbols()
                   if symbol['st_info']['type'] == 'STT_OBJECT']
        segments = [(segment['p_vaddr'], segment.data())
                    for segment in elf.iter_segments() if segment['p_type'] == 'PT_LOAD']
        word = elf.elfclass // 8
        order = '<' if elf.little_endian else '>'

    def words(address, size):
        for start, data in segments:
            if start <= address and address + size <= start + len(data):
                return struct.unpack_from(f'{order}{size // word}{"I" if word == 4 else "Q"}',
                                          data, address - start)
        raise ValueError(f'{image}: 0x{address:x} is not in the image')

    arrays = [(address, size) for name, address, size in objects if name == 'command_sets']
    if len(arrays) != 1:
        raise ValueError(f'{image}: expected one command_sets symbol, found {len(arrays)}')
    address, size = arrays[0]
    if size == 0 or size % word:
        raise ValueError(f'{image}: command_sets has an invalid size: {size}')
    total = 0
    for pointer in words(address, size):
        # struct kfsw_command_definition_set: a pointer to the commands and their count.
        if not any(start == pointer and length == 2 * word for _, start, length in objects):
            raise ValueError(f'{image}: no command definition set at 0x{pointer:x}')
        commands, count = words(pointer, 2 * word)
        if count == 0 or not any(start == commands and length and length % count == 0
                                 for _, start, length in objects):
            raise ValueError(f'{image}: malformed command definition set at 0x{pointer:x}')
        total += count
    return total


def check_commands(config, actual):
    """Return a summary, or fail when the image defines more commands than it can register."""
    # native_sim links zephyr.exe; its zephyr.elf is relocatable and has no addresses yet.
    image = config.parent / 'zephyr.exe'
    if not image.is_file():
        image = config.parent / 'zephyr.elf'
    capacity = actual.get('CONFIG_KFSW_COMMAND_MAX_COMMANDS', '')
    if not capacity.isdecimal():
        raise ValueError('CONFIG_KFSW_COMMAND_MAX_COMMANDS is missing or not a number')
    count = command_count(image)
    if count > int(capacity):
        raise ValueError(f'{image}: {count} commands defined, '
                         f'CONFIG_KFSW_COMMAND_MAX_COMMANDS={capacity}')
    return f', {count} of {capacity} commands'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('config', type=Path,
                        help='resolved image .config, beside the linked image')
    parser.add_argument('--profile', required=True, help='exact reference profile name')
    parser.add_argument('--requirements', type=Path, default=(
        Path(__file__).resolve().parents[2] / 'tests/requirements/profiles/reference.json'))
    args = parser.parse_args()
    try:
        expected = requirements(args.requirements, args.profile)
        actual = configuration(args.config)
        mismatches = [f'{name}: expected {value}, got {actual.get(name, "n")}'
                      for name, value in expected.items() if actual.get(name, 'n') != value]
        if mismatches:
            raise ValueError('\n'.join(mismatches))
        commands = (check_commands(args.config, actual)
                    if actual.get('CONFIG_KFSW_COMMAND') == 'y' else '')
    except (OSError, UnicodeError, ValueError) as error:
        print(f'PROFILE CONFIG: FAIL {error}', file=sys.stderr)
        return 1
    print(f'PROFILE CONFIG {args.profile}: PASS ({len(expected)} checks{commands})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
