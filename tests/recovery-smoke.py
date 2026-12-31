#!/usr/bin/env python3
"""Hosted watchdog restart and corrupt LittleFS commandability over PTY KISS."""

import argparse
import hashlib
from pathlib import Path
import pickle
import re
import shutil
import sys
import time

from firmware_fixture import NativeNode

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / 'tests/hil/resources'))
from Ground import Ground


def configuration(executable):
    return dict(re.findall(r'^(CONFIG_\w+)=(.*)$',
                           (executable.parent / '.config').read_text(), re.M))


def traffic(pair):
    pair.flight_command('csp routes', '0/0 -> KISS direct')
    pair.ground_command('csp routes', '0/0 -> KISS direct')
    pair.flight_command('csp ping 19', 'CSP ping 19: success')
    pair.ground_command('csp ping 1', 'CSP ping 1: success')
    pair.flight_command('csp interfaces', 'KISS')
    pair.ground_command('csp interfaces', 'KISS')


def health(pair):
    text = pair.flight_command('health status', 'K-FSW health', timeout=1)
    text = re.sub(r'\x1b\[[0-?]*[ -/]*[@-~]', '', text).replace('\r', '')
    feeds = re.search(r'^feeds: (\d+)\s*$', text, re.M)
    assert feeds, text
    return text, int(feeds[1])


def watchdog(args):
    config = configuration(args.executable)
    for symbol in ('WATCHDOG', 'WDT_COUNTER', 'KFSW_WATCHDOG', 'KFSW_HEALTH',
                   'KERNEL_SHELL', 'THREAD_MONITOR', 'NATIVE_SIM_REBOOT',
                   'NATIVE_SIM_SLOWDOWN_TO_REAL_TIME'):
        assert config.get('CONFIG_' + symbol) == 'y', f'{symbol} is required'
    interval = int(config['CONFIG_KFSW_HEALTH_INTERVAL_MS']) / 1000
    timeout = int(config['CONFIG_KFSW_WATCHDOG_TIMEOUT_MS']) / 1000
    app_deadline = int(config['CONFIG_KFSW_APP_HEALTH_DEADLINE_MS']) / 1000
    assert 0 < 3 * interval < timeout / 2, 'No time to sample feed withdrawal'
    print(f'Watchdog timeout={timeout}s app_deadline={app_deadline}s interval={interval}s')
    pair = Ground()
    try:
        pair.open_ground_pair(args.output / 'pair', flight_executable=args.executable)
        traffic(pair)
        initial, first_feeds = health(pair)
        assert 'state: ok' in initial and 'feeding: yes' in initial, initial
        time.sleep(timeout + 2 * interval)
        quiet, quiet_feeds = health(pair)
        assert 'state: ok' in quiet and 'feeding: yes' in quiet, quiet
        assert quiet_feeds > first_feeds, (first_feeds, quiet_feeds)
        assert pair.flight.log.read_text().count('@BOOT ') == 1, 'Healthy node reset'
        traffic(pair)
        print(f'HEALTHY CONTROL: feeds {first_feeds} -> {quiet_feeds}; no reset')

        listing = pair.flight_command('kernel thread list', 'Threads:')
        threads = re.findall(r'(0x[0-9a-fA-F]+)\s+main\s', listing)
        assert len(threads) == 1, listing
        offset = len(pair.flight.log.read_text())
        stalled_at = time.monotonic()
        pair.flight_command('kernel thread suspend ' + threads[0], ' suspended', timeout=1)
        deadline = stalled_at + app_deadline + 2 * interval + 1
        while True:
            fault, fault_feeds = health(pair)
            if 'feeding: no' in fault:
                break
            assert time.monotonic() < deadline, 'Application deadline did not withdraw feeds'
            time.sleep(interval)
        pair.response_should_contain(fault, 'faulted_by: app')
        pair.response_should_contain(fault, 'state: faulted')
        time.sleep(3 * interval)
        again, again_feeds = health(pair)
        pair.response_should_contain(again, 'feeding: no')
        pair.response_should_contain(again, 'faulted_by: app')
        assert fault_feeds == again_feeds, (fault, again)
        print(f'FEED WITHDRAWAL: app overdue; feeds frozen at {fault_feeds}')

        reset_deadline = stalled_at + app_deadline + timeout + 2 * interval + 5
        pair.flight.wait(r'@BOOT ', offset, max(.01, reset_deadline - time.monotonic()))
        pair.reconnect_ground_pair(offset)
        restarted = pair.flight.log.read_text()[offset:]
        assert restarted.index('@BOOT ') < restarted.index('@READY '), restarted
        assert 'reset_cause=software' in restarted, restarted
        traffic(pair)
        pair.ground_command('param get 1 boot_reset_cause', '1:boot_reset_cause = 0x00000002')
        recovered, _ = health(pair)
        assert 'state: ok' in recovered and 'feeding: yes' in recovered, recovered
        assert pair.flight.log.read_text().count('@BOOT ') == 2, 'Expected exactly one reset'
        assert pair.ground.log.read_text().count('@BOOT ') == 1, 'Ground process restarted'
        print('WATCHDOG RECOVERY: fresh boot, CSP replies and software reset cause readable')
    finally:
        pair.close_ground_pair()


def storage_geometry(executable):
    sys.path.insert(0, str(REPO.parent / 'zephyr/scripts/dts/python-devicetree/src'))
    with (executable.parent / 'edt.pickle').open('rb') as stream:
        edt = pickle.load(stream)
    partition = edt.chosen_node('kfsw,storage-partition')
    offset, size = partition.regs[0].addr, partition.regs[0].size
    capacity = partition.parent.parent.regs[0].size
    assert (offset, size, capacity) == (0xfc000, 0x40000, 0x200000), (
        'Recovery fixture requires the reference LittleFS flash layout', offset, size, capacity)
    assert configuration(executable).get('CONFIG_KFSW_STORAGE_ZMS_DISK', 'n') == 'n', (
        'Recovery fixture requires plain LittleFS')
    return offset, size, capacity


def filesystem(args):
    offset, size, capacity = storage_geometry(args.executable)
    flash = args.output / 'flight.bin'
    with NativeNode(args.executable, args.output / 'healthy', flash) as node:
        node.command('storage info', r'(?m)^ready: yes\r?$')
        node.command('storage test', 'Storage test: PASS')
    print('HEALTHY CONTROL: LittleFS mounted and writable')
    original = flash.read_bytes()
    assert len(original) == capacity, (len(original), capacity)
    assert original[offset:offset + size] != b'\xff' * size, 'Healthy media was not written'
    corrupt = b'\x00' * size
    with flash.open('r+b') as stream:
        stream.seek(offset)
        stream.write(corrupt)
    before = flash.read_bytes()
    assert before[:offset] == original[:offset] and before[offset + size:] == original[offset + size:]
    digest = hashlib.sha256(corrupt).hexdigest()
    print(f'CORRUPTION: offset={offset:#x} size={size:#x} sha256={digest}')
    for boot in range(1, 3):
        pair = Ground()
        try:
            pair.open_ground_pair(args.output / f'degraded-{boot}',
                                  flight_executable=args.executable, flight_flash=flash,
                                  expected_services='degraded')
            traffic(pair)
            info = pair.flight_command('storage info', 'ready: no')
            assert re.search(r'(?m)^ready: no\r?$', info), info
            pair.ground_command('param get 1 board_node_id', '1:board_node_id = 1')
            pair.ground_command('param get 1 storage_mounted', '1:storage_mounted = 0')
            pair.ground_command('gndwdt feed 1', 'fed: yes')
            pair.flight_command('storage test', 'Storage test: FAIL (not ready)')
            pair.ground_command('csp ping 1', 'CSP ping 1: success')
        finally:
            pair.close_ground_pair()
        after = flash.read_bytes()[offset:offset + size]
        assert after == corrupt, f'Boot {boot} modified corrupt media'
        print(f'DEGRADED BOOT {boot}: CSP commands accepted; storage refused; sha256={digest}')
    print('FILESYSTEM RECOVERY: commandable degraded operation; corrupt media preserved across reboot')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('scenario', choices=('watchdog', 'filesystem'))
    parser.add_argument('--executable', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if not __debug__:
        parser.error('run with assertions enabled')
    args.executable = args.executable.resolve()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=False)
    try:
        for source, target in (('.config', 'image.config'), ('zephyr.dts', 'image.dts')):
            shutil.copyfile(args.executable.parent / source, args.output / target)
        print(f'IMAGE: {args.executable} sha256={hashlib.sha256(args.executable.read_bytes()).hexdigest()}')
        if args.scenario == 'watchdog':
            watchdog(args)
        else:
            filesystem(args)
    except BaseException:
        print(f'{args.scenario.upper()} RECOVERY RESULT: FAIL')
        for log in sorted(args.output.rglob('*.log')):
            print(f'--- {log.relative_to(args.output)} ---\n{log.read_text()}')
        raise
    print(f'{args.scenario.upper()} RECOVERY RESULT: PASS (software only)')


if __name__ == '__main__':
    main()
