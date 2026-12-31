#!/usr/bin/env python3
"""Test FTP and FWU lite uploads, slot readback, revert and confirmation over CAN."""

import argparse
import contextlib
from contextlib import ExitStack
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import select
import signal
import socket
import struct
import subprocess
import sys
import termios
import threading
import time

import serial


ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
FLIGHT = 2
GROUND = 17
MIN_TXQUEUELEN = 1000


def require(text, expected):
    if expected not in text:
        raise RuntimeError(f"Expected {expected!r}, received:\n{text}")
    return text


class Console:
    def __init__(self, fd, write, prompt, log):
        self.fd = fd
        self.write = write
        self.prompt = prompt
        self.log = log
        self.buffer = ""

    def wait_for(self, marker, timeout=30):
        deadline = time.monotonic() + timeout
        while True:
            position = self.buffer.find(marker)
            if position >= 0:
                result = self.buffer[:position]
                self.buffer = self.buffer[position + len(marker):]
                return ANSI.sub("", result).replace("\r", "")
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([self.fd], [], [], remaining)[0]:
                raise RuntimeError(f"Timed out waiting for {marker!r}:\n{self.buffer[-2000:]}")
            data = os.read(self.fd, 4096)
            if not data:
                raise RuntimeError("Console closed")
            text = data.decode("utf-8", errors="replace")
            self.log.write(text)
            self.log.flush()
            self.buffer += text

    def ready(self, timeout=30):
        return self.wait_for(self.prompt, timeout)

    def run(self, command, expected=None, timeout=30):
        self.log.write(f"\n> {command}\n")
        self.write((command + "\r").encode())
        text = self.ready(timeout)
        if expected is not None:
            require(text, expected)
        return text

    def settle(self, quiet=1.0, timeout=15):
        """Drop startup output. A prompt left over would answer the next command."""
        deadline = time.monotonic() + timeout
        while select.select([self.fd], [], [], quiet)[0]:
            data = os.read(self.fd, 4096)
            if not data:
                raise RuntimeError("Console closed")
            self.log.write(data.decode("utf-8", errors="replace"))
            if time.monotonic() > deadline:
                raise RuntimeError("The console did not go quiet after startup")
        self.log.flush()
        self.buffer = ""

    def reboot(self, pin):
        self.run(f"reboot {pin}", "rebooting in")
        self.wait_for("@READY ", timeout=60)
        self.settle()
        self.run("")


def stop_process(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    process.stdin.close()
    process.stdout.close()


def can_state(interface):
    result = subprocess.run(
        ["ip", "-j", "-details", "-statistics", "link", "show", interface],
        check=True, capture_output=True, text=True,
    )
    return json.loads(result.stdout)[0]


def check_can(state, interface):
    data = state["linkinfo"]["info_data"]
    if data.get("state") != "ERROR-ACTIVE" or data.get("bittiming", {}).get("bitrate") != 500000:
        raise RuntimeError("CAN must be ERROR-ACTIVE at 500000 bit/s")
    txqueuelen = state.get("txqlen", 0)
    if txqueuelen < MIN_TXQUEUELEN:
        raise RuntimeError(
            f"{interface} txqueuelen is {txqueuelen}; needs {MIN_TXQUEUELEN}. "
            "Run sudo bash k-fsw/tests/hil/stm32/nucleo-l496zg/can-up.sh 500000 normal "
            f"for can0, or sudo ip link set dev {interface} txqueuelen {MIN_TXQUEUELEN}")


@contextlib.contextmanager
def other_traffic(interface):
    """Send a frame no node listens to every 2 ms, at the lowest priority.

    A PCAN-USB holds the echo of a sent frame for 10 ms on a quiet bus, and the
    ground sends one frame per echo. Other traffic brings that down to 2 ms.
    """
    if interface is None:
        yield
        return
    stop = threading.Event()
    frame = struct.pack("=IB3x8s", 0x7FF, 1, bytes(8))

    def send():
        with socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW) as link:
            link.bind((interface,))
            while not stop.wait(0.002):
                with contextlib.suppress(OSError):
                    link.send(frame)

    thread = threading.Thread(target=send, daemon=True)
    thread.start()
    try:
        yield
    finally:
        stop.set()
        thread.join()


def remote_revision(ground):
    text = ground.run(f"csp ident {FLIGHT}", "revision:")
    match = re.search(r"^revision: ([^\n]+)", text, re.MULTILINE)
    if match is None:
        raise RuntimeError("Missing remote image revision")
    return match[1].strip()


def check_link(ground, board, attempts=3):
    """Ping both ways, allowing startup retries from ground to flight."""
    for attempt in range(attempts):
        try:
            ground.run(f"csp ping {FLIGHT}", f"CSP ping {FLIGHT}: success")
            break
        except RuntimeError:
            if attempt == attempts - 1:
                raise
            time.sleep(2)
    board.run(f"csp ping {GROUND}", f"CSP ping {GROUND}: success")


def read_slot(ground, slot, destination):
    # The client reports the byte count on its own line, so the result line
    # ends at PASS. Matching the old one-line form waited for a string the
    # firmware stopped printing.
    ground.run(f"ftp get {FLIGHT} /boot/firmware_{slot}.bin {destination}",
               ": PASS", timeout=600)


def compare(ground, first, second):
    ground.run(f"ftp verify {first} {second}", ": PASS", timeout=60)


def check_trial(ground, board, expected_revision):
    check_link(ground, board)
    if remote_revision(ground) != expected_revision:
        raise RuntimeError("The candidate did not boot")
    board.run("mcuboot", "confirmed: 0")
    board.run("fwu abort", "cleanup failed (-16)")
    read_slot(ground, 1, "/readback.bin")
    compare(ground, "/candidate.bin", "/readback.bin")
    read_slot(ground, 2, "/readback.bin")
    compare(ground, "/before.bin", "/readback.bin")


def source_identities(repo):
    """Identify this checkout and its siblings, whatever the checkout is called."""
    sources = {}
    for name in ("k-fsw", "kfsw-platform", "kfsw-services", "kfsw-comms", "kfsw-modules"):
        source = repo if name == "k-fsw" else repo.parent / name
        revision = subprocess.check_output(["git", "-C", str(source), "rev-parse", "HEAD"], text=True).strip()
        diff = subprocess.check_output(["git", "-C", str(source), "diff", "HEAD", "--"])
        untracked = subprocess.check_output([
            "git", "-C", str(source), "ls-files", "--others", "--exclude-standard"], text=True).splitlines()
        sources[name] = {"commit": revision, "diff_sha256": hashlib.sha256(diff).hexdigest(),
                         "untracked": {path: hashlib.sha256((source / path).read_bytes()).hexdigest()
                                       for path in untracked if (source / path).is_file()}}
    return sources


def record_phase(output, phases, name, **observed):
    """Written after each passed phase, so a later failure loses nothing."""
    phases.append({"phase": name, "observed_utc": datetime.now(timezone.utc).isoformat(), **observed})
    pending = output / "phases.json.tmp"
    pending.write_text(json.dumps(phases, indent=2) + "\n")
    pending.replace(output / "phases.json")


def activate(ground, board, timeout=60, pin="1234"):
    ground.run(f"fwu_lite flash {FLIGHT} {pin}", f"Node {FLIGHT} activation accepted;")
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status = board.run("fwu status", timeout=min(5, max(.1, deadline - time.monotonic())))
        if (re.search(r"^state: ready$", status, re.MULTILINE) and
                re.search(r"^swap_scheduled: yes$", status, re.MULTILINE)):
            return
        time.sleep(.2)
    raise RuntimeError("Activation did not reach ready with a scheduled swap; reconcile before retry")


def run_test(arguments, output):
    repo = Path(__file__).resolve().parents[3]
    before = can_state(arguments.interface)
    check_can(before, arguments.interface)
    (output / "can-before.json").write_text(json.dumps(before, indent=2))
    image = arguments.image.resolve()
    candidate_sha256 = hashlib.sha256(image.read_bytes()).hexdigest()
    (output / "image.sha256").write_text(candidate_sha256 + "\n")
    phases = []
    sources = source_identities(repo)
    (output / "sources.json").write_text(json.dumps(sources, indent=2) + "\n")
    for label, directory in (("flight", image.parent), ("ground", arguments.ground.resolve().parent)):
        for name in (".config", "zephyr.dts"):
            path = directory / name
            if path.is_file():
                (output / f"{label}-{name.lstrip('.')}").write_bytes(path.read_bytes())

    flash = output / "ground-flash.bin"
    subprocess.run([
        sys.executable, str(repo / "tools/ground/stage-file.py"),
        "--flash", str(flash), "--offset", "0xfc000", "--size", "0x200000",
        "--flash-size", "0x400000", str(image), "/ftp/candidate.bin",
    ], check=True)

    with ExitStack() as stack:
        saved_fd = os.open(arguments.serial, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        stack.callback(os.close, saved_fd)
        saved_attributes = termios.tcgetattr(saved_fd)
        stack.callback(termios.tcsetattr, saved_fd, termios.TCSANOW, saved_attributes)
        port = stack.enter_context(serial.Serial(
            arguments.serial, 115200, timeout=1, write_timeout=2, exclusive=True))
        board_log = stack.enter_context((output / "board.log").open("w"))
        board = Console(port.fileno(), port.write, arguments.board_prompt, board_log)
        board.run("")
        board.run("fwu status", "target: bound")
        board.run("csp routes", f"{GROUND}/14 -> CAN direct")
        board.run("mcuboot", "confirmed: 1")

        process = subprocess.Popen([str(arguments.ground.resolve()),
            "--uart_stdinout", f"--device_id={GROUND}", "--no-color",
            f"--can-if={arguments.interface}", f"-flash={flash}",
        ], cwd=output, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, bufsize=0)
        stack.callback(stop_process, process)
        ground_log = stack.enter_context((output / "ground.log").open("w"))
        ground = Console(process.stdout.fileno(), process.stdin.write,
                         "kfsw-gnd-can# ", ground_log)
        ground.ready()
        ground.run("csp routes", "0/0 -> CAN direct")
        ground.run("csp interfaces", f"CAN addr={GROUND}/")
        board.run("csp interfaces", "CAN addr=2/")
        stack.enter_context(other_traffic(arguments.interface))
        check_link(ground, board)
        original_revision = remote_revision(ground)
        if original_revision == arguments.revision:
            raise RuntimeError("Candidate and running revisions must differ")
        ground.run(f"ftp ls {FLIGHT} /boot", "firmware_1.bin")
        read_slot(ground, 1, "/before.bin")
        # The slot files are a read-only view of flash, so a write to one is
        # refused with EROFS. The old expectation was EIO, from before the
        # server reported why.
        ground.run(f"ftp put {FLIGHT} /candidate.bin /boot/firmware_1.bin", "FAIL (-30)")
        read_slot(ground, 1, "/readback.bin")
        compare(ground, "/before.bin", "/readback.bin")
        baseline = {"revision": original_revision, "slot1": "before"}
        candidate = {"revision": arguments.revision, "slot1": "candidate",
                     "image_sha256": candidate_sha256}
        record_phase(output, phases, "baseline", confirmed=True, **baseline)

        print("CAN FWU: FTP upload and readback", flush=True)
        ground.run(f"ftp put {FLIGHT} /candidate.bin /firmware.bin {arguments.reboot_pin}", ": PASS",
                   timeout=600)
        board.run("fwu status", "swap_scheduled: yes")
        read_slot(ground, 2, "/readback.bin")
        compare(ground, "/candidate.bin", "/readback.bin")
        board.reboot(arguments.reboot_pin)
        check_trial(ground, board, arguments.revision)
        record_phase(output, phases, "ftp-trial", confirmed=False, **candidate)

        print("CAN FWU: revert without confirmation", flush=True)
        board.reboot(arguments.reboot_pin)
        check_link(ground, board)
        if remote_revision(ground) != original_revision:
            raise RuntimeError("The unconfirmed image did not revert")
        read_slot(ground, 1, "/readback.bin")
        compare(ground, "/before.bin", "/readback.bin")
        board.run("mcuboot", "confirmed: 1")
        record_phase(output, phases, "reverted", confirmed=True, **baseline)

        print("CAN FWU: FWU lite upload and readback", flush=True)
        ground.run(f"fwu_lite send {FLIGHT} {image}", "Upload complete", timeout=600)
        ground.run(f"fwu_lite validate {FLIGHT}", "Stored image verified", timeout=60)
        status = board.run("fwu status", "state: verified")
        require(status, "swap_scheduled: no")
        read_slot(ground, 2, "/readback.bin")
        compare(ground, "/candidate.bin", "/readback.bin")
        activate(ground, board, pin=arguments.reboot_pin)
        board.reboot(arguments.reboot_pin)
        check_trial(ground, board, arguments.revision)
        record_phase(output, phases, "lite-trial", confirmed=False, **candidate)

        print("CAN FWU: confirm and reboot", flush=True)
        board.run("mcuboot confirm")
        board.run("mcuboot", "confirmed: 1")
        board.reboot(arguments.reboot_pin)
        check_link(ground, board)
        if remote_revision(ground) != arguments.revision:
            raise RuntimeError("The confirmed image did not remain active")
        read_slot(ground, 2, "/readback.bin")
        compare(ground, "/before.bin", "/readback.bin")
        board.run("mcuboot", "confirmed: 1")
        read_slot(ground, 1, "/readback.bin")
        compare(ground, "/candidate.bin", "/readback.bin")
        record_phase(output, phases, "confirmed", confirmed=True, **candidate)
        if arguments.stack_check:
            print("CAN FWU: PARAM read and stack margins", flush=True)
            ground.run(f"param listall {FLIGHT}", "param_requests_dropped", timeout=30)
            ground.run(f"param get {FLIGHT} param_requests_dropped", f"{FLIGHT}:param_requests_dropped = ")
            stacks = board.run("kernel thread stacks", "unused")
            (output / "stacks.txt").write_text(stacks)
        ground.run("csp interfaces", f"CAN addr={GROUND}/")
        board.run("csp interfaces", "CAN addr=2/")

    after = can_state(arguments.interface)
    (output / "can-after.json").write_text(json.dumps(after, indent=2))
    if after["linkinfo"]["info_data"]["state"] != "ERROR-ACTIVE":
        raise RuntimeError("CAN left ERROR-ACTIVE during the test")
    print(f"CAN FWU RESULT: PASS logs={output}")


def interrupted(number, frame):
    raise KeyboardInterrupt(f"signal {number}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--ground", type=Path, required=True, help="Prebuilt CAN ground executable")
    parser.add_argument("--image", type=Path, required=True, help="Signed candidate image")
    parser.add_argument("--revision", required=True, help="Candidate CSP revision")
    parser.add_argument("--serial", required=True, help="ST-LINK /dev/serial/by-id path")
    parser.add_argument("--board-prompt", default="kfsw:~$ ")
    parser.add_argument("--reboot-pin", default="1234", help="PIN of the board (default: 1234)")
    parser.add_argument("--stack-check", action="store_true", help="Read PARAM and stack margins on the confirmed candidate")
    parser.add_argument("--interface", default="can0")
    parser.add_argument("--output", type=Path, required=True, help="New directory for logs and readbacks")
    arguments = parser.parse_args()
    signal.signal(signal.SIGTERM, interrupted)
    if re.fullmatch(r"[0-9]{4}", arguments.reboot_pin) is None:
        parser.error("--reboot-pin must be 4 digits")
    if not arguments.serial.startswith("/dev/serial/by-id/"):
        parser.error("--serial must use /dev/serial/by-id/")
    output = arguments.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    try:
        run_test(arguments, output)
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"CAN FWU RESULT: FAIL {error}\nlogs={output}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
