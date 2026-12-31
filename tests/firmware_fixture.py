"""Native node lifecycle and CSP framing shared by firmware smoke tests."""

import importlib.util
from pathlib import Path
import re
import struct
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('hk_wire', ROOT / 'tools/ground/hk-bridge.py')
wire = importlib.util.module_from_spec(spec)
spec.loader.exec_module(wire)


class NativeNode:
    def __init__(self, executable, output, flash=None, expected_services='ok'):
        if expected_services not in ('ok', 'degraded'):
            raise ValueError('expected_services must be ok or degraded')
        self.executable = Path(executable).resolve()
        self.output = Path(output).resolve()
        self.flash = Path(flash).resolve() if flash else self.output / 'flash.bin'
        self.services_pattern = (r'@SERVICES ok failures=0\b' if expected_services == 'ok'
                                 else r'@SERVICES degraded failures=[1-9][0-9]*\b')

    def __enter__(self):
        self.output.mkdir(parents=True, exist_ok=False)
        self.log = self.output / 'node.log'
        self.stream = self.log.open('w')
        self.process = subprocess.Popen([str(self.executable), '--uart_stdinout', '--no-color',
                                         f'-flash={self.flash}'], stdin=subprocess.PIPE,
                                        stdout=self.stream, stderr=subprocess.STDOUT, text=True)
        try:
            self.wait(r'@READY ')
            self.wait(self.services_pattern)
            self.device = self.wait(r'uart_1 connected to pseudotty: (\S+)')[1]
        except BaseException:
            self.__exit__(None, None, None)
            raise
        return self

    def wait(self, pattern, offset=0, timeout=15, *, abort=None):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            # Inspect the peer first. A marker already written before the
            # peer stopped must win even if both logs changed between polls.
            reason = abort() if abort else None
            text = self.log.read_text()[offset:]
            if match := re.search(pattern, text):
                return match
            if reason:
                raise AssertionError(reason)
            if self.process.poll() is not None:
                break
            time.sleep(.02)
        raise AssertionError(f'missing {pattern}: {self.log.read_text()[offset:]}')

    def send(self, command):
        offset = len(self.log.read_text())
        self.process.stdin.write(command + '\n')
        self.process.stdin.flush()
        return offset

    def command(self, command, pattern, timeout=15):
        return self.wait(pattern, self.send(command), timeout)

    def parameter(self, name):
        return int(self.command(f'param get {name}', rf'{name} = (\d+)')[1])

    def __exit__(self, *unused):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.process.stdin.close()
        self.stream.close()


def send_packet(port, source, destination, sport, dport, payload):
    data = payload + wire.crc32(payload)
    header = wire.csp_header(destination, source, dport, sport, 1)
    port.write(wire.kiss_encode(header + data + wire.crc32(data)))


def packets(port, seconds=2):
    reader = wire.KissReader()
    header_bytes = wire.csp_header_bytes()
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        for frame in reader.feed(port.read(max(1, port.in_waiting))):
            if len(frame) < header_bytes + 8:
                continue
            header = wire.parse_csp_header(frame)
            data = frame[header_bytes:-8]
            if frame[-4:] != wire.crc32(frame[header_bytes:-4]) or frame[-8:-4] != wire.crc32(data):
                continue
            yield header, data


def command_v1(device, target, baud, command, request_id, payload=b'', *, source=30):
    """Send a single command with zero or one encoded argument and match its reply."""
    import serial

    header = struct.Struct('>BBBBHHHH')
    body = header.pack(1, 1, 0, int(bool(payload)), command, request_id, len(payload), 0)
    with serial.Serial(device, baud, timeout=.02, write_timeout=1) as port:
        send_packet(port, source, target, 48, 11, body + payload)
        for h, data in packets(port):
            if (h['source'], h['destination'], h['sport'], h['dport']) != (target, source, 11, 48):
                continue
            if len(data) < header.size:
                raise AssertionError(f'truncated command reply: {data.hex()}')
            if header.unpack_from(data) != (1, 2, data[2], 0, command, request_id,
                                            len(data) - header.size, 0):
                raise AssertionError(f'invalid command reply: {data.hex()}')
            return data[2], data[header.size:]
    raise AssertionError(f'missing reply to command {command}, request {request_id}')


class BenchNode(NativeNode):
    """Explicit shell and KISS ports; never resets or discovers a board."""

    def __init__(self, shell, device, output):
        self.shell = shell
        self.device = device
        self.output = Path(output).resolve()

    def __enter__(self):
        import serial
        self.output.mkdir(parents=True, exist_ok=False)
        self.log = self.output / 'node.log'
        self.log.write_text('')
        self.console = serial.Serial(self.shell, 115200, timeout=.05, write_timeout=1)
        return self

    def send(self, command):
        offset = len(self.log.read_text())
        self.console.write((command + '\n').encode())
        return offset

    def wait(self, pattern, offset=0, timeout=15):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            data = self.console.read(max(1, self.console.in_waiting))
            if data:
                with self.log.open('a') as stream:
                    stream.write(data.decode(errors='replace'))
            if match := re.search(pattern, self.log.read_text()[offset:]):
                return match
        raise AssertionError(f'missing {pattern}: {self.log.read_text()[offset:]}')

    def __exit__(self, *unused):
        self.console.close()
