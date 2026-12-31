#!/usr/bin/env python3
"""Exercise the production FTP or FWU-lite path between two native KFSW nodes."""

import argparse
from contextlib import ExitStack
import hashlib
import json
import os
from pathlib import Path
import pickle
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import zlib

from firmware_fixture import NativeNode

REPO = Path(__file__).resolve().parents[1]
WORKSPACE = REPO.parent
LITE_OK = 0
LITE_INVALID = 1
LITE_OUTCOME_UNKNOWN = 11
INTERRUPTED_FTP_TERMINAL = (
    r'ftp put: node 16 did not answer|FTP put 16 firmware.bin: FAIL[^\r\n]*|'
    r'FTP put 16 firmware.bin: outcome-unknown; reconcile image and boot status, do not retry(?:\r?\n|$)'
)


def require(condition, message):
    if not condition:
        raise AssertionError(message)

def wait_state(node, command, state, timeout=30):
    """Ask for status until it reports the state: activation completes asynchronously."""
    deadline = time.monotonic() + timeout
    while True:
        try:
            return node.command(command, rf'state: {state}\b', timeout=2)
        except AssertionError:
            if time.monotonic() >= deadline:
                raise



def configuration(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines()
                if line.startswith('CONFIG_') and '=' in line)


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def build_nodes(work, protocol, version, env, default_ground, interrupted=False):
    station = work / 'ground-station'
    (station / 'nodes').mkdir(parents=True)
    common = '\n'.join((
        'CONFIG_KFSW_FWU=y',
        'CONFIG_KFSW_FWU_STANDARD=' + ('y' if protocol == 'ftp' else 'n'),
        'CONFIG_KFSW_FWU_MCUBOOT=n',
        'CONFIG_KFSW_FWU_SLOT_OFFSET_SECTORS=1',
        'CONFIG_KFSW_FWU_LITE=' + ('n' if protocol == 'ftp' else 'y'),
        'CONFIG_KFSW_FWU_LITE_CSP=' + ('n' if protocol == 'ftp' else 'y'),
        'CONFIG_KFSW_FWU_LITE_BLOCK_SIZE=160' if protocol == 'lite' else '',
        'CONFIG_KFSW_FWU_LITE_TIMEOUT_MS=200' if protocol == 'lite' else '',
        'CONFIG_KFSW_FWU_LITE_BLOCK_RETRIES=2' if protocol == 'lite' else '',
        'CONFIG_KFSW_FWU_LITE_RDP=n' if protocol == 'lite' else '',
    ))
    env = dict(env, KGROUND_STATION_DIR=str(station))
    for name, peer in (('kfsw-gnd-uhf', 19), ('kfsw-ops', 16)):
        config = station / 'nodes' / (name + '.env')
        shutil.copy2(REPO / 'ground-station/nodes' / config.name, config)
        settings = dict(KFSW_CSP_ROUTES=f'{peer} KISS', KFSW_CSP_VERSION=str(version))
        if name != 'kfsw-ops' or not default_ground:
            settings.update(KFSW_EXTRA_KCONFIG=common,
                            KFSW_EXTRA_OVERLAY=str(REPO / 'tests/support/fwu-native.overlay'))
        if interrupted and name == 'kfsw-gnd-uhf':
            probes = (REPO / 'tests/hil/fwu/probes.conf').read_text()
            settings['KFSW_EXTRA_KCONFIG'] += '\n' + probes + '\nCONFIG_KFSW_FWU_STREAM_BUFFER_SIZE=512'
        with config.open('a') as stream:
            for key, value in settings.items():
                stream.write(f'{key}={shlex.quote(value)}\n')
        with (work / (name + '-build.log')).open('w') as log:
            result = subprocess.run([str(REPO / 'tools/k-ground'), 'build', name],
                                    env=env, stdout=log, stderr=subprocess.STDOUT)
        require(result.returncode == 0, f'{name} build failed; see {log.name}')
    suffix = '-csp1' if version == 1 else ''
    root = Path(env['KGROUND_BUILD_ROOT'])
    paths = [root / f'{name}-node-{node}{suffix}' for name, node in
             (('kfsw-gnd-uhf', 16), ('kfsw-ops', 19))]
    for index, path in enumerate(paths):
        snapshot = work / (path.name + '.config')
        shutil.copy2(path / 'zephyr/.config', snapshot)
        config = configuration(snapshot)
        require(config.get(f'CONFIG_KFSW_CSP_VERSION_{version}') == 'y', 'Wrong CSP version')
        standard = protocol == 'ftp' or (default_ground and index == 1)
        require(config.get('CONFIG_KFSW_FWU_STANDARD', 'n') == ('y' if standard else 'n'),
                'Wrong standard updater composition')
        require(config.get('CONFIG_KFSW_FWU_LITE', 'n') == ('y' if protocol == 'lite' else 'n'),
                'Wrong lite updater composition')
        if interrupted:
            require(config.get('CONFIG_KFSW_HIL_PROBES', 'n') == ('y' if index == 0 else 'n'),
                    'Only the interruption receiver may enable probes')
            require(config.get('CONFIG_KFSW_FWU_MCUBOOT', 'n') == 'n', 'Hosted MCUboot enabled')
            if index == 0:
                require(config.get('CONFIG_KFSW_FWU_STREAM_BUFFER_SIZE') == '512',
                        'Checkpoint requires a 512-byte stream buffer')
        if default_ground and index == 1:
            for symbol in ('KFSW_FWU_LITE_CSP', 'KFSW_FWU_LITE_HOST_FILES'):
                require(config.get('CONFIG_' + symbol) == 'y', f'Default ground lacks {symbol}')
    return paths


def flash_geometry(build):
    sys.path.insert(0, str(WORKSPACE / 'zephyr/scripts/dts/python-devicetree/src'))
    with (build / 'zephyr/edt.pickle').open('rb') as stream:
        edt = pickle.load(stream)
    partition = edt.chosen_node('kfsw,fwu-partition')
    device = partition.parent.parent
    config = configuration(build / 'zephyr/.config')
    sector = device.props['erase-block-size'].val
    start = partition.regs[0].addr
    end = start + partition.regs[0].size
    offset = start + sector * int(config['CONFIG_KFSW_FWU_SLOT_OFFSET_SECTORS'])
    excluded = [(start, end)]
    for chosen in ('kfsw,boot-budget-partition', 'kfsw,storage-partition'):
        node = edt.chosen_node(chosen)
        excluded.append((node.regs[0].addr, node.regs[0].addr + node.regs[0].size))
    guards = []
    cursor = 0
    for left, right in sorted(excluded):
        require(left >= cursor, 'Overlapping flash partitions')
        if left > cursor:
            guards.append((cursor, left))
        cursor = right
    size = device.regs[0].size
    if cursor < size:
        guards.append((cursor, size))
    require(cursor <= size and start < offset < end, 'Invalid flash geometry')
    return dict(start=start, end=end, offset=offset, sector=sector, size=size, guards=guards)


def check_flash(build, flash, image):
    offset = flash_geometry(build)['offset']
    actual = flash.read_bytes()[offset:offset + len(image)]
    require(actual == image, 'Target slot differs from the source artifact')
    require(zlib.crc32(actual) == zlib.crc32(image), 'Stored CRC32 mismatch')
    digest = hashlib.sha256(actual).hexdigest()
    require(digest == hashlib.sha256(image).hexdigest(), 'Stored SHA-256 mismatch')
    return digest


def seed_flash(flash, geometry):
    data = bytearray(b'\xff' * geometry['size'])
    for left, right in [*geometry['guards'], (geometry['start'], geometry['end'])]:
        data[left:right] = bytes((index * 31 + 7) % 255 for index in range(left, right))
    flash.write_bytes(data)
    return bytes(data)


def compare_flash(flash, baseline, geometry, expected, work, phase):
    actual = flash.read_bytes()
    (work / f'flash-{phase}.bin').write_bytes(actual)
    require(len(actual) == geometry['size'], 'Flash size changed')
    for left, right in geometry['guards']:
        require(actual[left:right] == baseline[left:right],
                f'{phase}: guard changed at {left:#x}..{right:#x}')
    slot = actual[geometry['start']:geometry['end']]
    require(slot == expected, f'{phase}: secondary slot differs from checkpoint expectation')
    return dict(slot_sha256=hashlib.sha256(slot).hexdigest(), guards_unchanged=True)


def lite_status(target):
    snapshot = target.command('fwu_lite status', r'state: \w+\r?\n[\s\S]*?# ')[0]
    return dict(re.findall(r'^(\w+): ([^\r\n]+)\r?$', snapshot, re.MULTILINE))


def check_lite_precondition(status, image, interruption=None):
    expected = dict(state='idle', transfer_id='0', generation='0', total_size='0',
                    received='0', committed='0', expected_crc32='00000000',
                    actual_crc32='00000000', swap_scheduled='no')
    if status == expected:
        return
    require(interruption is not None and interruption['checkpoint'] in ('erase-1', 'erase-80'),
            f'Unexpected lite recovery state: {status}')
    expected.update(state='receiving', transfer_id=str(interruption['begin_transfer_id']),
                    generation='1', total_size=str(len(image)),
                    expected_crc32=f'{zlib.crc32(image) & 0xffffffff:08x}',
                    sha256=hashlib.sha256(image).hexdigest())
    require(status == expected, f'Replayed BEGIN differs from the interrupted candidate: {status}')


def check_lite_blocks(observed, status, size):
    require(all(re.fullmatch(r'[1-9]\d*', status[field]) for field in ('transfer_id', 'generation')),
            'Completed lite session has no valid identity')
    handle = f'{status["transfer_id"]}:{status["generation"]}'
    expected = [[offset, min(160, size - offset)] for offset in range(0, size, 160)]
    require(sorted(observed['sessions'].get(handle, [])) == expected,
            f'Bridge did not observe the exact image blocks for completed lite session {handle}')
    return handle


def check_lite_controls(observed, receiving, completed, unknown):
    """Prove the receiver refused the first activation and the client never retried either."""
    handle = (int(completed['transfer_id']), int(completed['generation']))
    require(handle == (int(receiving['transfer_id']), int(receiving['generation'])),
            'Lite session changed between premature activation and completion')
    trace = [event for event in observed['control_trace'] if event['opcode'] in ('START_FLASHING', 'VERIFY')]
    attempts = [index for index, event in enumerate(trace)
                if event['opcode'] == 'START_FLASHING' and event['direction'] == 'request']
    require(observed['activation_requests'] == 2 and len(attempts) == 2,
            'Expected exactly two observed activation requests, one before and one after VERIFY')
    first, last = attempts
    require(first == 0 and last > 1, 'Expected premature activation and refusal before VERIFY')

    def sent(event):
        return (event['direction'] == 'request' and event['status'] == LITE_OK and not event['dropped_bytes']
                and (event['transfer_id'], event['generation']) == handle)

    def matches(request, reply):
        fields = ('opcode', 'client_port', 'request_id', 'transfer_id', 'generation')
        return reply['direction'] == 'reply' and all(request[key] == reply[key] for key in fields)

    early, refusal, final = trace[first], trace[first + 1], trace[last]
    require(sent(early) and sent(final) and early['request_id'] != final['request_id'],
            'Activation requests must reach the same lite session with distinct request IDs')
    require(matches(early, refusal) and refusal['status'] == LITE_INVALID and not refusal['dropped_bytes'],
            'No matching INVALID reply to premature activation')
    # VERIFY may be retried on loss. Require a delivered pair after the refusal.
    verify = trace[first + 2:last]
    require(all(event['opcode'] == 'VERIFY' for event in verify)
            and any(sent(request) and matches(request, reply) and reply['status'] == LITE_OK
                    and not reply['dropped_bytes'] for index, request in enumerate(verify)
                    for reply in verify[index + 1:]), 'Missing successful VERIFY between activations')
    replies = trace[last + 1:]
    if unknown and not replies:
        return  # The caller reconciles against the ready receiver and flash readback.
    require(len(replies) == 1 and matches(final, replies[0]), 'Missing or mismatched final activation reply')
    reply = replies[0]
    if unknown:
        require(reply['status'] in (LITE_OK, LITE_OUTCOME_UNKNOWN), 'Unexpected final activation refusal')
    else:
        require(reply['status'] == LITE_OK and not reply['dropped_bytes'], 'No delivered activation success')


def completed_ftp_request(source, size):
    status = source.command('ftp status client',
                            r'FTP client request (\d+): (\w+) bytes (\d+)/(\d+) '
                            r'rate \d+ B/s last_error (-?\d+)\r?\n')
    require(status is not None, 'FTP client completion status missing')
    request_id, state, done, total, error = status.groups()
    require(0 < int(request_id) <= 0xffffffff and state == 'idle'
            and int(done) == int(total) == size and int(error) == 0,
            f'FTP client did not complete the image: {status[0]}')
    return int(request_id)


def reconnection_ping(source):
    for attempt in range(1, 4):
        result = source.command('csp ping 16',
                                r'CSP ping 16: success|csp ping: node 16 did not answer')[0]
        if result == 'CSP ping 16: success':
            return attempt
    raise AssertionError('Target did not recover after three post-reconnection ping transactions')


def check_ftp_blocks(observed, request_id, size):
    require(type(request_id) is int and 0 < request_id <= 0xffffffff,
            'Completed FTP request has no valid identity')
    handle = str(request_id)
    request = observed['requests'].get(handle)
    require(request is not None, f'Bridge did not observe completed FTP request {handle}')
    expected = [[offset, min(192, size - offset)] for offset in range(0, size, 192)]
    require(isinstance(request['blocks'], list) and all(
        isinstance(block, list) and len(block) == 2 and all(type(value) is int for value in block)
        for block in request['blocks']), f'FTP request {handle} has malformed block observations')
    require(request['malformed'] == 0 and sorted(request['blocks']) == expected,
            f'Bridge did not observe the exact image blocks for completed FTP request {handle}')
    require(request['paths'] == ['firmware.bin'] and len(request['metadata']) == 1,
            f'FTP request {handle} has missing or conflicting candidate metadata')
    metadata = request['metadata'][0]
    require((metadata['source'], metadata['destination'], metadata['dport'], metadata['total_size'])
            == (19, 16, 9, size), f'FTP request {handle} is not the candidate upload')
    return handle


def interrupt_upload(source, target, protocol, path, boundary, geometry, baseline, work, bridge):
    operation, count = boundary.split('-')
    count = int(count)
    expected_offset = count * geometry['sector'] if operation == 'erase' else count
    require(expected_offset < geometry['end'] - geometry['start'], 'Unreachable checkpoint')
    if protocol == 'lite':
        # This case needs a flash reset, even under host scheduling delays.
        # The lossy/contact cases separately exercise 200 ms block timeouts.
        source.command('param set fwu_lite_timeout_ms 2000', r'fwu_lite_timeout_ms = 2000\b')
    target.command(f'hil cut {operation} {count}', rf'Reset armed: {operation} after {count}\b')
    target_offset = len(target.log.read_text())
    command = ('ftp put 16 /build/image.bin firmware.bin 1234' if protocol == 'ftp'
               else f'fwu_lite send 16 {path}')
    sender_offset = source.send(command)

    def stopped_before_cut():
        result = re.search(r'Upload (?:stopped|complete)[^\r\n]*', source.log.read_text()[sender_offset:])
        if result:
            return f'Lite sender finished before reset at {boundary}: {result[0]}'

    marker = target.wait(r'@HIL_CUT (erase|write) offset=(\d+)\r?\n', target_offset, timeout=600,
                         abort=stopped_before_cut if protocol == 'lite' else None)
    stop(bridge)
    require(marker[1] == operation and int(marker[2]) == expected_offset, 'Wrong reset checkpoint')
    restart_offset = target_offset + marker.end()
    target.wait(r'native_sim_reboot: Restarting process\.', restart_offset)
    target.wait(r'@READY ', restart_offset, timeout=60)
    target.wait(r'@SERVICES ok failures=0', restart_offset, timeout=60)
    target.device = target.wait(r'uart_1 connected to pseudotty: (\S+)', restart_offset)[1]
    terminal = (INTERRUPTED_FTP_TERMINAL if protocol == 'ftp'
                else r'Upload stopped[^\r\n]*')
    sender = source.wait(terminal, sender_offset, timeout=600)[0]
    source.command('param get board_node_id', r'board_node_id = 19\b')
    if protocol == 'lite':
        idle = lite_status(target)
        check_lite_precondition(idle, path.read_bytes())
    else:
        idle = target.command('fwu status',
                              r'state: idle\r?\n[\s\S]*?received: 0\r?\n[\s\S]*?swap_scheduled: no')[0]
    slot = bytearray(baseline[geometry['start']:geometry['end']])
    if operation == 'erase':
        slot[:expected_offset] = b'\xff' * expected_offset
    else:
        slot[:] = b'\xff' * len(slot)
        offset = geometry['offset'] - geometry['start']
        slot[offset:offset + count] = path.read_bytes()[:count]
    comparisons = compare_flash(target.flash, baseline, geometry, slot, work, 'interrupted')
    result = dict(checkpoint=boundary, marker=marker[0].strip(), sender=sender,
                  restart_log_offset=restart_offset, idle_status=idle, **comparisons)
    if protocol == 'lite':
        begins = json.loads((work / 'stats.json').read_text())['begins']
        require(len(begins) == 1 and begins[0] > 0, 'Interrupted lite BEGIN identity missing or ambiguous')
        result['begin_transfer_id'] = begins[0]
    (work / 'interruption.json').write_text(json.dumps(result, indent=2) + '\n')
    return result


def remote_parameter(node, field, value):
    pattern = rf'16:{field} = {re.escape(value)}(?:\r?\n|$)'
    for attempt in range(3):
        try:
            match = node.command(f'param get 16 {field}', pattern, timeout=5)
            print(match[0].strip())
            return
        except AssertionError:
            if attempt == 2:
                raise


def check_lite_refusal(source, target):
    """A lost status lookup never tested the activation guard."""
    before = lite_status(target)
    require(before.get('state') == 'receiving' and before.get('swap_scheduled') == 'no',
            'Unexpected state before premature activation')
    result = source.command('fwu_lite flash 16 1234',
                            r'(?:Could not resolve|Image activation|Node 16 activation)[^\r\n]*\r?\n')
    require(result[0].strip() == 'Image activation failed (-22)',
            f'No definite refusal of premature activation: {result[0].strip()}')
    require(lite_status(target) == before, 'Premature activation changed the lite session')
    return before


def lite_transfer(source, target, path, size, contacts, interruption=None, *, lossy=False):
    missing = path.parent / 'missing-image.bin'
    require(not missing.exists(), 'Missing-file fixture already exists')
    before_probe = lite_status(target)
    check_lite_precondition(before_probe, path.read_bytes(), interruption)
    source.command(f'fwu_lite send 16 {missing}', r'Upload stopped \(-2\)')
    require(lite_status(target) == before_probe, 'Missing-file probe changed the lite session')
    if interruption is not None:
        interruption['reconnected_status'] = before_probe
    progress = []
    for _ in range(16):
        result = source.command(f'fwu_lite send 16 {path}',
                                r'Upload (?:complete|stopped)[^\r\n]*', timeout=90)[0]
        state = target.command('fwu_lite status',
                               r'state: (\w+)[\s\S]*?received: (\d+)[\s\S]*?committed: (\d+)')
        accepted = int(state[2])
        require(not progress or accepted >= progress[-1], 'Resume lost accepted bytes')
        progress.append(accepted)
        if result.startswith('Upload complete'):
            break
        time.sleep(2.1 if contacts else .25)
    else:
        raise AssertionError('Upload did not finish within the bounded contact attempts')
    require(state[1] == 'receiving' and accepted == size, 'Upload implicitly verified or activated')
    if lossy or contacts:
        # Keep the 200 ms upload budget through the last block. Controls use
        # new connections and must outlast the receiver's 200 ms idle wait.
        source.command('param set fwu_lite_timeout_ms 2000', r'fwu_lite_timeout_ms = 2000\b')
    receiving = check_lite_refusal(source, target)
    source.command('fwu_lite validate 16', r'Stored image verified; activation not requested', timeout=30)
    target.command('fwu_lite status', r'state: verified')
    activation = source.command(
        'fwu_lite flash 16 1234',
        r'Node 16 activation accepted; swap scheduled: no|Image activation outcome-unknown',
        timeout=30)
    wait_state(target, 'fwu_lite status', 'ready')
    if contacts:
        require(any(0 < accepted < size for accepted in progress), 'No partial contact was observed')
        require(len(progress) >= 3, 'Fewer than three contacts exercised')
    return progress, receiving, activation[0].startswith('Image activation outcome-unknown')


def start_bridge(stack, work, command, ready, name):
    ready.unlink(missing_ok=True)
    log = stack.enter_context((work / (name + '.log')).open('w'))
    bridge = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
    stack.callback(stop, bridge)
    deadline = time.monotonic() + 10
    while not ready.exists() and bridge.poll() is None and time.monotonic() < deadline:
        time.sleep(.02)
    require(ready.exists() and bridge.poll() is None, 'Bridge failed to start')
    return bridge


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--protocol', choices=('lite', 'ftp'), required=True)
    parser.add_argument('--interrupt', choices=('erase-1', 'erase-80', 'write-512', 'write-65536'))
    parser.add_argument('--build-only', action='store_true')
    parser.add_argument('--lossy', action='store_true')
    parser.add_argument('--contacts', action='store_true')
    args = parser.parse_args()
    require(not args.interrupt or not (args.lossy or args.contacts),
            'Flash checkpoints use an uninterrupted recovery link')
    require(not args.contacts or args.protocol == 'lite', 'Contact resume belongs to lite')
    version = int(os.environ.get('KFSW_CSP_VERSION', '2'))
    require(version in (1, 2), 'Unsupported CSP version')
    env = dict(os.environ)
    root = Path(env.get('KGROUND_BUILD_ROOT',
                str(Path(env.get('KFSW_OUTPUT_ROOT', WORKSPACE / 'build')) / 'k-ground-fwu')))
    if args.interrupt:
        root /= f'interrupted-{args.protocol}-csp{version}'
    root.mkdir(parents=True, exist_ok=True)
    env['KGROUND_BUILD_ROOT'] = str(root)
    work = Path(tempfile.mkdtemp(prefix=f'{args.protocol}-csp{version}-', dir=root))
    label = 'K-GROUND FWU-' + args.protocol.upper()
    print(f'{label}: evidence {work}', flush=True)
    started = time.monotonic()
    try:
        with ExitStack() as stack:
            supplied = os.environ.get('KFSW_FWU_TEST_IMAGE')
            require(not (supplied and args.interrupt), 'Interruption cases require the deterministic candidate')
            if supplied:
                path = Path(supplied).resolve(strict=True)
            else:
                fd, name = tempfile.mkstemp(prefix='.fwu-test-', suffix='.bin', dir=REPO)
                os.close(fd)
                path = Path(name)
                path.write_bytes(bytes((index * 17 + 3) & 255 for index in range(131089 if args.interrupt else 20017)))
                stack.callback(path.unlink)
            image = path.read_bytes()
            require(bool(image), 'Empty test artifact')
            crc = f'{zlib.crc32(image) & 0xffffffff:08x}'
            default_ground = args.protocol == 'lite' and not (args.lossy or args.contacts or args.interrupt)
            target_build, source_build = build_nodes(work, args.protocol, version, env,
                                                    default_ground, bool(args.interrupt))
            artifacts = {'candidate': dict(bytes=len(image), crc32=crc, sha256=hashlib.sha256(image).hexdigest())}
            for name, build in (('target', target_build), ('source', source_build)):
                artifacts[name] = {file: hashlib.sha256((build / 'zephyr' / file).read_bytes()).hexdigest()
                                   for file in ('zephyr.exe', '.config', 'zephyr.dts')}
            if args.interrupt:
                geometry = flash_geometry(target_build)
                require(geometry['offset'] + len(image) <= geometry['end'] - geometry['sector'],
                        'Candidate exceeds usable slot')
                artifacts['geometry'] = geometry
                artifacts['fixture_sha256'] = {
                    name: hashlib.sha256((REPO / name).read_bytes()).hexdigest()
                    for name in ('tests/fwu-smoke.py', 'tests/firmware_fixture.py',
                                 'tests/hil/fwu/probes.c', 'tests/hil/fwu/probes.conf',
                                 'tests/support/fwu-link.py', 'tests/support/lossy-link.py')}
                artifacts['dependency_sha256'] = {
                    str(path.relative_to(WORKSPACE)): hashlib.sha256(path.read_bytes()).hexdigest()
                    for directory in ('kfsw-comms/src', 'kfsw-comms/include',
                                      'kfsw-comms/third_party/libcsp/src',
                                      'kfsw-comms/third_party/libcsp/include',
                                      'kfsw-comms/third_party/libcsp/zephyr')
                    for path in sorted((WORKSPACE / directory).rglob('*')) if path.is_file()}
            (work / 'artifacts.json').write_text(json.dumps(artifacts, indent=2) + '\n')
            shutil.copy2(path, work / 'candidate.bin')
            if args.build_only:
                print(f'{label} BUILD: PASS (runtime NOT RUN)')
                return 0
            source_flash = work / 'source-flash.bin'
            if args.protocol == 'ftp':
                subprocess.run([sys.executable, str(REPO / 'tools/ground/stage-file.py'),
                                '--flash', str(source_flash), '--offset', '0xfc000',
                                '--size', '0x200000', '--flash-size', '0x400000',
                                str(path), '/ftp/build/image.bin'], check=True)
            target_flash = work / 'target-flash.bin'
            if args.interrupt:
                baseline = seed_flash(target_flash, geometry)
                (work / 'flash-baseline.bin').write_bytes(baseline)
            target = stack.enter_context(NativeNode(target_build / 'zephyr/zephyr.exe',
                                                   work / 'target', flash=target_flash))
            source = stack.enter_context(NativeNode(source_build / 'zephyr/zephyr.exe',
                                                   work / 'source', flash=source_flash))
            stats = work / 'stats.json'
            ready = work / 'bridge.ready'
            if args.protocol == 'lite':
                command = [sys.executable, str(REPO / 'tests/support/fwu-link.py'),
                           '--left', target.device, '--right', source.device,
                           '--stats', str(stats), '--ready-file', str(ready),
                           '--csp-version', str(version)]
                if args.lossy:
                    command.append('--lossy')
                if args.contacts:
                    command.append('--contacts')
            else:
                command = [sys.executable, str(REPO / 'tests/support/lossy-link.py'),
                           '--left', target.device, '--right', source.device,
                           '--drop-every', '3000' if args.lossy else '1000000000',
                           '--drop-bytes', '32', '--ftp-stats', str(stats),
                           '--ready-file', str(ready), '--csp-version', str(version)]
            bridge = start_bridge(stack, work, command, ready, 'bridge')
            interruption = None
            if args.interrupt:
                source.command('csp ping 16', r'CSP ping 16: success')
                interruption = interrupt_upload(source, target, args.protocol, path, args.interrupt,
                                                geometry, baseline, work, bridge)
                command[command.index('--left') + 1] = target.device
                stats = work / 'recovery-stats.json'
                stats_option = '--stats' if args.protocol == 'lite' else '--ftp-stats'
                command[command.index(stats_option) + 1] = str(stats)
                if args.protocol == 'ftp':
                    command.append('--replay-pending')
                bridge = start_bridge(stack, work, command, ready, 'recovery-bridge')
            if interruption is not None:
                interruption['recovery_ping_attempts'] = reconnection_ping(source)
            else:
                source.command('csp ping 16', r'CSP ping 16: success')
            completed_lite = None
            completed_ftp = None
            if args.protocol == 'lite':
                progress, receiving, unknown = lite_transfer(
                    source, target, path, len(image), args.contacts, interruption, lossy=args.lossy)
                completed_lite = lite_status(target)
                require(completed_lite['state'] == 'ready' and completed_lite['swap_scheduled'] == 'no',
                        'Completed lite session is not ready without a swap')
                remote_parameter(source, 'fwu_started', '1')
                remote_parameter(source, 'fwu_completed', '1')
                source.command('ftp generate /build/probe.bin 32', r'crc32: [0-9a-f]{8}')
                source.command('ftp put 16 /build/probe.bin firmware.bin',
                               r'FTP put 16 /build/probe.bin -> firmware.bin: PASS')
                source.command('ftp get 16 firmware.bin /build/probe-copy.bin',
                               r'FTP get 16 .*: PASS')
                source.command('ftp verify /build/probe.bin /build/probe-copy.bin',
                               r'FTP verify .*: PASS')
                target.command('fwu_lite status', r'state: ready')
            else:
                progress = []
                # Node 19 is on no list; the PIN of node 16 decides.
                for refused in ('', ' 4321'):
                    source.command('ftp put 16 /build/image.bin firmware.bin' + refused,
                                   r'FTP put 16 firmware.bin: pin missing or wrong')
                target.command('fwu status', r'state: idle')
                source.command('ftp put 16 /build/image.bin firmware.bin 1234',
                               r'FTP put 16 /build/image.bin -> firmware.bin: PASS', timeout=600)
                completed_ftp = completed_ftp_request(source, len(image))
                target.command('fwu status', r'state: ready')
                target.command('ftp stat firmware.bin', r'not found')
            recovery_comparison = None
            if args.interrupt:
                status_command = 'fwu status' if args.protocol == 'ftp' else 'fwu_lite status'
                target.command(status_command, r'state: ready[\s\S]*?swap_scheduled: no')
                slot = bytearray(b'\xff' * (geometry['end'] - geometry['start']))
                offset = geometry['offset'] - geometry['start']
                slot[offset:offset + len(image)] = image
                recovery_comparison = compare_flash(target.flash, baseline, geometry, slot, work, 'recovered')
            received_sha = check_flash(target_build, target.flash, image)
            remote_parameter(source, 'fwu_received', str(len(image)))
            remote_parameter(source, 'fwu_actual_crc', '0x' + crc)
            remote_parameter(source, 'fwu_expected_crc', '0x' + crc)
            observed = json.loads(stats.read_text())
            recovery_session = None
            if args.protocol == 'lite':
                recovery_session = check_lite_blocks(observed, completed_lite, len(image))
                check_lite_controls(observed, receiving, completed_lite, unknown)
            else:
                recovery_session = check_ftp_blocks(observed, completed_ftp, len(image))
                require(observed['requests'][recovery_session]['metadata'][0]['crc32'] == int(crc, 16),
                        'Completed FTP request CRC32 differs from the candidate')
            if args.lossy:
                require(observed['resent'] > 0 and observed['dropped'] > 0, 'Loss did not cause retry')
                if args.protocol == 'lite':
                    require(observed['begin_reply_dropped'] == observed['tail_reply_dropped'] == 1,
                            'BEGIN or final-block acknowledgement loss was not exercised')
            if args.contacts:
                require(observed['contacts'] == 3, 'Three interrupted contacts were not exercised')
            result = dict(protocol=args.protocol, csp_version=version, default_ground=default_ground,
                          bytes=len(image), crc32=crc,
                          sha256=received_sha, progress=progress, interruption=interruption,
                          recovery_comparison=recovery_comparison, recovery_session=recovery_session,
                          completed_request_id=completed_ftp,
                          elapsed_s=time.monotonic() - started, **observed)
            (work / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
            if args.interrupt:
                print(f'HOSTED INTERRUPTION: PASS protocol={args.protocol} checkpoint={args.interrupt} '
                      f'bytes={len(image)} swap_scheduled=no')
            loss = ' lossy=yes' if args.lossy else ''
            print(f'{label} RESULT: PASS crc32={crc} bytes={len(image)} '
                  f'blocks={observed["blocks"]}{loss} resent={observed["resent"]}')
        return 0
    except Exception as error:
        print(f'{label} RESULT: FAIL {error}\nEvidence: {work}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
