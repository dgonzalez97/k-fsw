#!/usr/bin/env python3
"""Hosted boot markers and persistent count; no hardware reset evidence."""
import argparse
import tempfile
from pathlib import Path
from firmware_fixture import NativeNode

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--executable', required=True)
parser.add_argument('--output', type=Path, required=True)
parser.add_argument('--restart', action='store_true')
args = parser.parse_args()
if not __debug__:
    parser.error('run with assertions enabled')
# Each invocation starts from erased flash, even when Robot reuses its output directory.
args.output.mkdir(parents=True, exist_ok=True)
run = Path(tempfile.mkdtemp(prefix='run-', dir=args.output))
print(f'boot logs: {run}')
flash = run / 'flash.bin'
with NativeNode(args.executable, run / 'first', flash) as node:
    text = node.log.read_text()
    assert text.index('@BOOT ') < text.index('@READY ')
    offset = node.send('param table 32')
    node.wait('boot_revisions', offset)
    text = node.log.read_text()[offset:]
    for name in ('boot_image', 'boot_count', 'boot_reset_cause', 'boot_revisions'):
        assert name in text, text
    print('markers ordered; table 32 readable')
    if args.restart:
        count = node.parameter('boot_count')
        node.command('param save', 'Parameter snapshot save: PASS')
if args.restart:
    with NativeNode(args.executable, run / 'second', flash) as node:
        after = node.parameter('boot_count')
        assert after > count, (count, after)
        print(f'boot_count advanced: {count} -> {after}')
# Retain the console logs. Only a failed check needs its simulated flash.
flash.unlink()
print('HOSTED BOOT RESULT: PASS')
