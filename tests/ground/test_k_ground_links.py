"""Explicit listener and connector names replace peer-derived ground bridges."""

import os
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile
import time
import unittest


REPO = Path(__file__).resolve().parents[2]

NODE_PROGRAM = """#!/usr/bin/env python3
import os
import pty
import select
import sys
import time

node = "0"
for argument in sys.argv[1:]:
    if argument.startswith("--device_id="):
        node = argument.split("=", 1)[1]
master, slave = pty.openpty()
print("@READY ", flush=True)
print("uart_1 connected to pseudotty: " + os.ttyname(slave), flush=True)
seen_dir = os.environ.get("KGROUND_SEEN_DIR", "")
path = os.path.join(seen_dir, "seen-" + node) if seen_dir else ""
marker = ("N" + node + "\\n").encode()
seen = b""
deadline = time.time() + 8
while time.time() < deadline:
    if seen_dir and os.path.exists(os.path.join(seen_dir, "exit")):
        sys.exit(29)
    os.write(master, marker)
    ready, _, _ = select.select([master], [], [], 0.05)
    if ready:
        try:
            seen += os.read(master, 128)
        except OSError:
            break
    peer = b"N19" if node == "16" else b"N16"
    if peer in seen and path:
        open(path, "wb").write(seen)
        break
else:
    if path:
        open(path, "wb").write(seen)
time.sleep(30)
"""


class GroundLinkTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="k-ground-links.")
        self.root = Path(self.temporary.name)
        self.nodes = self.root / "station/nodes"
        self.nodes.mkdir(parents=True)
        (self.nodes / "kfsw-ops.env").write_text(
            'KFSW_ROLE=kfsw-ops\nKFSW_CSP_NODE=19\nKFSW_LOCAL_LINK=16\n'
            'KFSW_CSP_ROUTES="16 KISS"\n')
        (self.nodes / "kfsw-gnd-uhf.env").write_text(
            "KFSW_ROLE=kfsw-gnd-uhf\nKFSW_CSP_NODE=16\nKFSW_LOCAL_LINK=19\n")
        program = self.root / "node.py"
        program.write_text(NODE_PROGRAM)
        program.chmod(0o755)
        west = self.root / "west"
        west.write_text(
            "#!/bin/bash\n"
            "mkdir -p \"$KFSW_BUILD_DIR/zephyr\"\n"
            f"cp {program} \"$KFSW_BUILD_DIR/zephyr/zephyr.exe\"\n"
            "chmod +x \"$KFSW_BUILD_DIR/zephyr/zephyr.exe\"\n"
            "touch \"$KGROUND_WEST_STAMP\"\n")
        west.chmod(0o755)
        self.stamp = self.root / "west-stamp"
        self.environment = dict(
            os.environ,
            PATH=f"{self.root}:{os.environ['PATH']}",
            KFSW_VENV_DIR=str(self.root / "no-venv"),
            KGROUND_STATION_DIR=str(self.nodes.parent),
            KGROUND_BUILD_ROOT=str(self.root / "build"),
            KGROUND_WEST_STAMP=str(self.stamp),
            KGROUND_SEEN_DIR=str(self.root / "seen"))
        (self.root / "seen").mkdir()

    def tearDown(self):
        self.temporary.cleanup()

    def run_ground(self, *arguments, timeout=10):
        return subprocess.run(
            [str(REPO / "tools/k-ground"), *arguments],
            env=self.environment, text=True, capture_output=True, timeout=timeout)

    def test_obsolete_options_leave_configuration_unchanged(self):
        result = self.run_ground("build", "kfsw-ops")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        config = self.root / "build/config/kfsw-ops-node-19.conf"
        original = config.read_text()
        self.assertNotIn("CONFIG_KFSW_CSP_UART_PEER_ADDRESS", original)
        self.assertNotIn("KFSW_LOCAL_LINK", original)
        self.assertNotIn("uhf-ops", original)
        stamped = original
        for arguments in (
            ["build", "kfsw-ops", "--link-listen", "uhf-ops"],
            ["build", "kfsw-ops", "--link-connect", "uhf-ops"],
        ):
            result = self.run_ground(*arguments)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(config.read_text(), stamped)

        self.stamp.unlink()
        for arguments, message in (
            (["build", "kfsw-ops", "--peer", "21"], "unknown argument: --peer"),
            (["build", "kfsw-ops", "--link", "21"], "unknown argument: --link"),
            (["build", "kfsw-ops", "--node", ""], "positive integer"),
            (["build", "kfsw-ops", "--node", str(2**64 + 19)], "CSP 2 range"),
            (["build", "kfsw-ops", "--link-listen", "uhf-ops", "--link-connect", "ops"],
             "mutually exclusive"),
            (["build", "kfsw-ops", "--link-listen", "../sock"], "link name must match"),
            (["build", "kfsw-ops", "--link-connect", "bad name"], "link name must match"),
            (["build", "kfsw-ops", "--no-local-link", "--link-listen", "uhf-ops"],
             "conflict with --no-local-link"),
        ):
            result = self.run_ground(*arguments)
            self.assertNotEqual(result.returncode, 0, arguments)
            self.assertIn(message, result.stderr)
            self.assertFalse(self.stamp.exists(), arguments)
            self.assertEqual(config.read_text(), stamped)

    def test_overlong_socket_path_is_rejected_before_build(self):
        self.environment["KGROUND_BUILD_ROOT"] = str(self.root / ("x" * 100))
        result = self.run_ground("run", "kfsw-ops", "--link-listen", "test")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("socket path exceeds 107 bytes", result.stderr)
        self.assertFalse(self.stamp.exists())

    def test_listener_preserves_paths_that_are_not_sockets(self):
        path = self.root / "build/runtime/test.sock"
        path.parent.mkdir(parents=True)
        target = self.root / "target.sock"
        os.mknod(target, stat.S_IFSOCK | 0o600)
        socat = self.root / "socat"
        socat.write_text("#!/bin/bash\nexit 1\n")
        socat.chmod(0o755)
        for name, create in (
            ("file", lambda: path.write_text("keep")),
            ("directory", path.mkdir),
            ("link to a socket", lambda: path.symlink_to(target)),
            ("broken link", lambda: path.symlink_to(self.root / "missing")),
        ):
            with self.subTest(name):
                create()
                result = self.run_ground("run", "kfsw-ops", "--link-listen", "test")
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue(os.path.lexists(path))
                self.assertTrue(target.is_socket())
                self.assertIn("already exists", result.stderr)
                path.rmdir() if path.is_dir() else path.unlink()

    def test_listener_replaces_socket_left_by_a_crash(self):
        path = self.root / "build/runtime/test.sock"
        path.parent.mkdir(parents=True)
        os.mknod(path, stat.S_IFSOCK | 0o600)
        socat = self.root / "socat"
        # mknod fails if the old socket is still there.
        socat.write_text(
            "#!/usr/bin/env python3\n"
            "import os, stat, sys, time\n"
            "os.mknod(sys.argv[2].split(':', 1)[1], stat.S_IFSOCK | 0o600)\n"
            "time.sleep(30)\n")
        socat.chmod(0o755)
        log = self.root / "crash.log"
        process = self._spawn(["run", "kfsw-ops", "--link-listen", "test"], log)
        try:
            self._wait_log(process, log, "listening on test")
            self.assertTrue(path.is_socket())
        finally:
            self._stop(process)

    def test_failed_listener_is_reported(self):
        socat = self.root / "socat"
        socat.write_text("#!/bin/bash\nexit 1\n")
        socat.chmod(0o755)
        result = self.run_ground("run", "kfsw-ops", "--link-listen", "test")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("local link listener failed", result.stderr)

    def test_node_exit_releases_listener_with_stdin_open(self):
        # A stopped native node must not leave the operator holding a dead link.
        socat = self.root / "socat"
        socat.write_text(
            "#!/usr/bin/env python3\n"
            "import os, stat, sys, time\n"
            "os.mknod(sys.argv[2].split(':', 1)[1], stat.S_IFSOCK | 0o600)\n"
            "time.sleep(30)\n")
        socat.chmod(0o755)
        log = self.root / "node-exit.log"
        process = self._spawn(["run", "kfsw-ops", "--link-listen", "test"], log)
        try:
            self._wait_log(process, log, "listening on test")
            (self.root / "seen/exit").touch()
            self.assertEqual(process.wait(timeout=5), 29, log.read_text())
            self.assertFalse((self.root / "build/runtime/test.sock").exists())
        finally:
            self._stop(process)

    def test_stale_connector_failure_stops_node(self):
        socket = self.root / "build/runtime/stale.sock"
        socket.parent.mkdir(parents=True)
        os.mknod(socket, stat.S_IFSOCK | 0o600)
        socat = self.root / "socat"
        socat.write_text("#!/bin/bash\nexit 1\n")
        socat.chmod(0o755)
        log = self.root / "stale.log"
        process = self._spawn(["run", "kfsw-ops", "--link-connect", "stale"], log)
        try:
            # Keep stdin open: an EOF would hide a blocked foreground relay.
            self.assertNotEqual(process.wait(timeout=5), 0)
            self.assertIn("local link bridge exited: stale", log.read_text())
        finally:
            self._stop(process)

    def test_listener_disconnect_stops_node(self):
        # Model a single-session bridge ending after its connector disconnects.
        socat = self.root / "socat"
        disconnected = self.root / "disconnected"
        socat.write_text(
            "#!/usr/bin/env python3\n"
            "import os, stat, sys, time\n"
            "path = sys.argv[2].split(':', 1)[1]\n"
            "os.mknod(path, stat.S_IFSOCK | 0o600)\n"
            f"while not os.path.exists({str(disconnected)!r}): time.sleep(0.01)\n")
        socat.chmod(0o755)
        log = self.root / "listener-disconnect.log"
        process = self._spawn(["run", "kfsw-ops", "--link-listen", "test"], log)
        try:
            self._wait_log(process, log, "listening on test")
            disconnected.touch()
            self.assertNotEqual(process.wait(timeout=5), 0)
            self.assertIn("local link bridge exited: test", log.read_text())
            self.assertFalse((self.root / "build/runtime/test.sock").exists())
        finally:
            self._stop(process)

    def test_named_listener_and_connector_exchange_bytes(self):
        if shutil.which("socat") is None:
            self.skipTest("socat is not installed")
        listener_log = self.root / "listener.log"
        connector_log = self.root / "connector.log"
        listener = self._spawn(
            ["run", "kfsw-gnd-uhf", "--link-listen", "uhf-ops"], listener_log)
        try:
            self._wait_log(listener, listener_log, "listening on uhf-ops")
            socket = self.root / "build/runtime/uhf-ops.sock"
            deadline = time.time() + 5
            while not socket.is_socket() and time.time() < deadline:
                self.assertIsNone(listener.poll(), listener_log.read_text())
                time.sleep(0.05)
            self.assertTrue(socket.is_socket())
            duplicate = self.run_ground("run", "kfsw-ops", "--link-listen", "uhf-ops")
            self.assertNotEqual(duplicate.returncode, 0)
            self.assertIn("cannot lock local link", duplicate.stderr)
            connector = self._spawn(
                ["run", "kfsw-ops", "--link-connect", "uhf-ops"], connector_log)
            try:
                self._wait_log(connector, connector_log, "connecting to uhf-ops")
                seen_16 = self.root / "seen/seen-16"
                seen_19 = self.root / "seen/seen-19"
                deadline = time.time() + 8
                while time.time() < deadline:
                    if seen_16.exists() and seen_19.exists():
                        break
                    time.sleep(0.05)
                self.assertIn(b"N19", seen_16.read_bytes())
                self.assertIn(b"N16", seen_19.read_bytes())
            finally:
                self._stop(connector)
        finally:
            self._stop(listener)
            socket = self.root / "build/runtime/uhf-ops.sock"
            self.assertFalse(socket.exists())

    def _spawn(self, arguments, log_path):
        log = log_path.open("w")
        process = subprocess.Popen(
            [str(REPO / "tools/k-ground"), *arguments],
            env=self.environment, stdin=subprocess.PIPE,
            stdout=log, stderr=subprocess.STDOUT)
        process.log = log
        return process

    def _stop(self, process):
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        process.stdin.close()
        process.log.close()

    def _wait_log(self, process, log_path, text):
        deadline = time.time() + 8
        while time.time() < deadline:
            captured = log_path.read_text(errors="replace")
            if text in captured:
                return
            if process.poll() is not None:
                self.fail(captured)
            time.sleep(0.05)
        self.fail(log_path.read_text(errors="replace"))


if __name__ == "__main__":
    unittest.main()
