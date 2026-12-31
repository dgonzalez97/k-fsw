"""Check shared and doubled KISS delimiters on a hosted node before bridging it."""

import argparse
from io import BytesIO
import re

import serial

from firmware_fixture import packets, send_packet, wire


def ping(payload):
    stream = BytesIO()
    send_packet(stream, 19, 1, 48, 1, payload)
    return stream.getvalue()


def vectors():
    for shared in (True, False):
        suffix = "shared" if shared else "doubled"
        # A and B have distinct payloads, and both reserved bytes occur in each.
        first = b"A\xc0\xdb" + bytes([shared])
        a = ping(first)
        frame, = wire.KissReader().feed(a)
        prefixes = {
            "valid": a,
            "empty": b"\xc0\x00\xc0",
            "short": b"\xc0\x00\x11\xc0",
            "crc": wire.kiss_encode(frame[:-1] + bytes([frame[-1] ^ 1])),
            "cut-csp": b"\xc0\x00\x11\xdb\xc0",
            "cut-link": b"\xc0\x0e\x11\xdb\xc0",
            "cut-unknown": b"\xc0\x77\x11\xdb\xc0",
            # Silently deleting an illegal escape would expose a valid ping.
            "invalid-escape": a[:2] + b"\xdb\x01" + a[2:],
            "unknown-command": b"\xc0\x77" + a[2:],
        }
        for index, (name, prefix) in enumerate(prefixes.items()):
            second = b"B\xc0\xdb" + bytes([shared, index])
            expected = [first, second] if name == "valid" else [second]
            yield f"{name}/{suffix}", prefix, ping(second)[int(shared):], expected


def check(port):
    # Keep one decoder across all cases, including replies in the same read.
    echoes = ((h["flags"], data) for h, data in packets(port, seconds=2)
              if (h["source"], h["destination"], h["sport"], h["dport"]) == (1, 19, 1, 48))
    for label, prefix, tail, expected in vectors():
        port.write(prefix + tail)
        for payload in expected:
            reply = next(echoes, None)
            if reply != (wire.CSP_FCRC32, payload):
                raise SystemExit(f"{label} expected CRC-protected {payload!r}, received {reply!r}")
    extra = next(echoes, None)
    if extra is not None:
        raise SystemExit(f"Unexpected extra ping reply {extra!r}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("device")
    parser.add_argument("version", type=int, choices=(1, 2))
    args = parser.parse_args()
    if not re.fullmatch(r"/dev/pts/\d+", args.device):
        parser.error("Expected the simulator's pseudo-terminal")
    wire.csp_version = args.version
    with serial.Serial(args.device, 115200, timeout=0.02, write_timeout=1) as uart:
        check(uart)
    print(f"KISS RECOVERY RESULT: PASS (CSP {args.version})")
