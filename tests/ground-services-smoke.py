#!/usr/bin/env python3
"""Ground operator requests over hosted PTY KISS; software evidence only."""

from pathlib import Path
import re
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent / 'hil/resources'))
from Ground import Ground


def check(pair):
    ground = pair.ground_command
    flight = pair.flight_command

    ground('param get 1 limits_interval_ms', '1:limits_interval_ms = 10000')
    ground('param set 1 limits_interval_ms 8000', '1:limits_interval_ms = 8000')
    ground('param get 1 limits_interval_ms', '1:limits_interval_ms = 8000')
    flight('param get limits_interval_ms', 'limits_interval_ms = 8000')
    print('  [ok] remote PARAM write and fresh read agree with the serving node')

    ground('param set 1 ground_wtd_timeout 8000',
           'param set: node 1 refused write (PIN-protected command)')
    flight('param get ground_wtd_timeout', 'ground_wtd_timeout = 86400')
    print('  [ok] node 19 has no PIN-protected command, so the watchdog timeout stays')

    ground('cmd 1 param_write 1234 ground_wtd_timeout 8000', 'outcome: completed')
    flight('param get ground_wtd_timeout', 'ground_wtd_timeout = 8000')
    ground('cmd 1 clock_set 1234 1900000000', 'outcome: completed')
    ground('cmd 1 param_write 9999 ground_wtd_timeout 9000', 'param_write: denied')
    flight('param get ground_wtd_timeout', 'ground_wtd_timeout = 8000')

    ground('param get 1 board_node_id', '1:board_node_id = 1')
    ground('param set 1 board_node_id 7', "set: parameter 'board_node_id' is read-only")
    ground('param get 1 board_node_id', '1:board_node_id = 1')
    print('  [ok] read-only refusal names node_id and leaves it unchanged')

    ground('param get 1 node_id', '1:node_id = 1')
    print('  [ok] the former name node_id still answers over CSP')

    refused = ground('param set 1 limits_interval_ms 50', 'param set: node 1 did not answer')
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

    flight('fbo sched add +1 19 "clock_set 1234 1900000100"', 'index=')
    listing = flight('fbo sched list', 'clock_set ****')
    assert 'clock_set 1234' not in listing
    time.sleep(1.2)
    observed = ground('csp clock', 'clock:')
    assert re.search(r'190000010[0-5]\.', observed), observed
    flight('fbo sched add +1 19 "clock_set 9999 2000000000"', 'index=')
    time.sleep(1.2)
    listing = flight('fbo sched list', 'failed')
    assert '9999' not in listing
    observed = ground('csp clock', 'clock:')
    assert '2000000000' not in observed
    print('  [ok] OBC forwarding checks the target PIN at release and masks schedule arguments')
    ground('csp clock 1 sync 1234', 'outcome: completed')




def main():
    with tempfile.TemporaryDirectory(prefix='kfsw-ground-services.') as directory:
        pair = Ground()
        try:
            pair.open_ground_pair(str(Path(directory) / 'pair'))
            check(pair)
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
