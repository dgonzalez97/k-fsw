#!/usr/bin/env python3
"""Publish source metrics and bounded native_sim resource observations."""

import argparse
import hashlib
import importlib.metadata
import json
from pathlib import Path
import re
import sys

REPOS = ('k-fsw', 'kfsw-platform', 'kfsw-services', 'kfsw-comms', 'kfsw-modules')
ALLOCATORS = ('malloc', 'calloc', 'realloc', 'aligned_alloc', 'k_malloc', 'k_calloc',
              'k_realloc', 'k_heap_alloc', 'k_heap_aligned_alloc', 'sys_heap_alloc',
              'sys_heap_aligned_alloc')
# Preserve offsets and line numbers while excluding comments and literals.
NON_CODE = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.S)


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


def runtime_report(log):
    missing = 'No native_sim observation supplied'
    if log is None:
        return {'stack_margin': ratio(None, None, 'unused bytes / stack bytes', missing),
                'threads_enumerated': ratio(None, None, 'readable stacks / enumerated threads', missing),
                'threads_ran': ratio(None, None, 'threads observed running / enumerated threads', missing)}
    text = log.read_text()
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
            'log_sha256': hashlib.sha256(log.read_bytes()).hexdigest(),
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
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    try:
        report = {'schema': 1, 'source': sources_report(args.workspace),
                  'runtime': runtime_report(args.native_log)}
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
    print(f'METRICS REPORT: {args.output}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
