#!/usr/bin/env python3
"""Publish source metrics, linked stack reservations and native_sim observations."""

import argparse
from collections import Counter, defaultdict
import hashlib
import importlib.metadata
from io import BytesIO
from itertools import pairwise
import json
from pathlib import Path
import re
import runpy
import sys

REPOS = ('k-fsw', 'kfsw-platform', 'kfsw-services', 'kfsw-comms', 'kfsw-modules')
ALLOCATORS = ('malloc', 'calloc', 'realloc', 'aligned_alloc', 'k_malloc', 'k_calloc',
              'k_realloc', 'k_heap_alloc', 'k_heap_aligned_alloc', 'sys_heap_alloc',
              'sys_heap_aligned_alloc')
# Preserve offsets and line numbers while excluding comments and literals.
NON_CODE = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.S)

# Most K_THREAD_DEFINE names match the corresponding Kconfig service.
# Explicit stacks and exceptions to that convention need their actual names.
STACK_PREFIX = '_k_thread_stack_kfsw_'
STACK_NAMES = {
    'csp_liveness': STACK_PREFIX + 'liveness_thread',
    'csp_uart_codec': STACK_PREFIX + 'uart_codec_rx',
    'health_supervisor': 'health_stack',
    'limits': 'limits_stack',
    'fwu_lite': 'server_stack',
    'sensor_workqueue': 'sensor_stack',
    'temp_example': 'sensor_stack',
    'remexec_shell': 'remexec_shell_stack',
    'csp_zmq': 'rx_stack',
    'csp_can_rx': 'rx_stack',
}


def code_only(text):
    return NON_CODE.sub(lambda match: re.sub(r'[^\n]', ' ', match.group()), text)


def ratio(numerator, denominator, unit, reason=None):
    result = {'status': 'measured' if reason is None else 'not measured',
              'numerator': numerator, 'denominator': denominator, 'unit': unit}
    if reason:
        result['reason'] = reason
    return result


def source_files(workspace):
    files = []
    for name in REPOS:
        repo = workspace / name
        roots = [repo / 'app/src'] if name == 'k-fsw' else [repo]
        if not repo.is_dir():
            raise ValueError(f'missing source repository: {repo}')
        selected = []
        for root in roots:
            selected.extend(path for path in root.rglob('*')
                            if path.suffix in ('.c', '.h') and path.is_file()
                            and not {'third_party', 'tests', 'build', '.git'}
                            .intersection(path.relative_to(repo).parts))
        if not selected:
            raise ValueError(f'no source files: {repo}')
        files.extend(selected)
    return sorted(files)


def sources_report(workspace):
    files = source_files(workspace)
    allocators, threads, hashes, functions = [], [], {}, []
    try:
        import lizard
        version = importlib.metadata.version('lizard')
    except ImportError:
        lizard = None
        version = None
    calls = re.compile(r'\b(' + '|'.join(ALLOCATORS) + r')\s*\(')
    declarations = re.compile(r'\b(K_THREAD_DEFINE|K_KERNEL_THREAD_DEFINE|k_thread_create)\s*\(\s*([^,\n]+)')
    for path in files:
        name = path.relative_to(workspace).as_posix()
        raw = path.read_bytes()
        hashes[name] = hashlib.sha256(raw).hexdigest()
        text = raw.decode('utf-8')
        code = code_only(text)
        for pattern, output in ((calls, allocators), (declarations, threads)):
            for match in pattern.finditer(code):
                row = {'file': name, 'line': code.count('\n', 0, match.start()) + 1,
                       'api': match[1]}
                if output is threads:
                    row['name'] = match[2].strip()
                output.append(row)
        if lizard and path.suffix == '.c':
            analysis = lizard.analyze_file.analyze_source_code(name, text)
            functions.extend({'file': name, 'line': fn.start_line, 'name': fn.name,
                              'complexity': fn.cyclomatic_complexity}
                             for fn in analysis.function_list)
    count = len(functions)
    complexity = ratio(sum(fn['complexity'] for fn in functions), count,
                       'sum of cyclomatic complexity / C functions') if count else ratio(
                           None, None, 'sum of cyclomatic complexity / C functions',
                           'Lizard unavailable or no C functions recognized')
    return {'scope': 'First-party C/H source, all configurations; excludes tests, third_party and build. '
                     'Not preprocessed; not a linked-image or runtime allocation audit.',
            'source_sha256': hashes,
            'allocators': {**ratio(len(allocators), len(files), 'lexical allocator calls / source files'),
                           'apis': list(ALLOCATORS), 'sites': allocators},
            'thread_declarations': {**ratio(len(threads), len(files), 'thread declaration/create sites / source files'),
                                    'sites': threads},
            'complexity': {**complexity, 'tool': 'lizard', 'version': version,
                           'maximum': max((fn['complexity'] for fn in functions), default=None),
                           'functions': functions}}


def stack_requests(config):
    for key, value in config.items():
        match = re.fullmatch(r'CONFIG_KFSW_(.+)_STACK_SIZE', key)
        if match and value != 'n':
            service = match[1].lower()
            symbol = STACK_NAMES.get(service, STACK_PREFIX + service + '_thread')
            yield service, symbol, value
    if config.get('CONFIG_KFSW_REMEXEC') == 'y':
        yield 'remexec_shell', STACK_NAMES['remexec_shell'], config.get('CONFIG_SHELL_STACK_SIZE')
    if config.get('CONFIG_KFSW_CSP_CAN') == 'y':
        # libcsp allocates one stack array. The ELF size includes padding per element.
        count = config.get('CONFIG_CSP_CAN_RX_THREAD_NUM', '')
        size = config.get('CONFIG_CSP_CAN_RX_THREAD_STACK_SIZE', '')
        total = str(int(count) * int(size)) if count.isdecimal() and size.isdecimal() else None
        yield 'csp_can_rx', STACK_NAMES['csp_can_rx'], total
    if config.get('CONFIG_KFSW_CSP_ZMQ') == 'y':
        # The receiver in kfsw-comms/src/zmq.c uses a literal stack size.
        yield 'csp_zmq', STACK_NAMES['csp_zmq'], '4096'


def stack_reservations(config, objects):
    """Match configured services to linked objects, counting aliases only once."""
    requests = list(stack_requests(config))
    expected = Counter(symbol for _, symbol, _ in requests)
    found = defaultdict(set)
    for symbol, address, size in objects:
        if symbol.startswith(STACK_PREFIX) or symbol in STACK_NAMES.values():
            found[symbol].add((address, size))
    requests.extend((None, name, None) for name in found.keys() - expected.keys())
    rows, ranges = [], set()
    for service, symbol, value in sorted(requests, key=lambda request: request[1]):
        locations = found[symbol]
        requested = int(value) if value and value.isdecimal() and value != '0' else None
        row = {'service': service, 'symbol': symbol, 'requested_bytes': requested,
               'reserved_bytes': None}
        if not locations:
            row['reason'] = 'missing stack symbol'
        elif len(locations) != 1 or expected[symbol] > 1:
            row['reason'] = 'ambiguous stack symbol'
        else:
            address, size = next(iter(locations))
            row['reserved_bytes'] = size or None
            row['address'] = hex(address)
            if requested is None:
                row['reason'] = 'unknown stack request'
            elif size < requested:
                row['reason'] = 'object smaller than request'
            else:
                ranges.add((address, address + size))
        rows.append(row)
    matched = sum('reason' not in row for row in rows)
    spans = sorted(ranges)
    reason = None
    if not rows:
        reason = 'no recognized K-FSW stacks'
    elif matched != len(rows):
        reason = 'incomplete stack mapping'
    elif any(start < prev_end for (_, prev_end), (start, _) in pairwise(spans)):
        reason = 'overlapping stack objects'
    return {'scope': 'Recognized static K-FSW stack objects only. Excludes runtime usage and host stacks.',
            'coverage': ratio(matched if rows else None, len(rows) or None,
                              'matched / expected or detected stacks', None if rows else reason),
            'reserved_bytes': sum(end - start for start, end in spans) if not reason else None,
            'reason': reason, 'stacks': rows}


def allocated_objects(elf, table):
    from elftools.elf.constants import SH_FLAGS

    # Stack objects can live in noinit sections with no bytes in the file.
    required = SH_FLAGS.SHF_ALLOC | SH_FLAGS.SHF_WRITE
    allocated = {index: (section['sh_addr'], section['sh_addr'] + section['sh_size'])
                 for index, section in enumerate(elf.iter_sections())
                 if section['sh_flags'] & required == required}
    for symbol in table.iter_symbols():
        index = symbol['st_shndx']
        if symbol['st_info']['type'] != 'STT_OBJECT' or index not in allocated:
            continue
        address, size = symbol['st_value'], symbol['st_size']
        start, end = allocated[index]
        if start <= address and address + size <= end:
            yield symbol.name, address, size


class Snapshot:
    """Give the profile readers and the digest exactly the same bytes."""

    def __init__(self, path):
        self.path = path
        self.data = path.read_bytes()
        self.sha256 = hashlib.sha256(self.data).hexdigest()

    def __str__(self):
        return str(self.path)

    def read_text(self):
        return self.data.decode('utf-8')

    def open(self, mode):
        if mode != 'rb':
            raise ValueError('image snapshots are read-only binary data')
        return BytesIO(self.data)


def stack_report(image):
    """Use the same resolved configuration and ELF checks as the profile gate."""
    profile = runpy.run_path(str(Path(__file__).with_name('profile-config.py')))
    settings = Snapshot(image.with_name('.config'))
    config = profile['configuration'](settings)
    binary = Snapshot(image)
    with profile['linked_image'](binary) as (elf, table):
        reservations = stack_reservations(config, allocated_objects(elf, table))
    return {'target': config.get('CONFIG_BOARD_TARGET', '').strip('"') or None,
            'image': image.name, 'image_sha256': binary.sha256,
            'config_sha256': settings.sha256, **reservations}


def runtime_report(log):
    missing = 'No native_sim observation supplied'
    if log is None:
        return {'stack_margin': ratio(None, None, 'unused bytes / stack bytes', missing),
                'threads_enumerated': ratio(None, None, 'readable stacks / enumerated threads', missing),
                'threads_ran': ratio(None, None, 'threads observed running / enumerated threads', missing)}
    snapshot = Snapshot(log)
    text = snapshot.read_text()
    counts = re.findall(r'threads: (\d+) read, (\d+) unmeasured', text)
    margins = re.findall(r'tightest: (\d+) of (\d+) bytes on ([^\r\n]+)', text)
    if len(counts) != 1 or len(margins) != 1 or '@READY' not in text:
        raise ValueError('native log needs @READY and exactly one resmon sample')
    measured, unmeasured = map(int, counts[0])
    free, size = map(int, margins[0][:2])
    if measured == 0 or size == 0 or free > size:
        raise ValueError('invalid resmon counts or stack margin')
    return {'evidence_kind': 'hosted', 'target': 'native_sim/native/64',
            'workload': 'startup, status, resmon sample; stop at 2 simulated seconds',
            'log_sha256': snapshot.sha256,
            'stack_margin': ratio(None, None, 'unused bytes / stack bytes',
                                  'native_sim runs on host stacks; MCU stack margin not measured'),
            'simulator_stack_margin': {**ratio(free, size, 'unused bytes / stack bytes'),
                                       'thread': margins[0][2]},
            'threads_enumerated': ratio(measured, measured + unmeasured,
                                        'readable stacks / enumerated threads'),
            'threads_ran': ratio(None, measured + unmeasured,
                                 'threads observed running / enumerated threads',
                                 'resmon enumerates stacks, not thread execution; no per-thread run inventory')}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--workspace', type=Path, default=Path(__file__).resolve().parents[3])
    parser.add_argument('--native-log', type=Path)
    parser.add_argument('--stack-image', type=Path, action='append',
                        help='linked zephyr.elf or native zephyr.exe beside .config (repeatable)')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    try:
        report = {'schema': 1, 'source': sources_report(args.workspace),
                  'runtime': runtime_report(args.native_log)}
        if args.stack_image:
            report['stack_reservations'] = [stack_report(image) for image in args.stack_image]
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n')
    except (OSError, ValueError) as error:
        print(f'METRICS ERROR: {error}', file=sys.stderr)
        return 1
    for group in ('source', 'runtime'):
        for name, value in report[group].items():
            if isinstance(value, dict) and 'status' in value:
                print(f"METRICS {name}: {value['status']} "
                      f"{value['numerator']}/{value['denominator']} {value['unit']}"
                      + (f" ({value['reason']})" if 'reason' in value else ''))
    for item in report.get('stack_reservations', []):
        result = item['reason'] or f"{item['reserved_bytes']} bytes"
        print(f"METRICS stack reservations {item['target']}: {result}")
    print(f'METRICS REPORT: {args.output}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
