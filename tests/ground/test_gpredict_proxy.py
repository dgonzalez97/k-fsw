"""The proxy tells Gpredict the truth about the daemon and survives a bad client."""

import importlib.util
import io
from contextlib import redirect_stderr
from pathlib import Path
import socket
import struct
import threading
import unittest
import unittest.mock

spec = importlib.util.spec_from_file_location(
    'gpredict_proxy', Path(__file__).resolve().parents[2] / 'tools/ground/gpredict-proxy.py')
proxy = importlib.util.module_from_spec(spec)
spec.loader.exec_module(proxy)

PROFILE = {'name': 'test', 'catalogue': 1, 'azimuth_min_deg': 0, 'azimuth_max_deg': 360,
           'elevation_min_deg': 0, 'elevation_max_deg': 90}


class Daemon:
    """Answer one scripted list of byte chunks per connection, then hang up."""

    def __init__(self, *connections):
        self.received = []
        self.listener = socket.create_server(('127.0.0.1', 0))
        self.endpoint = f'127.0.0.1:{self.listener.getsockname()[1]}'
        self.thread = threading.Thread(target=self._serve, args=(connections,), daemon=True)
        self.thread.start()

    def _serve(self, connections):
        for replies in connections:
            link, _ = self.listener.accept()
            with link:
                link.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                for chunks in replies:
                    self.received.append(link.recv(256).decode())
                    for index, chunk in enumerate(chunks):
                        if index:
                            threading.Event().wait(.05)
                        link.sendall(chunk)
        self.listener.close()


def build(rotator=None, radio=None):
    counters = proxy.Counters()
    return proxy.Proxy(proxy.Profile(PROFILE), proxy.Upstream(rotator, counters),
                       proxy.Upstream(radio, counters), counters, quiet=True)


class UpstreamTests(unittest.TestCase):
    def ask(self, handler, line):
        with redirect_stderr(io.StringIO()):
            return handler(line)

    def test_without_a_daemon_commands_are_accepted(self):
        under_test = build()
        self.assertEqual(under_test.rotator_command('P 10 20'), proxy.RPRT_OK)
        self.assertEqual(under_test.rotator_command('p'), '10.00\n20.00\n')
        self.assertEqual(under_test.radio_command('F 437000000'), proxy.RPRT_OK)
        self.assertEqual(under_test.counters.bearings_out, 0)

    def test_an_unreachable_daemon_is_reported_to_gpredict(self):
        with socket.create_server(('127.0.0.1', 0)) as unused:
            endpoint = f'127.0.0.1:{unused.getsockname()[1]}'
        under_test = build(endpoint, endpoint)
        for handler, line in ((under_test.rotator_command, 'P 10 20'),
                              (under_test.rotator_command, 'S'),
                              (under_test.rotator_command, 'p'),
                              (under_test.radio_command, 'F 437000000'),
                              (under_test.radio_command, 'f')):
            with self.subTest(line=line):
                self.assertEqual(self.ask(handler, line), proxy.RPRT_REFUSED)
        self.assertEqual(under_test.counters.bearings_out, 0)

    def test_a_restarted_daemon_gets_the_next_command(self):
        daemon = Daemon([[b'RPRT 0\n']], [[b'RPRT 0\n']])
        under_test = build(daemon.endpoint)
        self.assertEqual(self.ask(under_test.rotator_command, 'P 10 20'), 'RPRT 0\n')
        self.assertEqual(self.ask(under_test.rotator_command, 'P 30 40'), 'RPRT 0\n')
        daemon.thread.join(5)
        self.assertEqual(daemon.received, ['P 10.0 20.0\n', 'P 30.0 40.0\n'])
        under_test.rotator.close()

    def test_a_position_split_in_two_segments_stays_whole(self):
        daemon = Daemon([[b'10.0\n', b'20.0\n'], [b'RPRT 0\n']])
        under_test = build(daemon.endpoint)
        self.assertEqual(self.ask(under_test.rotator_command, 'p'), '10.0\n20.0\n')
        self.assertEqual(self.ask(under_test.rotator_command, 'P 30 40'), 'RPRT 0\n')
        under_test.rotator.close()


class ClientTests(unittest.TestCase):
    def test_numbers_that_are_not_finite_are_refused(self):
        under_test = build()
        for value in ('inf', '-inf', 'nan', '1e999'):
            with self.subTest(value=value):
                self.assertEqual(under_test.radio_command(f'F {value}'), proxy.RPRT_REFUSED)
                self.assertEqual(under_test.rotator_command(f'P {value} 20'), proxy.RPRT_REFUSED)

    def test_a_client_that_resets_does_not_stop_the_proxy(self):
        ports = []
        for _ in range(2):
            with socket.create_server(('127.0.0.1', 0)) as probe:
                ports.append(probe.getsockname()[1])
        errors = []

        def run():
            try:
                proxy.serve(build(), *ports, seconds=3)
            except OSError as error:
                errors.append(error)

        with unittest.mock.patch('builtins.print'):
            thread = threading.Thread(target=run)
            thread.start()
            try:
                for _ in range(100):
                    try:
                        client = socket.create_connection(('127.0.0.1', ports[0]), timeout=1)
                        break
                    except OSError:
                        threading.Event().wait(.02)
                # Closing with a zero linger time sends a reset, as a killed program does.
                client.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
                threading.Event().wait(.2)
                client.close()
                threading.Event().wait(.2)
                self.assertEqual(errors, [])
                with socket.create_connection(('127.0.0.1', ports[0]), timeout=2) as again:
                    again.sendall(b'P 10 20\n')
                    self.assertEqual(again.recv(64), b'RPRT 0\n')
            finally:
                thread.join()


if __name__ == '__main__':
    unittest.main()
