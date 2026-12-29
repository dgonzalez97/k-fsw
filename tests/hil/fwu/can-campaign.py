#!/usr/bin/env python3
"""Run the CAN update test and restore the board's complete starting flash."""

import argparse
from contextlib import contextmanager
import ctypes
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time

FLASH_BASE = 0x08000000
FLASH_SIZE = 0x100000
PRIMARY = 0x10000
SLOT_SIZE = 0x58000
SETTLE_SECONDS = 10
ERASED = b"\xff" * 8
STOP_TIMEOUT = 10
PR_SET_CHILD_SUBREAPER = 36
PR_GET_CHILD_SUBREAPER = 37
UPDATE = Path(__file__).with_name("can-update.py")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def openocd_path(path):
    text = str(path.resolve())
    if any(character in text for character in "{}\\\n\r"):
        raise ValueError("OpenOCD paths cannot contain braces, backslashes or newlines")
    return "{" + text + "}"


def openocd(stlink, log, commands):
    script = "; ".join([
        "gdb_port disabled", "tcl_port disabled", "telnet_port disabled",
        f"adapter serial {stlink}", "reset_config srst_only srst_nogate connect_assert_srst",
        "init", "reset halt", *commands, "reset run", "shutdown"])
    with log.open("w") as stream:
        run_process(["openocd", "-f", "interface/stlink.cfg", "-f", "target/stm32l4x.cfg",
                     "-c", script], stdout=stream, timeout=300)


def read_flash(stlink, path):
    quoted = openocd_path(path)
    openocd(stlink, path.with_suffix(".log"), [
        f"dump_image {quoted} {FLASH_BASE:#x} {FLASH_SIZE:#x}",
        f"verify_image {quoted} {FLASH_BASE:#x} bin"])
    data = path.read_bytes()
    if len(data) != FLASH_SIZE:
        raise RuntimeError(f"Flash readback has {len(data)} bytes, expected {FLASH_SIZE}")
    return data


def require_installed(flash, image, name):
    if flash[PRIMARY:PRIMARY + len(image)] != image:
        raise RuntimeError(f"Primary slot does not hold the {name} image")


def programmed_runs(data):
    """Return the parts of a flash image that hold data, as (start, end)."""
    runs, start = [], None
    for offset in range(0, len(data) + 8, 8):
        used = offset < len(data) and data[offset:offset + 8] != ERASED
        if used and start is None:
            start = offset
        elif not used and start is not None:
            runs.append((start, offset))
            start = None
    return runs


def restore(stlink, backup, output):
    # Writing 0xFF counts as programming a cell on the STM32L4. The storage area
    # then refuses new files, so erased cells are left alone.
    restored = output / "restored.bin"
    parts = output / "restore-parts"
    parts.mkdir()
    data = backup.read_bytes()
    writes = []
    for start, end in programmed_runs(data):
        part = parts / f"{start:06x}.bin"
        part.write_bytes(data[start:end])
        writes.append(f"flash write_image {openocd_path(part)} {FLASH_BASE + start:#x} bin")
    openocd(stlink, output / "restore.log", [
        f"flash erase_address {FLASH_BASE:#x} {FLASH_SIZE:#x}", *writes,
        f"verify_image {openocd_path(backup)} {FLASH_BASE:#x} bin",
        f"dump_image {openocd_path(restored)} {FLASH_BASE:#x} {FLASH_SIZE:#x}"])
    data = restored.read_bytes()
    if len(data) != FLASH_SIZE or data != backup.read_bytes():
        raise RuntimeError("Restored flash differs from the backup")
    return sha256(data)


@contextmanager
def child_subreaper():
    # Linux must reparent orphaned ground processes here so cleanup can reap them.
    libc = ctypes.CDLL(None, use_errno=True)
    previous = ctypes.c_int()
    if libc.prctl(PR_GET_CHILD_SUBREAPER, ctypes.byref(previous), 0, 0, 0) != 0:
        raise OSError(ctypes.get_errno(), "Cannot read child subreaper state")
    if libc.prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0:
        raise OSError(ctypes.get_errno(), "Cannot adopt updater children")
    try:
        yield
    finally:
        if libc.prctl(PR_SET_CHILD_SUBREAPER, previous.value, 0, 0, 0) != 0:
            raise OSError(ctypes.get_errno(), "Cannot restore child subreaper state")


def run_process(command, stdout=None, timeout=None):
    with child_subreaper():
        process = subprocess.Popen(command, start_new_session=True, stdout=stdout, stderr=subprocess.STDOUT)
        try:
            result = process.wait(timeout=timeout)
            if result:
                raise subprocess.CalledProcessError(result, command)
        finally:
            handlers = {number: signal.signal(number, signal.SIG_IGN)
                        for number in (signal.SIGINT, signal.SIGTERM)}
            try:
                # Python's interrupt handler unwinds the updater's ground-process cleanup.
                try:
                    os.killpg(process.pid, signal.SIGINT)
                except ProcessLookupError:
                    pass
                try:
                    process.wait(timeout=STOP_TIMEOUT)
                except subprocess.TimeoutExpired:
                    pass
                finally:
                    try:
                        os.killpg(process.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    process.wait()
                    while True:
                        try:
                            os.waitpid(-process.pid, 0)
                        except ChildProcessError:
                            break
            finally:
                for number, handler in handlers.items():
                    signal.signal(number, handler)


def phase_identities(output, baseline, candidate, complete=True):
    phases = json.loads((output / "update/phases.json").read_text())
    expected = [("baseline", "before", True), ("ftp-trial", "candidate", False),
                ("reverted", "before", True), ("lite-trial", "candidate", False),
                ("confirmed", "candidate", True)]
    if len(phases) > len(expected) or (complete and len(phases) != len(expected)):
        raise RuntimeError("Incomplete update phase evidence")
    for phase, (name, image, confirmed) in zip(phases, expected[:len(phases)], strict=True):
        if (phase.get("phase"), phase.get("slot1"), phase.get("confirmed")) != (name, image, confirmed):
            raise RuntimeError("Unexpected update phase evidence")
        digest = baseline if image == "before" else candidate
        if image == "candidate" and phase.get("image_sha256") != digest:
            raise RuntimeError("Phase candidate differs from the captured image")
        phase["image_sha256"] = digest
    return phases


def validate(arguments, update_arguments, output):
    if re.fullmatch(r"[A-Za-z0-9]+", arguments.stlink) is None:
        raise ValueError("--stlink must be a probe serial number")
    for argument in update_arguments:
        if argument.split("=", 1)[0] in ("--image", "--output", "--baseline", "--stlink"):
            raise ValueError("Conflicting forwarded argument: " + argument)
    for path in (output, arguments.baseline, arguments.image):
        openocd_path(path)
    if max(arguments.baseline.stat().st_size, arguments.image.stat().st_size) > SLOT_SIZE:
        raise ValueError("Image exceeds the primary slot size")
    baseline = arguments.baseline.read_bytes()
    candidate = arguments.image.read_bytes()
    if not baseline or not candidate or baseline == candidate:
        raise ValueError("Baseline and candidate must be different, nonempty images")
    if max(len(baseline), len(candidate)) > SLOT_SIZE:
        raise ValueError("Image exceeds the primary slot size")
    return baseline, candidate


def campaign(arguments, update_arguments, output):
    output = output.resolve()
    baseline, candidate = validate(arguments, update_arguments, output)
    output.mkdir(parents=True, exist_ok=False)
    baseline_copy = output / "baseline.bin"
    candidate_copy = output / "candidate.bin"
    baseline_copy.write_bytes(baseline)
    candidate_copy.write_bytes(candidate)
    baseline_copy.chmod(0o400)
    candidate_copy.chmod(0o400)
    for label, image in (("baseline", arguments.baseline), ("candidate", arguments.image)):
        for name in (".config", "zephyr.dts"):
            source = image.resolve().parent / name
            if source.is_file():
                destination = output / (name if label == "candidate" else "baseline" + name)
                destination.write_bytes(source.read_bytes())
    record = {"result": "FAIL", "evidence_kind": "physical", "stlink": arguments.stlink,
              "started_utc": datetime.now(timezone.utc).isoformat(),
              "update_arguments": update_arguments,
              "baseline_sha256": sha256(baseline), "candidate_sha256": sha256(candidate),
              "restoration": "not needed: no update was started", "errors": []}
    backup = output / "backup.bin"
    started = False
    try:
        flash = read_flash(arguments.stlink, backup)
        record["backup_sha256"] = sha256(flash)
        backup.chmod(0o400)
        require_installed(flash, baseline, "baseline")
        record["baseline_installed"] = True
        time.sleep(SETTLE_SECONDS)
        started = True
        run_process([sys.executable, str(UPDATE), "--image", str(candidate_copy),
                    "--output", str(output / "update"), *update_arguments])
        record["phases"] = phase_identities(output, sha256(baseline), sha256(candidate))
        require_installed(read_flash(arguments.stlink, output / "confirmed.bin"),
                          candidate, "candidate")
        record["candidate_installed"] = True
        if baseline_copy.read_bytes() != baseline or candidate_copy.read_bytes() != candidate:
            raise RuntimeError("Captured input changed during campaign")
    except BaseException as error:
        record["errors"].append(str(error) or type(error).__name__)
    finally:
        handlers = {number: signal.signal(number, signal.SIG_IGN)
                    for number in (signal.SIGINT, signal.SIGTERM)} if started else {}
        try:
            if "phases" not in record and (output / "update/phases.json").exists():
                try:
                    record["phases"] = phase_identities(output, sha256(baseline), sha256(candidate), complete=False)
                except BaseException as error:
                    record["errors"].append(f"phase evidence: {str(error) or type(error).__name__}")
            if started:
                try:
                    if sha256(backup.read_bytes()) != record["backup_sha256"]:
                        raise RuntimeError("Backup changed; refusing to write unverified bytes")
                    record["restored_sha256"] = restore(arguments.stlink, backup, output)
                    record["restoration"] = "PASS"
                except BaseException as error:
                    record["restoration"] = f"FAIL: keep {backup} and restore it by hand"
                    record["errors"].append(f"restore: {str(error) or type(error).__name__}")
            if not record["errors"]:
                record["result"] = "PASS"
            record["finished_utc"] = datetime.now(timezone.utc).isoformat()
            (output / "campaign.json").write_text(json.dumps(record, indent=2) + "\n")
        finally:
            for number, handler in handlers.items():
                signal.signal(number, handler)
    return record


def interrupted(number, frame):
    raise KeyboardInterrupt(f"signal {number}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--image", type=Path, required=True)
    parser.add_argument("--stlink", required=True)
    parser.add_argument("--output", type=Path, required=True)
    for option in ("--baseline", "--image", "--stlink", "--output"):
        if sum(argument.split("=", 1)[0] == option for argument in sys.argv[1:]) > 1:
            parser.error("Duplicate campaign argument: " + option)
    arguments, update_arguments = parser.parse_known_args()
    signal.signal(signal.SIGTERM, interrupted)
    try:
        record = campaign(arguments, update_arguments, arguments.output)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f"CAN CAMPAIGN: {record['result']} restoration={record['restoration']} logs={arguments.output}")
    for error in record["errors"]:
        print(error, file=sys.stderr)
    return 0 if record["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
