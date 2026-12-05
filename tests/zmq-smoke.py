"""Two full Linux nodes exchanging CSP over libcsp's zmqproxy, without KISS."""

import argparse
from contextlib import ExitStack
from pathlib import Path
import subprocess
import time

from firmware_fixture import NativeNode


class ZmqNode(NativeNode):
    def __enter__(self):
        # NativeNode also waits for a KISS PTY, disabled in this composition.
        self.output.mkdir(parents=True, exist_ok=True)
        self.log = self.output / 'node.log'
        self.stream = self.log.open('w')
        self.process = subprocess.Popen(
            [str(self.executable), '--uart_stdinout', '--no-color', f'-flash={self.flash}'],
            stdin=subprocess.PIPE, stdout=self.stream, stderr=subprocess.STDOUT, text=True)
        try:
            self.wait(r'@READY ')
            self.wait(r'@SERVICES ok failures=0')
        except BaseException:
            self.__exit__(None, None, None)
            raise
        return self


def exchange(node, peer):
    node.command('csp interfaces', rf'ZMQ addr={3 - peer}/')
    node.command('csp routes', r'0/0 -> ZMQ direct')
    node.command(f'csp ping {peer}', rf'CSP ping {peer}: success')
    node.command(f'param get {peer} test_u32', rf'{peer}:test_u32 = 42')
    node.send(f'param set {peer} test_u32 1234')
    node.command(f'param get {peer} test_u32', rf'{peer}:test_u32 = 1234')
    node.command('ftp generate /build/zmq.bin 8192', r'FTP generate /build/zmq.bin: PASS')
    node.command(f'ftp put {peer} /build/zmq.bin /tmp/zmq.bin',
                 rf'FTP put {peer} /build/zmq.bin -> /tmp/zmq.bin: PASS')
    node.command(f'ftp get {peer} /tmp/zmq.bin /build/zmq-returned.bin',
                 rf'FTP get {peer} /tmp/zmq.bin -> /build/zmq-returned.bin: PASS')
    node.command('ftp verify /build/zmq.bin /build/zmq-returned.bin',
                 r'FTP verify /build/zmq.bin /build/zmq-returned.bin: PASS')
    node.command(f'csp ifstat {peer} ZMQ', rf'CSP ifstat {peer} ZMQ')
    # Neither ordinary test node is the default trusted ground (16), and the
    # OBC (1) is authorized on CAN only. Verify real ZMQ ingress is refused.
    node.command(f'csp reboot {peer} 0', r'ingress authority refused')
    node.command(f'csp ping {peer}', rf'CSP ping {peer}: success')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('node1', 'node2', 'proxy', 'output'):
        parser.add_argument(f'--{name}', required=True, type=Path)
    args = parser.parse_args()
    # Fresh flashes each run; preserve logs for diagnosis.
    args.output.mkdir(parents=True, exist_ok=True)
    for flash in args.output.glob('node*/flash.bin'):
        flash.unlink()
    with (args.output / 'proxy.log').open('w') as log, ExitStack() as stack:
        proxy = subprocess.Popen([str(args.proxy), '-s', 'tcp://127.0.0.1:6000',
                                  '-p', 'tcp://127.0.0.1:7000'],
                                 stdout=log, stderr=subprocess.STDOUT)
        stack.callback(proxy.wait)
        stack.callback(proxy.terminate)
        with ZmqNode(args.node1, args.output / 'node1') as node1:
            node2 = stack.enter_context(ZmqNode(args.node2, args.output / 'node2'))
            # PUB/SUB subscriptions propagate asynchronously after connection.
            time.sleep(1)
            assert proxy.poll() is None, (args.output / 'proxy.log').read_text()
            exchange(node1, 2)
            exchange(node2, 1)
            node1.command('param set route_table "2 ZMQ,0/0 LOOP"',
                          r'route_table = "2 ZMQ,0/0 LOOP"')
            node1.command('param save', r'Parameter snapshot save: PASS')
        # B051 must resolve ZMQ after registration when restoring a saved table.
        with ZmqNode(args.node1, args.output / 'restarted',
                     flash=args.output / 'node1/flash.bin') as restarted:
            time.sleep(1)
            restarted.command('csp routes', r'2/(?:5|14) -> ZMQ direct')
            restarted.command('csp ping 2', r'CSP ping 2: success')
    print('ZMQ SMOKE: PASS (two Linux nodes, ping, PARAM get/set, 8 KiB FTP both ways)')


if __name__ == '__main__':
    main()
