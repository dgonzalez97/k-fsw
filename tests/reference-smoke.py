#!/usr/bin/env python3
"""Hosted behavior of one reference image, recorded with its identity."""

import argparse
from datetime import datetime, timezone
import hashlib
import importlib.util
import json
import signal
from pathlib import Path
import sys

from firmware_fixture import NativeNode

REPO = Path(__file__).resolve().parents[1]
MISSION_COMMANDS = {"hk show": "reports defined: 0", "fbo sched status": "entries: 0/8",
                    "journal stats": "ready: 1", "limits status": "rules: 0"}


def helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def check_config(config, profile):
    tool = helper("profile_config", REPO / "tools/ci/profile-config.py")
    expected = tool.requirements(REPO / "tests/requirements/profiles/reference.json",
                                 profile + "-hosted")
    actual = tool.configuration(config)
    wrong = [name for name, value in expected.items() if actual.get(name, "n") != value]
    if wrong:
        raise ValueError("Configuration differs from the profile: " + ", ".join(wrong))


def first_boot(profile):
    checks = [("status", "K-FSW status"), ("storage info", "ready: yes"),
              ("storage test", "Storage test: PASS"), ("fwu status", "K-FSW firmware update"),
              ("fwu_lite status", "state: idle"),
              ("param get log_remote_format", "log_remote_format = 0"),
              ("param set log_remote_format 1", "log_remote_format = 1"),
              ("param set log_remote_format 2",
               r"set: parameter 'log_remote_format' failed \(-34\)"),
              ("param get log_remote_format", "log_remote_format = 1"),
              ("param save", "Parameter snapshot save: PASS")]
    for command, reply in MISSION_COMMANDS.items():
        if profile == "minimal":
            reply = f"{command.split()[0]}: command not found"
        checks.append((command, reply))
    return checks


SECOND_BOOT = [("param get log_remote_format", "log_remote_format = 1"),
               ("param defaults", "saved snapshot unchanged"),
               ("param get log_remote_format", "log_remote_format = 0"),
               ("param load", "Parameter snapshot load: PASS"),
               ("param get log_remote_format", "log_remote_format = 1")]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run_smoke(args):
    executable = args.executable.resolve()
    config = executable.parent / ".config"
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    record = {"result": "FAIL", "profile": args.profile + "-hosted", "evidence_kind": "hosted",
              "started_utc": datetime.now(timezone.utc).isoformat(), "commands": [], "errors": []}
    try:
        check_config(config, args.profile)
        paths = {"image.exe": executable, "image.config": config,
                 "image.dts": executable.parent / "zephyr.dts",
                 "reference.json": REPO / "tests/requirements/profiles/reference.json",
                 "reference-smoke.py": Path(__file__),
                 "firmware_fixture.py": REPO / "tests/firmware_fixture.py",
                 "profile-config.py": REPO / "tools/ci/profile-config.py"}
        record["artifacts"] = {}
        for name, path in paths.items():
            data = path.read_bytes()
            (output / name).write_bytes(data)
            record["artifacts"][name] = {"path": str(path),
                                         "sha256": hashlib.sha256(data).hexdigest()}
        (output / "image.exe").chmod(0o500)
        identity = record["artifacts"]
        if digest(config) != identity["image.config"]["sha256"]:
            raise AssertionError("Configuration changed before capture")
        check_config(output / "image.config", args.profile)
        bench = helper("can_update", REPO / "tests/hil/fwu/can-update.py")
        record["sources"] = bench.source_identities(REPO)
        flash = output / "flash.bin"
        for boot, checks in (("boot-1", first_boot(args.profile)), ("boot-2", SECOND_BOOT)):
            with NativeNode(output / "image.exe", output / boot, flash) as node:
                for command, reply in checks:
                    attempt = {"boot": boot, "command": command, "expected_regex": reply,
                               "result": "FAIL"}
                    record["commands"].append(attempt)
                    node.command(command, reply)
                    attempt["result"] = "PASS"
        for name, path in paths.items():
            if digest(path) != identity[name]["sha256"] or digest(output / name) != identity[name]["sha256"]:
                raise AssertionError("Artifact changed during the run: " + name)
        if bench.source_identities(REPO) != record["sources"]:
            raise AssertionError("Source identities changed during the run")
        record["restart_persistence"] = "PASS"
        record["result"] = "PASS"
    except BaseException as error:
        record["errors"].append(str(error) or type(error).__name__)
    finally:
        record["finished_utc"] = datetime.now(timezone.utc).isoformat()
        (output / "record.json").write_text(json.dumps(record, indent=2) + "\n")
    return record


def interrupted(number, frame):
    raise KeyboardInterrupt(f"signal {number}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executable", type=Path, required=True,
                        help="zephyr.exe with its .config and zephyr.dts beside it")
    parser.add_argument("--profile", choices=("minimal", "obc"), required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    signal.signal(signal.SIGTERM, interrupted)
    try:
        record = run_smoke(args)
    except OSError as error:
        print(f"REFERENCE SMOKE: FAIL {error}", file=sys.stderr)
        return 1
    print(f"REFERENCE SMOKE {record['profile']}: {record['result']} record={args.output / 'record.json'}")
    for error in record["errors"]:
        print(error, file=sys.stderr)
    return 0 if record["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
