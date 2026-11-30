#!/usr/bin/env python3
"""Exercise the fixed A/B policy fixtures over the existing PTY KISS transport."""

import argparse
from contextlib import ExitStack
from pathlib import Path
import subprocess
import time

from firmware_fixture import NativeNode


class WarmNode(NativeNode):
    def __enter__(self):
        self.output.mkdir(parents=True, exist_ok=False)
        self.log = self.output / 'node.log'
        self.stream = self.log.open('w')
        self.process = subprocess.Popen(
            [str(self.executable), '--uart_stdinout', '--no-color'],
            stdin=subprocess.PIPE, stdout=self.stream, stderr=subprocess.STDOUT, text=True)
        try:
            self.wait('@WARM_READY ')
            self.device = self.wait(r'uart_2 connected to pseudotty: (\S+)')[1]
        except BaseException:
            self.__exit__(None, None, None)
            raise
        return self

    def status(self):
        match = self.command('warm status', r'WARM core=[AB] ([^\r\n]+)')
        return dict(field.split('=', 1) for field in match[1].split())


def wait_roles(a, b, active, generation):
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        left, right = a.status(), b.status()
        assert not (left['role'] == right['role'] == 'active'), (left, right)
        if (left['role'] == ('active' if active == 'A' else 'standby') and
                right['role'] == ('active' if active == 'B' else 'standby') and
                int(left['generation']) == int(right['generation']) == generation and
                left['peer_role'] == right['role'] and right['peer_role'] == left['role']):
            for status in (left, right):
                assert int(status['rx']) > 0, status
                assert status['selected'] == active, status
                assert int(status['route_errors']) == 0, status
                assert int(status['ports'], 16) == 0, status
            return left, right
        time.sleep(.05)
    raise AssertionError((left, right))


def stop_bridge(process):
    process.terminate()
    try:
        process.wait(timeout=3)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=3)


def run(build, output):
    output.mkdir(parents=True, exist_ok=False)
    with ExitStack() as stack:
        a = stack.enter_context(WarmNode(build / 'native_sim_native_64-a/zephyr/zephyr.exe',
                                         output / 'a'))
        b = stack.enter_context(WarmNode(build / 'native_sim_native_64-b/zephyr/zephyr.exe',
                                         output / 'b'))
        bridge_log = stack.enter_context((output / 'bridge.log').open('w'))
        bridge = subprocess.Popen(['socat', f'{a.device},raw,echo=0', f'{b.device},raw,echo=0'],
                                  stdout=bridge_log, stderr=subprocess.STDOUT)
        stack.callback(stop_bridge, bridge)
        a.command('warm start 1001', 'WARM start result=0')
        b.command('warm start 2001', 'WARM start result=0')
        wait_roles(a, b, 'A', 0)
        a.command('warm handoff', 'WARM handoff result=-1')
        for generation, active in ((1, 'B'), (2, 'A')):
            b.command('warm handoff', 'WARM handoff result=0')
            wait_roles(a, b, active, generation)
        assert bridge.poll() is None, (output / 'bridge.log').read_text()
        a.process.terminate()
        a.process.wait(timeout=3)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            status = b.status()
            if status['role'] == 'suspect-safe':
                break
            time.sleep(.05)
        assert status['role'] == 'suspect-safe', status
        assert int(status['reason']) == 1, status
        kicks = int(status['kicks'])
        time.sleep(9)
        status = b.status()
        assert status['role'] == 'suspect-safe', status
        assert int(status['kicks']) > kicks, status
    print('WARM RESULT: PASS native_sim heartbeat=yes handoff=A-B-A killed_peer=suspect-safe '
          'healthy_local_kicks=continued ports=none HIL=NOT_RUN')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    run(args.build.resolve(), args.output.resolve())


if __name__ == '__main__':
    main()
