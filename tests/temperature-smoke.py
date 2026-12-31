#!/usr/bin/env python3
"""Check the example payload command and report over the hosted KISS link."""
import argparse
from pathlib import Path
import struct
import tempfile

from firmware_fixture import NativeNode, command_v1

TEMP_CLEAR = 64
INVALID_ARGUMENT = 2


def check_report(node):
    # Invalid temperature, no sensor, threshold 80,000 milli-degrees C.
    assert node.parameter('temp_alarm_mc') == 80000
    node.command('hk collect 0', 'report 0 collected')
    node.command('hk get 0', r'(?m)^\s*800000000000013880\s*$')


def check(node):
    node.command('param set temp_alarm_mc 80000', 'temp_alarm_mc = 80000')
    node.command('hk define 0 51:0 51:16 51:24', 'report 0 defines 3 values')
    check_report(node)

    # A well-formed unsigned argument is invalid for this no-argument command.
    extra = struct.pack('>BHI', 1, 4, 1)
    status, detail = command_v1(node.device, 1, 115200, TEMP_CLEAR, 31, extra, source=19)
    assert status == INVALID_ARGUMENT, (status, detail)
    check_report(node)

    status, detail = command_v1(node.device, 1, 115200, TEMP_CLEAR, 32, source=19)
    assert (status, detail) == (0, b'samples=0 failures=0 alarms=0'), (status, detail)
    check_report(node)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--executable', required=True)
    args = parser.parse_args()
    if not __debug__:
        parser.error('run with assertions enabled')
    with tempfile.TemporaryDirectory(prefix='kfsw-temperature-') as work:
        with NativeNode(args.executable, Path(work) / 'flight') as node:
            check(node)
    print('TEMPERATURE RESULT: PASS (hosted command 64 and table 51)')


if __name__ == '__main__':
    main()
