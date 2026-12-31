#!/usr/bin/env python3
"""Inject acknowledgement loss and short contacts between native KISS nodes."""

import argparse
import json
import os
from pathlib import Path
import selectors
import sys
import time


CONTROL_OPS = {1: 'BEGIN', 3: 'STATUS', 4: 'VERIFY', 5: 'START_FLASHING', 6: 'ABORT', 7: 'GOLDEN'}
CONTROL_TRACE_LIMIT = 32


def observe_control(stats, header, payload, elapsed_ms, encoded_bytes, dropped_bytes):
    """Keep recent FWU control headers, including retries. Never record the PIN or body."""
    if len(payload) < 28 or payload[0] != 1 or payload[2] not in CONTROL_OPS:
        return
    route = (header['source'], header['destination'])
    if payload[1] == 0 and route == (19, 16) and header['dport'] == 13:
        direction, port = 'request', header['sport']
    elif payload[1] == 1 and route == (16, 19) and header['sport'] == 13:
        direction, port = 'reply', header['dport']
    else:
        return
    if direction == 'request' and CONTROL_OPS[payload[2]] == 'START_FLASHING':
        # Count even dropped retries and requests evicted from the bounded trace.
        stats['activation_requests'] += 1
    trace = stats['control_trace']
    if len(trace) == CONTROL_TRACE_LIMIT:
        trace.pop(0)
        stats['control_trace_omitted'] += 1
    trace.append(dict(elapsed_ms=elapsed_ms, direction=direction, client_port=port,
                      opcode=CONTROL_OPS[payload[2]], status=payload[3],
                      request_id=int.from_bytes(payload[4:8], 'big'),
                      transfer_id=int.from_bytes(payload[8:12], 'big'),
                      generation=int.from_bytes(payload[12:16], 'big'),
                      encoded_bytes=encoded_bytes, dropped_bytes=dropped_bytes))


def observe_request(stats, blocks, payload):
    transfer = int.from_bytes(payload[8:12], 'big')
    if payload[2] == 1:
        if transfer not in stats['begins']:
            stats['begins'].append(transfer)
        return False
    if payload[2] != 2:
        return False
    generation = int.from_bytes(payload[12:16], 'big')
    offset = int.from_bytes(payload[16:20], 'big')
    length = int.from_bytes(payload[24:26], 'big')
    session = stats['sessions'].setdefault(f'{transfer}:{generation}', [])
    observation = [offset, length]
    if observation not in session:
        session.append(observation)
    block = bytes(payload[8:20])
    if block in blocks:
        stats['resent'] += 1
        return False
    blocks.add(block)
    stats['blocks'] = len(blocks)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--left', required=True)
    parser.add_argument('--right', required=True)
    parser.add_argument('--stats', required=True)
    parser.add_argument('--ready-file', required=True)
    parser.add_argument('--csp-version', type=int, choices=(1, 2), default=2)
    parser.add_argument('--lossy', action='store_true')
    parser.add_argument('--contacts', action='store_true')
    parser.add_argument('--drop-param-reply', action='store_true')
    args = parser.parse_args()
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from firmware_fixture import wire
    wire.csp_version = args.csp_version

    left = os.open(args.left, os.O_RDWR | os.O_NOCTTY)
    right = os.open(args.right, os.O_RDWR | os.O_NOCTTY)
    selector = selectors.DefaultSelector()
    selector.register(left, selectors.EVENT_READ, right)
    selector.register(right, selectors.EVENT_READ, left)
    readers = {left: wire.KissReader(), right: wire.KissReader()}
    blocks = set()
    stats = dict(blocks=0, resent=0, dropped=0, begin_reply_dropped=0,
                 tail_reply_dropped=0, contacts=0, param_pulls=0, param_reply_dropped=0,
                 sessions={}, begins=[], activation_requests=0, control_trace=[], control_trace_omitted=0)
    forwarded = 0
    skip = 0
    deaf_until = 0.0

    def save():
        path = Path(args.stats)
        temporary = path.with_suffix('.tmp')
        temporary.write_text(json.dumps(stats))
        temporary.replace(path)

    save()
    started = time.monotonic()
    Path(args.ready_file).write_text('lossy link ready\n')
    try:
        while True:
            for key, _ in selector.select(timeout=.1):
                data = os.read(key.fileobj, 4096)
                if not data:
                    continue
                for frame in readers[key.fileobj].feed(data):
                    encoded = wire.kiss_encode(frame)
                    now = time.monotonic()
                    drop = now < deaf_until
                    payload = frame[wire.csp_header_bytes():]
                    if len(payload) >= 10:
                        header = wire.parse_csp_header(frame)
                    if args.drop_param_reply and len(payload) >= 10:
                        if (header['source'] == 19 and header['destination'] == 1
                                and header['dport'] == 10 and payload[0] == 5):
                            stats['param_pulls'] += 1
                        if (header['source'] == 1 and header['destination'] == 19
                                and header['sport'] == 10 and payload[0] == 6
                                and not stats['param_reply_dropped']):
                            stats['param_reply_dropped'] = 1
                            drop = True
                    if len(payload) >= 28:
                        lite = payload[0] == 1
                        request = lite and header['source'] == 19 and header['dport'] == 13
                        reply = lite and header['source'] == 16 and header['sport'] == 13
                        if request and payload[1] == 0:
                            new_block = observe_request(stats, blocks, payload)
                            if (new_block and args.contacts and stats['contacts'] < 3
                                    and len(blocks) >= 10 * (stats['contacts'] + 1)):
                                stats['contacts'] += 1
                                deaf_until = time.monotonic() + 2.0
                                drop = True
                        if args.lossy and reply and payload[1] == 1 and payload[3] == 0:
                            if payload[2] == 1 and not stats['begin_reply_dropped']:
                                stats['begin_reply_dropped'] = 1
                                drop = True
                            if (payload[2] == 2 and len(payload) >= 84
                                    and payload[16:20] == payload[42:46]
                                    and not stats['tail_reply_dropped']):
                                stats['tail_reply_dropped'] = 1
                                drop = True
                    output = bytearray()
                    if not drop:
                        for byte in encoded:
                            if skip:
                                skip -= 1
                                continue
                            output.append(byte)
                            forwarded += 1
                            if args.lossy and forwarded % 9000 == 0:
                                skip = 6
                    dropped = len(encoded) - len(output)
                    stats['dropped'] += dropped
                    if len(payload) >= 28:
                        observe_control(stats, header, payload, int((now - started) * 1000),
                                        len(encoded), dropped)
                    if output:
                        remaining = memoryview(output)
                        while remaining:
                            written = os.write(key.data, remaining)
                            if written <= 0:
                                raise OSError('KISS endpoint stopped accepting bytes')
                            remaining = remaining[written:]
                    save()
    except KeyboardInterrupt:
        return 0
    finally:
        save()
        selector.close()
        os.close(left)
        os.close(right)


if __name__ == '__main__':
    sys.exit(main())
