"""Hosted flight/ground pair over PTY KISS; no UART wiring or RF evidence."""

from contextlib import ExitStack
import json
import os
import shutil
import struct
from pathlib import Path
import re
import subprocess
import sys
import time
import tty

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'tests'))
from firmware_fixture import NativeNode


class Ground:
    ROBOT_LIBRARY_SCOPE = 'TEST'

    def open_ground_pair(self, output, procedure='', baud='', drop_param_reply=False,
                         flight_executable=None, flight_flash=None, expected_services='ok'):
        self.stack = ExitStack()
        self.output = Path(output)
        self.output.mkdir(parents=True, exist_ok=False)
        root = Path(os.environ.get('KFSW_OUTPUT_ROOT', REPO.parent / 'build'))
        self.flight_image = Path(flight_executable) if flight_executable else root / 'linux/zephyr/zephyr.exe'
        ground_root = Path(os.environ.get('KGROUND_BUILD_ROOT', root / 'k-ground'))
        self.ground_image = ground_root / 'kfsw-ops-node-19/zephyr/zephyr.exe'
        station = self.output / 'station'
        (station / 'nodes').mkdir(parents=True)
        config = station / 'nodes/kfsw-ops.env'
        shutil.copy2(REPO / 'ground-station/nodes/kfsw-ops.env', config)
        with config.open('a') as stream:
            stream.write('\nKFSW_EXTRA_KCONFIG=\'CONFIG_KFSW_NODE_PIN="1234"\'\n')
        environment = dict(os.environ, KGROUND_STATION_DIR=str(station))
        subprocess.run([str(REPO / 'tools/k-ground'), 'build', 'kfsw-ops'], check=True,
                       env=environment, timeout=300)
        flash = self.output / 'ground.bin'
        if procedure:
            subprocess.run([sys.executable, str(REPO / 'tools/ground/stage-file.py'),
                            '--flash', str(flash), '--offset', '0xfc000', '--size', '0x40000',
                            str(REPO / 'tests/procedures' / procedure),
                            '/ftp/procedures/' + Path(procedure).name], check=True, timeout=60)
        try:
            self.flight = self.stack.enter_context(NativeNode(
                self.flight_image, self.output / 'flight', flight_flash, expected_services))
            self.ground = self.stack.enter_context(NativeNode(self.ground_image, self.output / 'ground', flash))
            self.bridge_log = self.stack.enter_context((self.output / 'bridge.log').open('w'))
            self.baud = baud or os.environ.get('KFSW_GROUND_LINK_BAUD', '')
            self.drop_param_reply = drop_param_reply
            self.bridge = None
            self.stack.callback(self.stop_bridge)
            self.start_bridge()
            self.ground_command('csp routes', '0/0 -> KISS direct')
            self.ground_command('csp ping 1', 'CSP ping 1: success')
        except BaseException:
            self.close_ground_pair()
            raise

    def start_bridge(self):
        offset = (self.output / 'bridge.log').stat().st_size
        ready_file = self.output / 'link.ready'
        ready_file.unlink(missing_ok=True)
        if self.drop_param_reply:
            assert not self.baud, 'PARAM loss and baud pacing are separate fixtures'
            for device in (self.flight.device, self.ground.device):
                with open(device, 'rb', buffering=0) as port:
                    tty.setraw(port)
            bridge = [sys.executable, str(REPO / 'tests/support/fwu-link.py'),
                      '--left', self.flight.device, '--right', self.ground.device,
                      '--stats', str(self.output / 'link.json'),
                      '--ready-file', str(ready_file), '--drop-param-reply']
        elif self.baud:
            # A pseudo terminal ignores its termios speed, so the rate has
            # to be paced by the relay for the pair to feel a slow link.
            bridge = [sys.executable, str(Path(__file__).with_name('4800baud_link.py')),
                      self.flight.device, self.ground.device, '--baud', self.baud,
                      '--ready-file', str(ready_file)]
        else:
            bridge = ['socat', '-d', '-d', self.flight.device + ',raw,echo=0',
                      self.ground.device + ',raw,echo=0']
        self.bridge = subprocess.Popen(bridge, stdout=self.bridge_log, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            assert self.bridge.poll() is None, 'KISS bridge exited'
            if self.drop_param_reply or self.baud:
                ready = ready_file.exists()
            else:
                ready = 'starting data transfer loop' in (self.output / 'bridge.log').read_text()[offset:]
            if ready:
                return
            time.sleep(.02)
        raise AssertionError('KISS bridge did not report readiness')

    def reconnect_ground_pair(self, flight_offset, timeout=15):
        self.stop_bridge()
        self.flight.device = self.flight.wait(r'uart_1 connected to pseudotty: (\S+)',
                                              flight_offset, timeout)[1]
        self.flight.wait(r'@READY ', flight_offset, timeout)
        self.flight.wait(self.flight.services_pattern, flight_offset, timeout)
        self.start_bridge()

    def stop_bridge(self):
        if self.bridge is None:
            return
        self.bridge.terminate()
        try:
            self.bridge.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.bridge.kill()
            self.bridge.wait()
        self.bridge = None

    def close_ground_pair(self):
        if hasattr(self, 'stack'):
            self.stack.close()

    def response_should_contain(self, text, expected):
        """Match literal reply fragments with complete numeric tokens."""
        text = re.sub(r'\x1b\[[0-?]*[ -/]*[@-~]', '', text)
        # Bound every numeric token, including tokens inside compound replies.
        # A captured block may contain several nodes; accept the exact requested
        # field occurrence rather than requiring every node to have that value.
        parts = re.split(r'(0x[0-9a-fA-F]+|-?\d+)', expected)
        pattern = ''
        for part in parts:
            if re.fullmatch(r'0x[0-9a-fA-F]+', part):
                pattern += r'(?<![0-9-])' + re.escape(part) + r'(?![0-9a-fA-F])'
            elif re.fullmatch(r'-?\d+', part):
                pattern += r'(?<![0-9-])' + re.escape(part) + r'(?![0-9]|\.[0-9])'
            else:
                pattern += re.escape(part)
        if expected and expected[0].isalnum():
            pattern = r'(?<![\w])' + pattern
        assert re.search(pattern, text), (expected, text)

    def node_command(self, node, prompt, command, expected, timeout):
        offset = node.send(command)
        node.wait(prompt, offset, float(timeout))
        text = node.log.read_text()[offset:]
        self.response_should_contain(text, expected)
        print(text)
        return text

    def ground_command(self, command, expected, timeout=20):
        return self.node_command(self.ground, r'kfsw-ops# ', command, expected, timeout)

    def flight_command(self, command, expected, timeout=20):
        return self.node_command(self.flight, r'kfsw:~\$ ', command, expected, timeout)

    def ground_link_statistics(self):
        stats = json.loads((self.output / 'link.json').read_text())
        print(stats)
        return stats

    def decode_ground_capture(self, capture, wrong_image=False):
        path = self.output / 'capture.log'
        path.write_text(capture)
        image = self.flight_image
        if wrong_image:
            # Keep the original addresses and cbprintf arguments, but change a
            # mapped format string so rendering succeeds with different text.
            from elftools.elf.elffile import ELFFile
            package = bytes.fromhex(re.search(r'pkg=00000000:([0-9a-f]+)', capture)[1])
            pointer = struct.unpack_from('<Q', package, 8)[0]
            image = self.output / 'mismatched.elf'
            shutil.copyfile(self.flight_image, image)
            with image.open('rb') as handle:
                elf = ELFFile(handle)
                for section in elf.iter_sections():
                    if section['sh_addr'] <= pointer < section['sh_addr'] + section['sh_size']:
                        offset = pointer - section['sh_addr']
                        data = section.data()
                        end = data.index(b'\0', offset)
                        letter = re.search(rb'[A-Za-z]', data[offset:end])
                        assert letter, 'format needs a literal to change'
                        position = section['sh_offset'] + offset + letter.start()
                        break
                else:
                    raise AssertionError('format pointer is not mapped')
            with image.open('r+b') as handle:
                handle.seek(position)
                old = handle.read(1)
                handle.seek(position)
                handle.write(b'X' if old != b'X' else b'Y')
        result = subprocess.run([sys.executable, str(REPO / 'tools/ground/log-decode.py'),
                                 '--elf', str(image), str(path)], capture_output=True, text=True)
        print(result.stdout)
        return result.returncode, result.stdout
