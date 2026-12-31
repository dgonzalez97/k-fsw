#!/usr/bin/env python3
"""Ground operator requests over hosted PTY KISS; software evidence only."""

import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent / 'hil/resources'))
from Ground import Ground

REPO = Path(__file__).resolve().parents[1]


def check(pair):
    ground = pair.ground_command
    flight = pair.flight_command

    ground('param get 1 limits_interval_ms', '1:limits_interval_ms = 10000')
    ground('param set 1 limits_interval_ms 8000 1234', '1:limits_interval_ms = 8000')
    ground('param get 1 limits_interval_ms', '1:limits_interval_ms = 8000')
    flight('param get limits_interval_ms', 'limits_interval_ms = 8000')
    print('  [ok] remote PARAM write and fresh read agree with the serving node')

    for name, value, before in (('ground_wtd_timeout', 8000, 86400), ('gndwdt_enabled', 0, None),
                                ('limits_enabled', 0, 1), ('limits_interval_ms', 0, 8000)):
        ground(f'param set 1 {name} {value}',
               f'param set: {name} is protected; end the line with the pin of node 1')
        ground(f'param set 1 {name} {value} 4321',
               'param set: node 1 refused write (wrong pin)')
        ground(f'param set 1 {name} {value} 123', 'a pin has 4 digits')
        if before is not None:
            flight(f'param get {name}', f'{name} = {before}')
        ground(f'param set 1 {name} {value} 1234', f'1:{name} = {value}')
        flight(f'param get {name}', f'{name} = {value}')
    ground('param set 1 limits_enabled 1 1234', '1:limits_enabled = 1')
    ground('param set 1 limits_interval_ms 8000 1234', '1:limits_interval_ms = 8000')
    print('  [ok] node 19 writes protected parameters with the pin and not without it')

    # A pin after an ordinary write changes nothing.
    ground('param set 1 csp_packet_trace 0 1234', '1:csp_packet_trace = 0')

    assert '2030-03-17' in ground('csp clock set 1900000000', 'clock: ')
    ground('csp clock 1 sync', 'a K-FSW node needs its pin: csp clock 1 sync <pin>')
    ground('csp clock 1 sync 4321', 'clock_set: denied, wrong pin')
    before = flight('csp clock', 'clock: ')
    assert '2030-03-17' not in before, 'a refused clock write was applied'
    ground('csp clock 1 sync 1234', 'outcome: completed')
    assert '2030-03-17' in flight('csp clock', 'clock: '), 'the clock was not set'
    print('  [ok] the clock is set over CSP with the pin and not without it')

    # /limits holds no such file, so only the right pin gets as far as looking.
    ground('limits load 1 4321 absent.txt', 'limits_load: denied, wrong pin')
    ground('limits load 1 absent.txt', 'limits_load takes 2 argument(s), got 1')
    ground('limits load 1 1234 absent.txt', 'limits_load: invalid argument, no such file')
    print('  [ok] rules are loaded over CSP with the pin and not without it')

    log = flight('log history', 'Authority refused')
    assert '1234' not in log and '4321' not in log, 'a pin was logged'
    print('  [ok] refusals are logged without the pin')

    ground('param get 1 board_node_id', '1:board_node_id = 1')
    ground('param set 1 board_node_id 7', "set: parameter 'board_node_id' is read-only")
    ground('param get 1 board_node_id', '1:board_node_id = 1')
    print('  [ok] read-only refusal names node_id and leaves it unchanged')

    ground('param get 1 node_id', '1:node_id = 1')
    print('  [ok] the former name node_id still answers over CSP')

    refused = ground('param set 1 limits_interval_ms 50 1234', 'param set: node 1 refused the value')
    assert '1:limits_interval_ms = 50' not in refused, 'rejected write reported success'
    ground('csp ping 1', 'CSP ping 1: success')
    ground('param get 1 limits_interval_ms', '1:limits_interval_ms = 8000')
    flight('param get limits_interval_ms', 'limits_interval_ms = 8000')
    print('  [ok] out-of-range push refused; link usable and previous value preserved')

    ground('hk define 1 0 1:0', 'report 0 defines 1 values')
    ground('hk period 1 0 1000', 'report 0 every 1000 ms')
    deadline = time.monotonic() + 5
    while True:
        sample = flight('hk get 0', '')
        if re.search(r'seq \d+ .* 1 values .* 12 bytes', sample):
            break
        assert time.monotonic() < deadline, 'remote report 0 did not collect within 5 seconds'
        time.sleep(.2)
    ground('hk period 1 0 0', 'report 0 every 0 ms')
    sample = flight('hk get 0', '1 values')
    assert re.search(r'(?m)^\s+0001\s*$', sample), 'report 0 payload is not remote node_id=1'
    print('  [ok] remote HK definition and scheduling collect node_id=1 (flight-console readback)')

    ground('hk clear 1 0', 'report 0 cleared')
    ground('hk period 1 0 1000', 'hk_period: failed, period for report 0: -2')
    ground('csp ping 1', 'CSP ping 1: success')
    print('  [ok] absent report refused with ENOENT; the link still answers')


def check_exclusive_procedure(pair):
    ground = pair.ground_command
    flight = pair.flight_command

    def start():
        flight('fbo run exclusive-wait.txt', 'exclusive-wait.txt started')
        time.sleep(.5)
        ground('hk clear 1 0', 'refused while exclusive-wait.txt runs')

    start()
    ground('fbo stop 1 4321', 'fbo_stop: denied, wrong pin')
    ground('fbo stop 1', 'fbo_stop takes 1 argument(s), got 0')
    ground('hk clear 1 0', 'refused while exclusive-wait.txt runs')
    ground('fbo stop 1 1234', 'stopping: exclusive-wait.txt')
    time.sleep(.2)
    ground('hk clear 1 0', 'report 0 cleared')
    ground('fbo stop 1 1234', 'running: no')
    print('  [ok] a remote stop with the pin ends an exclusive procedure')

    start()
    ground('csp reboot 1 4321', 'denied, wrong pin')
    offset = pair.flight.send('version')
    ground('csp reboot 1 1234', 'rebooting in 500 ms')
    pair.flight.wait(r'@BOOT ', offset)
    pair.reconnect_ground_pair(offset)
    ground('csp ping 1', 'CSP ping 1: success')
    print('  [ok] node 1 reboots with the pin during an exclusive procedure')


def check_ftp_replacement(pair):
    ground = pair.ground_command
    remote = '/build/replace.bin'

    def upload(source):
        ground(f'ftp put 1 {source} {remote}', f'FTP put 1 {source} -> {remote}: PASS')

    def readback(source, size, copy):
        stat = ground(f'ftp stat 1 {remote}', f'FTP stat 1 {remote}')
        pair.response_should_contain(stat, f'bytes: {size}')
        ground(f'ftp get 1 {remote} {copy}', f'FTP get 1 {remote} -> {copy}: PASS')
        ground(f'ftp verify {source} {copy}', f'FTP verify {source} {copy}: PASS')

    def mismatch(first, second):
        # Hosted Picolibc reports -EILSEQ as -138. Reject open and read errors.
        ground(f'ftp verify {first} {second}', f'FTP verify {first} {second}: FAIL (-138)')

    ground('ftp generate /build/long.bin 4096', 'FTP generate /build/long.bin: PASS')
    upload('/build/long.bin')
    readback('/build/long.bin', 4096, '/build/before.bin')

    # Generated data depends only on offset. Check EOF, then fetch a different
    # 127-byte slice so truncating the old destination cannot pass as a write.
    ground('ftp generate /build/prefix.bin 127', 'FTP generate /build/prefix.bin: PASS')
    mismatch('/build/prefix.bin', '/build/before.bin')
    sliced = ground(f'ftp get 1 {remote} /build/short.bin 0 1 127',
                    f'FTP get 1 {remote} -> /build/short.bin: PASS')
    pair.response_should_contain(sliced, 'bytes: 127')
    mismatch('/build/short.bin', '/build/prefix.bin')
    upload('/build/short.bin')

    # Keep the operator and its reference files alive across the receiver reset.
    offset = pair.flight.send('reboot 1234')
    pair.flight.wait(r'@BOOT ', offset)
    pair.reconnect_ground_pair(offset)
    ground('csp ping 1', 'CSP ping 1: success')
    readback('/build/short.bin', 127, '/build/after.bin')
    print('  [ok] shorter FTP replacement survived receiver restart with exact length and bytes')


def check_routes(pair):
    ground = pair.ground_command
    flight = pair.flight_command

    def restart():
        offset = pair.flight.send('reboot 1234')
        pair.flight.wait(r'@BOOT ', offset)
        pair.reconnect_ground_pair(offset)
        ground('csp ping 1', 'CSP ping 1: success')

    def check_active(expected):
        routes = flight('csp routes', '0/0 -> KISS direct')
        active = re.search(r'\b19/(?:5|14) -> KISS direct', routes) is not None
        assert active == expected, routes

    # Stage from the ground without a PIN. The first reply only acknowledges RAM.
    candidate = '19 KISS,0/0 KISS'
    ground(f'param set 1 csp_route_table "{candidate}"', f'1:csp_route_table = "{candidate}"')
    ground('param get 1 csp_route_table', f'1:csp_route_table = "{candidate}"')
    ground('param verify 1 csp_route_table', 'snapshot: matches')
    check_active(False)
    restart()
    check_active(True)
    ground('param get 1 csp_routes_trial', '1:csp_routes_trial = 1')
    ground('csp routes keep 1 4321', 'routes_keep: denied, wrong pin')
    ground('param get 1 csp_routes_trial', '1:csp_routes_trial = 1')
    ground('csp routes keep 1 1234', 'routes kept')
    ground('param get 1 csp_routes_trial', '1:csp_routes_trial = 0')
    flight('csp routes keep 1234', 'no routes on trial')

    # Returning to the compiled default is a trial too. Let it expire.
    ground('param set 1 csp_route_table "0/0 KISS"', '1:csp_route_table = "0/0 KISS"')
    ground('param get 1 csp_route_table', '1:csp_route_table = "0/0 KISS"')
    ground('param verify 1 csp_route_table', 'snapshot: matches')
    restart()
    check_active(False)
    ground('param get 1 csp_routes_trial', '1:csp_routes_trial = 1')
    restart()
    check_active(True)
    ground('param get 1 csp_routes_trial', '1:csp_routes_trial = 0')
    ground('param get 1 csp_route_table', f'1:csp_route_table = "{candidate}"')
    ground('param verify 1 csp_route_table', 'snapshot: matches')
    print('  [ok] PIN confirmation and rollback preserved the verified route table')


def check_saved_data(pair):
    ground = pair.ground_command
    flight = pair.flight_command

    flight('param set limits_interval_ms 9000', 'limits_interval_ms = 9000')
    flight('param save', 'Parameter snapshot save: PASS')
    ground('param verify 1 limits_interval_ms', 'snapshot: matches')
    ground('param clear 1 4321', 'param_clear: denied, wrong pin')
    ground('param clear 1', 'param_clear takes 1 argument(s), got 0')
    flight('param load', 'Parameter snapshot load: PASS')
    ground('param clear 1 1234', 'snapshot: deleted')
    ground('param verify 1 limits_interval_ms', 'snapshot mismatch or unavailable')
    flight('param load', 'no saved snapshot')
    flight('param get limits_interval_ms', 'limits_interval_ms = 9000')
    print('  [ok] saved parameters are deleted with the pin, and RAM keeps its values')

    ground('ftp generate /build/keep.bin 127', 'FTP generate /build/keep.bin: PASS')
    ground('ftp put 1 /build/keep.bin /build/keep.bin', 'PASS')
    ground('storage format 1 4321', 'storage_format: denied, wrong pin')
    ground('ftp stat 1 /build/keep.bin', 'bytes: 127')
    ground('storage format 1 1234', 'storage: formatted')
    ground('ftp stat 1 /build/keep.bin', 'not found')
    ground('ftp put 1 /build/keep.bin /build/keep.bin', 'PASS')
    flight('storage test', 'Storage test: PASS')
    print('  [ok] a format with the pin empties the storage and leaves it usable')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--only', choices=('param-and-hk', 'procedure', 'ftp-replacement',
                                            'routes', 'saved-data'))
    args = parser.parse_args()
    if not __debug__:
        raise RuntimeError('Ground reply checks require Python assertions')
    with tempfile.TemporaryDirectory(prefix='kfsw-ground-services.') as directory:
        pair = Ground()
        try:
            flash = Path(directory) / 'flight.bin'
            subprocess.run([sys.executable, str(REPO / 'tools/ground/stage-file.py'),
                            '--flash', str(flash), '--offset', '0xfc000', '--size', '0x40000',
                            str(REPO / 'tests/procedures/exclusive-wait.txt'),
                            '/ftp/procedures/exclusive-wait.txt'], check=True, timeout=60)
            pair.open_ground_pair(str(Path(directory) / 'pair'), flight_flash=flash)
            if args.only in (None, 'param-and-hk'):
                check(pair)
            if args.only in (None, 'procedure'):
                check_exclusive_procedure(pair)
            if args.only in (None, 'ftp-replacement'):
                check_ftp_replacement(pair)
            if args.only in (None, 'routes'):
                check_routes(pair)
            # Last, since the format deletes the files of the other checks.
            if args.only in (None, 'saved-data'):
                check_saved_data(pair)
        except BaseException:
            print('GROUND SERVICES RESULT: FAIL')
            if hasattr(pair, 'output'):
                for log in sorted(pair.output.glob('*/node.log')):
                    print(f'--- {log.parent.name} ---\n{log.read_text()}')
            raise
        finally:
            pair.close_ground_pair()
    print('GROUND SERVICES RESULT: PASS')


if __name__ == '__main__':
    main()
