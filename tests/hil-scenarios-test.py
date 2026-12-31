#!/usr/bin/env python3
"""Software-only checks for HIL image selection and argument validation."""
import argparse
import fcntl
import importlib.util
import json
import os
import pty
from pathlib import Path
import shutil
import shlex
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from xml.etree import ElementTree
import yaml

REPO = Path(__file__).resolve().parents[1]


def fixture_environment():
    # Fake builders write executables. Never inherit a real build or bench path.
    return {key: value for key, value in os.environ.items()
            if not key.startswith(("KFSW_", "KGROUND_")) and key != "ROBOT_OPTIONS"}


def fixture_port(case):
    master, slave = pty.openpty()
    case.addCleanup(os.close, master)
    case.addCleanup(os.close, slave)
    return os.ttyname(slave)


def fixture_board(root, ports):
    resources = root / "tests/hil/resources"
    resources.mkdir(parents=True)
    board = (REPO / "tests/hil/resources/board.sh").read_text()
    (resources / "board.sh").write_text(board.replace("/dev/serial/by-id", str(ports)))


class RunnerShapes(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="kfsw-shapes-")
        self.addCleanup(self.work.cleanup)
        self.root = Path(self.work.name)
        self.repo = self.root / "k-fsw"
        self.hil = self.repo / "tests/hil"
        self.hil.mkdir(parents=True)
        for name in ("run.sh", "shapes.sh"):
            shutil.copy(REPO / "tests/hil" / name, self.hil)
        # Exercise the real check and modifier with a minimal project catalog.
        tools = self.repo / "tools/hil"
        tools.mkdir(parents=True)
        shutil.copy(REPO / "tools/hil/test_descriptions.py", tools)
        shutil.copy(REPO / "tools/hil/plan.py", tools)
        (self.hil / "catalog.yaml").write_text(
            json.dumps(
                {
                    "tests": [
                        {
                            "id": "fixture",
                            "suite": "Empty",
                            "test": "Safe",
                            "purpose": "Fixture",
                            "tags": [],
                            "requirements": [],
                            "hardware": ["none"],
                            "duration_s": None,
                            "destructive": False,
                            "preconditions": [],
                            "evidence": [],
                        }
                    ]
                }
            )
        )
        (self.hil / "empty.robot").write_text(
            "*** Test Cases ***\nSafe\n    No Operation\n"
        )
        for name in (
            "software.json",
            "l496.json",
            "boot-update/requirements.json",
            "release/requirements.json",
        ):
            path = self.repo / "tests/requirements" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('{"requirements": []}')
        terminal = self.repo / "tests/platform/robot-terminal-runner/src"
        terminal.mkdir(parents=True)
        (terminal / "tmux_interaction_lib.py").touch()
        binary = self.root / ".venv/bin"
        binary.mkdir(parents=True)
        BootSelection.tool(binary / "python", f'''
if [[ "$1" == -m && "$2" == robot ]]; then
    export PYTHONPATH="{binary}${{PYTHONPATH:+:$PYTHONPATH}}"
fi
exec {shlex.quote(sys.executable)} "$@"
''')
        (binary / "robot.py").write_text(
            "import json, sys\nprint(json.dumps(sys.argv[1:]))\n")
        BootSelection.tool(binary / "robot", "exit 99")
        BootSelection.tool(self.hil / "preflight.sh", "exit 0")
        self.env = fixture_environment()
        self.env["KFSW_ROBOT_OUT_DIR"] = str(self.root / "output")
        self.lock_file = self.root / "fixture.lock"
        self.env["KFSW_HIL_LOCK_FILE"] = str(self.lock_file)

    @property
    def modifier(self):
        return f"{self.repo}/tools/hil/test_descriptions.py:{self.hil}/catalog.yaml"

    def test_invalid_catalog_refuses_execution(self):
        for text in ("tests: invalid", "tests: []\nunknown: true"):
            with self.subTest(text=text):
                (self.hil / "catalog.yaml").write_text(text)
                result = self.run_shape("--dryrun")
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertNotIn("--outputdir", result.stdout)

    def test_missing_description_refuses_execution(self):
        (self.hil / "new.robot").write_text(
            "*** Test Cases ***\nUndescribed\n    No Operation\n"
        )
        result = self.run_shape("--dryrun")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("Undescribed", result.stdout + result.stderr)
        self.assertNotIn("--outputdir", result.stdout)

    def test_missing_runner_dependencies_print_install_message(self):
        for module in ("robot", "yaml"):
            with self.subTest(module=module):
                BootSelection.tool(self.root / ".venv/bin/python", f'''
if [[ "$1" == -c && "$2" == 'import robot, yaml' ]]; then
    echo "ModuleNotFoundError: No module named '{module}'" >&2
    exit 1
fi
exit 99
''')
                result = self.run_shape("--dryrun")
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn("Robot Framework is required", result.stderr)
                self.assertIn("PyYAML", result.stderr)
                self.assertIn("-m pip install -r", result.stderr)
                self.assertNotIn("ModuleNotFoundError", result.stderr)
                self.assertNotIn("--outputdir", result.stdout)

    def test_destructive_exclusion_is_forwarded(self):
        result = self.run_shape("board", "--exclude", "destructive")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        args = json.loads(result.stdout.splitlines()[-1])
        self.assertEqual(args.count("--prerunmodifier"), 1)
        self.assertEqual(args[-3:-1], ["--exclude", "destructive"])

    def test_busy_fixture_refuses_physical_runs_before_preflight(self):
        bench = self.root / "touched"
        BootSelection.tool(self.hil / "preflight.sh", f"touch {bench}")
        catalog = self.hil / "catalog.yaml"
        fixture = json.loads(catalog.read_text())["tests"][0]
        catalog.write_text(json.dumps({"tests": [
            dict(fixture, tags=["software", "terminal"]),
            dict(fixture, id="flash", test="Flash", tags=["physical", "nucleo"], destructive=True),
        ]}))
        (self.hil / "empty.robot").write_text(
            "*** Test Cases ***\nSafe\n    No Operation\nFlash\n    Fail\n")
        with self.lock_file.open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            for args in (["board"], ["board-uart"], ["board-can"], ["radio"],
                         ["--test", "Flash", "--settag=-physical"],
                         ["--name", "Renamed", "--test", "Renamed.Empty.Flash"],
                         ["--rerunfailed", "previous.xml"],
                         ["--include", "software", "--prerunmodifier", "unknown"]):
                with self.subTest(args=args):
                    result = self.run_shape(*args)
                    self.assertEqual(result.returncode, 75, result.stdout + result.stderr)
                    self.assertIn("fixture busy", result.stderr)
                    self.assertNotIn("--outputdir", result.stdout)
            self.env["ROBOT_OPTIONS"] = "--include physical --dryrun"
            result = self.run_shape("--include", "software", "--nodryrun")
            self.assertEqual(result.returncode, 75, result.stdout + result.stderr)
            self.env.pop("ROBOT_OPTIONS")
            # A matching file alone does not prove that the caller owns its lock.
            with self.lock_file.open() as other:
                result = subprocess.run([self.hil / "run.sh", "board"], pass_fds=(other.fileno(),),
                                        env=dict(self.env, KFSW_HIL_LOCK_FD=str(other.fileno())),
                                        text=True, capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 75, result.stdout + result.stderr)
            self.assertFalse(bench.exists())
            for args in (["--plan", "board"], ["software"], ["terminal"], ["board", "--dryrun"],
                         ["--dryrun"], ["--exclude", "physical"], ["--include", "software"]):
                with self.subTest(args=args):
                    result = self.run_shape(*args)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_argument_file_is_read_once_for_lock_and_execution(self):
        self.env["ROBOT_OPTIONS"] = "--argumentfile STDIN"
        with self.lock_file.open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = subprocess.run([self.hil / "run.sh", "board", "--variable", "x:two words"],
                                    env=self.env, text=True, capture_output=True, timeout=15,
                                    input="--dryrun\n--exclude destructive\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        args = json.loads(result.stdout.splitlines()[-1])
        self.assertEqual(args[:3], ["--dryrun", "--exclude", "destructive"])
        self.assertEqual(args[-3:-1], ["--variable", "x:two words"])
        self.assertNotIn("--argumentfile", args)

    def test_fixture_locked_through_robot_and_released_on_failure(self):
        self.lock_file.write_text("keep\n")
        BootSelection.tool(self.hil / "preflight.sh", '''
flock -n -E 75 "$KFSW_HIL_LOCK_FILE" true && exit 99
[[ $? == 75 ]]
''')
        (self.root / ".venv/bin/robot.py").write_text(
            "import fcntl, os\n"
            "with open(os.environ['KFSW_HIL_LOCK_FILE']) as lock:\n"
            "    try:\n"
            "        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)\n"
            "    except BlockingIOError:\n"
            "        raise SystemExit(7)\n")
        result = self.run_shape("board")
        self.assertEqual(result.returncode, 7, result.stdout + result.stderr)
        with self.lock_file.open() as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.assertEqual(lock.read(), "keep\n")

    def test_invalid_lock_and_unrelated_descriptor_stop_before_preflight(self):
        bench = self.root / "touched"
        BootSelection.tool(self.hil / "preflight.sh", f"touch {bench}")
        self.env["KFSW_HIL_LOCK_FD"] = "1"
        result = self.run_shape("board")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("invalid fixture lock descriptor", result.stderr)
        self.env.pop("KFSW_HIL_LOCK_FD")
        self.lock_file.symlink_to(self.hil / "catalog.yaml")
        result = self.run_shape("board")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("regular fixture lock file", result.stderr)
        self.assertFalse(bench.exists())

    def test_relative_cache_cannot_split_the_fixture_lock(self):
        bench = self.root / "touched"
        BootSelection.tool(self.hil / "preflight.sh", f"touch {bench}")
        self.env.pop("KFSW_HIL_LOCK_FILE")
        self.env["XDG_CACHE_HOME"] = "cache"
        result = subprocess.run([self.hil / "run.sh", "board"], env=self.env, cwd=self.root,
                                text=True, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("absolute fixture lock path", result.stderr)
        self.assertFalse((self.root / "cache").exists())
        self.assertFalse(bench.exists())

    def test_planning_precedes_bench_and_output_changes(self):
        bench = self.root / "touched"
        BootSelection.tool(self.hil / "preflight.sh", f"touch {bench}; exit 1")
        previous = self.root / "output/iperf-bench"
        previous.mkdir(parents=True)
        misplaced = self.run_shape("board", "--plan")
        self.assertEqual(misplaced.returncode, 2)
        (self.repo / "tests/platform/robot-terminal-runner/src/tmux_interaction_lib.py").unlink()
        result = self.run_shape("--plan", "software")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        plan = yaml.safe_load(result.stdout)
        self.assertEqual(plan["batches"][0]["tests"][0]["id"], "fixture")
        self.assertEqual(plan["unknown_durations"], 1)
        self.assertIsNone(plan["measured_seconds"])
        for args in ([], ["unknown"], ["software", "--id", "missing"],
                     ["terminal"], ["software", "--id", "fixture", "--id", "fixture"]):
            with self.subTest(args=args):
                result = self.run_shape("--plan", *args)
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn("--outputdir", result.stdout)
        self.assertFalse(bench.exists())
        self.assertTrue(previous.is_dir())

    def test_invalid_catalog_precedes_preflight(self):
        bench = self.root / "touched"
        BootSelection.tool(self.hil / "preflight.sh", f"touch {bench}")
        (self.hil / "catalog.yaml").write_text("tests: []")
        for args in (["board"], ["--plan", "board"]):
            with self.subTest(args=args):
                result = self.run_shape(*args)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("tests with no description", result.stdout + result.stderr)
                self.assertFalse(bench.exists())

    def use_board_setup(self):
        # Use Robot's actual filtering and setup order with a fake board.
        BootSelection.tool(self.root / ".venv/bin/python", f'exec {shlex.quote(sys.executable)} "$@"')
        resources = self.hil / "resources"
        resources.mkdir()
        shutil.copy(REPO / "tests/hil/__init__.robot", self.hil)
        shutil.copy(REPO / "tests/hil/resources/common.resource", resources)
        (resources / "Ground.py").write_text("class Ground:\n    pass\n")
        return resources

    def test_only_selected_destructive_cases_clear_parameters(self):
        resources = self.use_board_setup()
        cleared = self.root / "cleared"
        BootSelection.tool(resources / "clear-parameters.sh", f"echo clear >> {cleared}")
        refilled = self.root / "refilled"
        BootSelection.tool(resources / "refill-attempts.sh", f"echo refill >> {refilled}")
        previous = self.root / "output/iperf-bench"
        previous.mkdir(parents=True)
        catalog = self.hil / "catalog.yaml"
        fixture = json.loads(catalog.read_text())["tests"][0]
        cases = [dict(fixture, id=name.lower(), test=name, destructive=destructive,
                      hardware=["nucleo"], tags=["nucleo", "physical"], duration_s=duration)
                 for name, destructive, duration in (("Inspect", False, 2), ("Flash", True, None),
                                                     ("Reset", True, 3))]
        catalog.write_text(json.dumps({"tests": cases}))
        (self.hil / "empty.robot").write_text(
            "*** Settings ***\nResource    resources/common.resource\n*** Test Cases ***\n"
            f"Inspect\n    File Should Not Exist    {cleared}\n"
            f"Flash\n    File Should Exist    {cleared}\n"
            f"Reset\n    File Should Exist    {cleared}\n")

        result = self.run_shape("--plan", "board", "--id", "reset", "--id", "inspect")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        plan = yaml.safe_load(result.stdout)
        self.assertEqual(plan["measured_seconds"], 5)
        self.assertEqual(plan["unknown_durations"], 0)
        self.assertEqual([batch["destructive"] for batch in plan["batches"]], [False, True])
        selector = plan["batches"][0]["tests"][0]["selector"]
        self.assertEqual(selector, "Hil.Empty.Inspect")
        for args in (["--exclude", "destructive"], ["--dryrun"], ["--test", selector],
                     ["--skip", "destructive"], ["--id", "inspect"], ["--id=reset", "--dryrun"]):
            result = self.run_shape("board", *args)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse(cleared.exists())
            self.assertFalse(refilled.exists())
            self.assertTrue(previous.is_dir())
        result = self.run_shape("board")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(cleared.read_text(), "clear\n")
        self.assertEqual(refilled.read_text(), "refill\n" * 2)

    def test_optional_can_fixtures_precede_board_changes(self):
        resources = self.use_board_setup()
        cleared = self.root / "cleared"
        BootSelection.tool(resources / "clear-parameters.sh", f"touch {cleared}")
        BootSelection.tool(resources / "refill-attempts.sh", "true")
        catalog = self.hil / "catalog.yaml"
        fixture = json.loads(catalog.read_text())["tests"][0]
        cases = [dict(fixture, id=tag, test=tag, destructive=True, tags=["physical", "can", tag])
                 for tag in ("needs-f746", "needs-ftdi", "needs-can-bench", "needs-signing-key")]
        catalog.write_text(json.dumps({"tests": cases}))
        (self.hil / "empty.robot").write_text(
            "*** Settings ***\nResource    resources/common.resource\n*** Test Cases ***\n"
            + "".join(f"{case['test']}\n    Fail    Missing fixture\n" for case in cases))
        result = self.run_shape("board-can")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("4 skipped", result.stdout)
        self.assertFalse(cleared.exists())

    def test_can_update_requires_new_readbacks_before_board_changes(self):
        resources = self.hil / "resources"
        resources.mkdir()
        for name in ("common.resource", "ground.resource"):
            shutil.copy(REPO / "tests/hil/resources" / name, resources)
        (resources / "Ground.py").write_text("class Ground:\n    pass\n")
        for name in ("__init__.robot", "fwu.robot"):
            shutil.copy(REPO / "tests/hil" / name, self.hil)
        (self.hil / "fwu").mkdir()
        touched = self.root / "touched"
        BootSelection.tool(resources / "clear-parameters.sh", f"echo clear >> {touched}")
        BootSelection.tool(resources / "refill-attempts.sh", "true")
        BootSelection.tool(self.hil / "fwu/can-images.sh",
                           f"echo install >> {touched}; echo 'CAN FWU IMAGES: NOT RUN'")
        output = self.root / "output"
        evidence = output / "fwu-can"
        evidence.mkdir(parents=True)
        env = dict(self.env, KFSW_HIL_SHAPE="board-can", KFSW_REPO_DIR=str(self.repo),
                   KFSW_MCUBOOT_KEY=str(self.hil / "catalog.yaml"))
        args = [sys.executable, "-m", "robot", "--outputdir", str(output),
                "--prerunmodifier", f"{REPO}/tools/hil/test_descriptions.py:{REPO}/tests/hil/catalog.yaml",
                "--test", "CAN Update Keeps Both Images Readable", str(self.hil)]
        for path in (None, str(evidence), ""):
            if path is not None:
                env["KFSW_FWU_CAN_OUTPUT"] = path
            result = subprocess.run(args, env=env, text=True, capture_output=True, timeout=15)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn("KFSW_FWU_CAN_OUTPUT", result.stdout)
            self.assertFalse(touched.exists())
        env["KFSW_FWU_CAN_OUTPUT"] = str(output / "fresh")
        result = subprocess.run(args, env=env, text=True, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(touched.read_text(), "clear\ninstall\n")

    def test_shape_and_id_both_limit_execution(self):
        BootSelection.tool(self.root / ".venv/bin/python", f'exec {shlex.quote(sys.executable)} "$@"')
        catalog = self.hil / "catalog.yaml"
        fixture = json.loads(catalog.read_text())["tests"][0]
        cases = [dict(fixture, id=name.lower(), test=name, tags=tags) for name, tags in (
            ("Safe", ["terminal", "storage"]), ("Other", ["terminal"]), ("Flash", ["physical", "can"]))]
        catalog.write_text(json.dumps({"tests": cases}))
        (self.hil / "empty.robot").write_text(
            "*** Test Cases ***\nSafe\n    No Operation\nOther\n    Fail\nFlash\n    Fail\n")
        for args in (["--include", "storage", "--include", "can"], ["--id", "safe"]):
            with self.subTest(args=args):
                plan = self.run_shape("--plan", "terminal", *args)
                self.assertEqual(plan.returncode, 0, plan.stdout + plan.stderr)
                self.assertEqual(yaml.safe_load(plan.stdout)["test_count"], 1)
                result = self.run_shape("terminal", *args)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("1 test, 1 passed", result.stdout)
                report = ElementTree.parse(self.root / "output/output.xml")
                test, = report.findall(".//test")
                self.assertEqual(test.get("name"), "Safe")
                tags = {tag.text for tag in test.findall("tag")}
                self.assertEqual("kfsw:selected" in tags, "--id" in args)
        bench = self.root / "touched"
        BootSelection.tool(self.hil / "preflight.sh", f"touch {bench}; exit 1")
        for args in (["--id", "flash"], ["--id", "safe", "--exclude", "storage"],
                     ["--id", "safe", "--id", "safe"], ["--id", "safe", "--id", "missing"]):
            result = self.run_shape("terminal", *args)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(bench.exists())

    def test_physical_shapes_protect_fixture_tags_before_preflight(self):
        bench = self.root / "touched"
        BootSelection.tool(self.hil / "preflight.sh", f"touch {bench}; exit 1")
        flags = self.root / "robot.args"
        flags.write_text("--settag -needs-*\n")
        for shape, args, options in (
            ("board", ["--settag=-physical"], ""),
            ("board-uart", ["--id", "fixture", "-G", "-destructive"], ""),
            ("board-can", ["--argumentfile", str(flags)], ""),
            ("radio", [], "--SetTag -physical"),
        ):
            with self.subTest(shape=shape):
                self.env["ROBOT_OPTIONS"] = options
                result = self.run_shape(shape, *args)
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertIn("--settag", result.stderr)
                self.assertFalse(bench.exists())

    def test_terminal_plan_selects_exact_tmux_case(self):
        runner = REPO / "tests/hil/run.sh"
        result = subprocess.run([str(runner), "--plan", "terminal", "--id", "terminal.storage"],
                                env=self.env, text=True, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        plan = yaml.safe_load(result.stdout)
        self.assertEqual(plan["test_count"], 1)
        batch, = plan["batches"]
        self.assertTrue(batch["tmux"])
        self.assertFalse(batch["destructive"])
        self.assertEqual(batch["tests"][0]["id"], "terminal.storage")

    def test_uart_plan_includes_preflight_and_cable_target(self):
        result = subprocess.run([str(REPO / "tests/hil/run.sh"), "--plan", "board-uart"],
                                env=self.env, text=True, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        plan = yaml.safe_load(result.stdout)
        cases = {test["id"]: (set(batch["hardware"]), test["preconditions"])
                 for batch in plan["batches"] for test in batch["tests"]}
        for case in ("csp-iperf.bench-echo", "diagnostics.board-telemetry",
                     "firmware-batches.command-retry-board", "firmware-batches.utc-board",
                     "firmware-batches.journal-board", "uart.debug-shell-csp"):
            self.assertEqual(cases[case][0], {"nucleo-l496zg", "ftdi"}, case)
            self.assertIn("KFSW_FTDI_BOARD=nucleo_l496zg", " ".join(cases[case][1]), case)
        self.assertEqual(cases["uart.f746-csp"][0], {"nucleo-l496zg", "nucleo-f746zg", "ftdi"})
        self.assertIn("KFSW_FTDI_BOARD=nucleo_f746zg", " ".join(cases["uart.f746-csp"][1]))

    def test_uart_setup_runs_only_cases_for_the_wired_board(self):
        common = self.use_board_setup() / "common.resource"
        common.write_text(common.read_text().replace("/dev/serial/by-id/", f"{self.root}/"))
        console = self.root / "f746"
        console.touch()
        BootSelection.tool(self.hil / "preflight.sh", f"echo KFSW_F746_DEBUG_SERIAL={console}")
        # Use the shipped fixture tags with harmless test bodies on both boards.
        catalog = yaml.safe_load((REPO / "tests/hil/catalog.yaml").read_text())
        cases = [dict(case, suite="Empty", test=case["id"]) for case in catalog["tests"]
                 if case["id"] in ("firmware-batches.journal-board", "uart.f746-csp")]
        (self.hil / "catalog.yaml").write_text(yaml.safe_dump({"tests": cases}))
        (self.hil / "empty.robot").write_text(
            "*** Settings ***\nResource    resources/common.resource\n*** Test Cases ***\n"
            + "".join(f"{case['test']}\n    No Operation\n" for case in cases))
        for board, journal, uart in (("nucleo_l496zg", "PASS", "SKIP"), ("nucleo_f746zg", "SKIP", "PASS")):
            with self.subTest(board=board):
                self.env["KFSW_FTDI_BOARD"] = board
                result = self.run_shape("board-uart")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                report = ElementTree.parse(self.root / "output/output.xml")
                statuses = {test.get("name"): test.find("status").get("status")
                            for test in report.findall(".//test")}
                self.assertEqual(statuses, {"firmware-batches.journal-board": journal, "uart.f746-csp": uart})

    def test_robot_port_overrides_cannot_redirect_physical_cases(self):
        resources = self.use_board_setup()
        touched = self.root / "touched"
        BootSelection.tool(resources / "clear-parameters.sh", f"touch {touched}")
        BootSelection.tool(resources / "refill-attempts.sh", "true")
        BootSelection.tool(self.hil / "preflight.sh", """
echo KFSW_DEBUG_SERIAL=console
echo KFSW_F746_DEBUG_SERIAL=second
echo KFSW_FTDI_DEVICE=adapter
echo KFSW_DIAGNOSTICS_KISS=adapter
""")
        self.env.update(KFSW_DIAGNOSTICS_SHELL="console", KGROUND_HOLYBRO_DEVICE="radio")
        catalog = self.hil / "catalog.yaml"
        fixture = json.loads(catalog.read_text())["tests"][0]
        cases = [dict(fixture, id=name, test=name, destructive=True, tags=["physical", *tags])
                 for name, tags in (("batch", ["firmware-batches"]), ("telemetry", ["diagnostics"]),
                                    ("link", ["uart", "needs-ftdi"]), ("board", ["nucleo"]),
                                    ("mesh", ["can", "needs-f746"]), ("radio", ["holybro"]))]
        catalog.write_text(json.dumps({"tests": cases}))
        (self.hil / "empty.robot").write_text(
            "*** Settings ***\nResource    resources/common.resource\n*** Test Cases ***\n"
            + "".join(f"{case['test']}\n    Create File    {touched}\n" for case in cases))
        variables = self.root / "ports.yaml"
        for shape, case, port in (
            ("board-uart", "batch", "BATCH_SHELL"), ("board-uart", "batch", "BATCH_KISS"),
            ("board-uart", "telemetry", "BENCH_SHELL"), ("board-uart", "telemetry", "BENCH_KISS"),
            ("board-uart", "telemetry", "IPERF_DEVICE"), ("board-uart", "link", "FTDI_DEVICE"),
            ("board", "board", "DEBUG_SERIAL"), ("board-can", "mesh", "F746_DEBUG_SERIAL"),
            ("radio", "radio", "HOLYBRO_RADIO"),
        ):
            with self.subTest(port=port):
                variables.write_text(f"{port}: other\n")
                args = (["--variable", "batch shell:other"] if port == "BATCH_SHELL"
                        else ["--variablefile", str(variables)])
                result = self.run_shape(shape, "--id", case, *args)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn(f"{port} must match", result.stdout)
                self.assertFalse(touched.exists())
        variables.write_text("BATCH_SHELL: console\nBATCH_KISS: adapter\n")
        result = self.run_shape("board-uart", "--id", "batch", "--variablefile", str(variables),
                                "--variable", "unrelated:two words")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(touched.exists())

    def test_temperature_uses_named_profile_or_explicit_ci_image(self):
        root = self.root / "hosted images"
        selected = self.root / "selected"
        env = dict(self.env, KFSW_REPO_DIR=str(self.repo), KFSW_OUTPUT_ROOT=str(root))
        (self.repo / "tests/temperature-smoke.py").write_text(
            "import sys, pathlib\n"
            f"pathlib.Path({str(selected)!r}).write_text(sys.argv[2])\n"
            "print('TEMPERATURE RESULT: PASS')\n")
        args = [sys.executable, "-m", "robot", "--outputdir", str(self.root),
                "--test", "Temperature Clear Preserves The Alarm Threshold",
                str(REPO / "tests/hil/ground-services.robot")]
        for profile in ("linux+linux-temperature", "linux"):
            image = root / profile / "zephyr/zephyr.exe"
            image.parent.mkdir(parents=True)
            image.touch()
            if profile == "linux":
                env["KFSW_TEMPERATURE_IMAGE"] = str(image)
            result = subprocess.run(args, env=env, text=True, capture_output=True, timeout=20)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(selected.read_text(), str(image))
            selected.unlink()
        env["KFSW_TEMPERATURE_IMAGE"] = str(root / "missing")
        result = subprocess.run(args, env=env, text=True, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("build --profile linux-temperature", result.stdout)
        self.assertFalse(selected.exists())

    def test_terminal_teardown_allows_console_cleanup(self):
        helper = self.root / "console"
        marker = self.root / "closed"
        BootSelection.tool(helper, f"echo READY; cat >/dev/null; touch {marker}")
        task = self.root / "teardown.robot"
        task.write_text(
            "*** Settings ***\n"
            f"Resource    {REPO}/tests/hil/resources/terminal.resource\n"
            "Test Teardown    Close KFSW Terminal\n"
            "*** Test Cases ***\nClose\n"
            f"    TerminalRunner.Start Program    {helper}    wait_time=0\n"
            "    Wait Until Keyword Succeeds    3s    100ms    KFSW Terminal Output Should Contain    READY\n")
        env = dict(self.env, KFSW_REPO_DIR=str(REPO),
                   PYTHONPATH=str(REPO / "tests/platform/robot-terminal-runner/src"))
        result = subprocess.run([sys.executable, "-m", "robot", "--outputdir", str(self.root), str(task)],
                                env=env, text=True, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(marker.exists())

    def test_without_venv_uses_checking_python_for_robot(self):
        binary = self.root / ".venv/bin"
        fallback = self.root / "bin"
        fallback.mkdir()
        shutil.copy(binary / "python", fallback / "python3")
        shutil.copy(binary / "robot", fallback / "robot")
        (binary / "python").unlink()
        self.env["PATH"] = f"{fallback}:{self.env['PATH']}"
        result = self.run_shape("board", "--exclude", "destructive")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        args = json.loads(result.stdout.splitlines()[-1])
        self.assertIn(self.modifier, args)
        self.assertEqual(args[-3:-1], ["--exclude", "destructive"])

    def run_shape(self, *arguments):
        return subprocess.run([str(self.hil / "run.sh"), *arguments], env=self.env,
                              capture_output=True, text=True, timeout=15)

    def test_existing_shape_selections(self):
        selections = {
            "software": ["--exclude", "physical"],
            "terminal": ["--exclude", "NOTterminal", "--exclude", "physical"],
            "board": ["--exclude", "NOTphysicalANDnucleo", "--exclude", "can",
                      "--exclude", "uart", "--exclude", "fwu", "--exclude", "holybro"],
            "board-uart": ["--exclude", "NOTphysical", "--exclude",
                           "NOTuartORdiagnosticsORfirmware-batches",
                           "--exclude", "holybro", "--exclude", "can"],
            "board-can": ["--exclude", "NOTphysicalANDcan"],
            "radio": ["--exclude", "NOTphysicalANDholybro"],
        }
        for shape, selection in selections.items():
            with self.subTest(shape=shape):
                result = self.run_shape(shape, "--dryrun")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(json.loads(result.stdout.splitlines()[-1]),
                                 ["--outputdir", self.env["KFSW_ROBOT_OUT_DIR"],
                                  "--prerunmodifier", self.modifier,
                                  *selection, "--dryrun", str(self.hil)])

    def test_robot_options_pass_through(self):
        result = self.run_shape("--dryrun", "--include", "holybro")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout.splitlines()[-1]),
                         ["--outputdir", self.env["KFSW_ROBOT_OUT_DIR"],
                          "--prerunmodifier", self.modifier,
                          "--dryrun", "--include", "holybro", str(self.hil)])

    def test_unknown_shape_is_rejected(self):
        result = self.run_shape("unknown")
        self.assertEqual(result.returncode, 2)
        self.assertIn("is not a bench shape", result.stderr)

    def test_failed_preflight_does_not_run_robot(self):
        BootSelection.tool(self.hil / "preflight.sh", '[[ "$1" != --export ]]')
        result = self.run_shape("radio", "--dryrun")
        self.assertEqual(result.returncode, 1)
        self.assertNotIn("--outputdir", result.stdout)
        (self.hil / "preflight.sh").unlink()
        self.assertNotEqual(self.run_shape("board", "--dryrun").returncode, 0)


BANNER = "*** Booting Zephyr OS build v4.4.3 ***"
ARMED = "[INFO] Watchdog armed with a 8000 ms timeout"
MOUNTED = "[INFO] Storage mounted at /lfs"
BOOT = "[INFO] @BOOT sw=test board=nucleo_l496zg/stm32l496xx image=application unit=1"
READY = "[INFO] @READY uptime_ms=100"
STARTUP = (BANNER, ARMED, MOUNTED, BOOT, READY)


class BoardComposition(unittest.TestCase):
    def test_can_profiles_and_unsupported_compositions(self):
        with tempfile.TemporaryDirectory(prefix="kfsw-board-selection-") as work:
            repo = Path(work)
            resources = repo / "tests/hil/resources"
            resources.mkdir(parents=True)
            shutil.copy(REPO / "tests/hil/resources/board.sh", resources)
            (repo / "tools").mkdir()
            (repo / "tools/_common.sh").write_text(
                'KFSW_REPO_DIR="$FIXTURE_REPO"\n'
                'KFSW_STLINK_SERIAL=fixture-probe\n')
            env = fixture_environment()
            env["FIXTURE_REPO"] = str(repo)
            for board, composition, reason in (
                ("nucleo_l496zg", "limits-can", "debug serial must name"),
                ("nucleo_f746zg", "limits-can", "no filesystem composition"),
                ("nucleo_f746zg", "scrub", "no scrub MCUboot layout"),
            ):
                with self.subTest(board=board, composition=composition):
                    result = subprocess.run(
                        ["bash", "-c", 'source "$1"; hil_board "$2" "$3"; '
                         'status=$?; printf "%s\\n" "$status" "$hil_board_reason" '
                         '"$hil_board_conf" "$hil_board_overlay"',
                         "selection", str(resources / "board.sh"), board, composition],
                        env=env, capture_output=True, text=True, timeout=5)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    lines = result.stdout.splitlines()
                    self.assertEqual(lines[0], "1")
                    self.assertIn(reason, lines[1])
                    if board == "nucleo_l496zg":
                        profiles = repo / "config/profiles"
                        self.assertEqual(lines[2],
                                         f"{profiles}/nucleo-can.conf;"
                                         f"{profiles}/nucleo-limits-can.conf")
                        self.assertEqual(lines[3], f"{profiles}/nucleo-can.overlay")
                    else:
                        self.assertEqual(lines[2:], ["", ""])


class BootSelection(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="kfsw-hil-test-")
        self.addCleanup(self.work.cleanup)
        self.root = Path(self.work.name)
        self.repo = self.root / "k-fsw"
        (self.repo / "tests").mkdir(parents=True)
        (self.repo / "tools").mkdir()
        shutil.copy(REPO / "tests/hil-smoke.sh", self.repo / "tests")
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.serial = self.root / "console"
        self.console(*STARTUP)
        self.config = self.root / "config"
        self.config.write_text('CONFIG_BOARD_TARGET="nucleo_l496zg/stm32l496xx"\n'
                               'CONFIG_KFSW_WATCHDOG_AUTO_START=y\nCONFIG_KFSW_STORAGE=y\n')
        self.calls = self.root / "calls"
        self.env = dict(fixture_environment(), PATH=f"{self.bin}:{os.environ['PATH']}",
                        FIXTURE_ROOT=str(self.root), BOOT_KIND="plain")
        (self.repo / "tools/_common.sh").write_text('''
KFSW_ROOT="$FIXTURE_ROOT"
KFSW_REPO_DIR="$KFSW_ROOT/k-fsw"
export KFSW_BUILD_DIR="${KFSW_BUILD_DIR:-$KFSW_ROOT/build}"
ZEPHYR_BASE="$KFSW_ROOT/zephyr"
ZEPHYR_BOARD=nucleo_l496zg
KFSW_SERIAL="$KFSW_ROOT/console"
KFSW_SERIAL_BAUD=115200
KFSW_STLINK_USB_ID=0483:374b
KFSW_STLINK_SERIAL=fixture-probe
kfsw_west_flash() { echo "flash $*" >>"$FIXTURE_ROOT/calls"; }
''')
        self.tool(self.repo / "tools/build.sh", '''
printf 'build %s sysbuild=%s conf=%s overlays=%s key=%s\n' "$*" \\
    "${KFSW_SYSBUILD:-}" "${KFSW_EXTRA_CONF_FILE:-}" \\
    "${KFSW_EXTRA_DTC_OVERLAY_FILE:-}" "${KFSW_MCUBOOT_KEY:+set}" >>"$FIXTURE_ROOT/calls"
image="$KFSW_BUILD_DIR/zephyr"
[[ -z "${KFSW_SYSBUILD:-}" ]] || image="$KFSW_BUILD_DIR/app/zephyr"
mkdir -p "$image"
[[ ! -f "$FIXTURE_ROOT/config" ]] || cp "$FIXTURE_ROOT/config" "$image/.config"
''')
        self.tool(self.bin / "lsusb", "echo 0483:374b")
        self.tool(self.bin / "stty", "exit 0")
        self.tool(self.bin / "sleep", "exec /bin/sleep 0.02")
        self.tool(self.bin / "openocd", '''
echo "probe $*" >>"$FIXTURE_ROOT/calls"
[[ "$BOOT_KIND" == error ]] && exit 1
for arg in "$@"; do
    if [[ "$arg" == dump_image* ]]; then
        read -r _ destination _ _ <<<"$arg"
        [[ "$BOOT_KIND" == short ]] && size=8 || size=65536
        head -c "$size" /dev/zero >"$destination"
        if [[ "$BOOT_KIND" == mcuboot ]]; then
            printf '*** Booting MCUboot v2 ***' | dd of="$destination" conv=notrunc status=none
        fi
    fi
done
exit 0
''')

    @staticmethod
    def tool(path, body):
        path.write_text("#!/usr/bin/env bash\nset -eu\n" + body + "\n")
        path.chmod(0o755)

    def console(self, *lines):
        # The board colours each log line and ends it with a carriage return.
        self.serial.write_bytes(b"\xff\x00" + "".join(
            f"\033[37m{line}\033[0m\r\n" for line in lines).encode())

    def assert_refused(self, expected, *lines):
        self.console(*lines)
        result, _ = self.run_smoke()
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("HIL RESULT: FAIL", result.stdout)
        self.assertNotIn("HIL RESULT: PASS", result.stdout)
        self.assertIn(expected, result.stdout)

    def run_smoke(self):
        result = subprocess.run([str(self.repo / "tests/hil-smoke.sh")],
                                env=self.env, text=True, errors="replace",
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=10)
        calls = self.calls.read_text() if self.calls.exists() else ""
        return result, calls

    def test_plain(self):
        result, calls = self.run_smoke()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("Boot image: plain", result.stdout)
        self.assertNotIn("--domain", calls)
        self.assertIn("adapter serial fixture-probe", calls)

    def test_signed_application_only(self):
        self.env["BOOT_KIND"] = "mcuboot"
        key = self.root / "fixture-key"
        key.touch()
        self.env["KFSW_MCUBOOT_KEY"] = str(key)
        result, calls = self.run_smoke()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("Boot image: signed", result.stdout)
        self.assertIn("--domain app", calls)
        self.assertIn("sysbuild=1", calls)
        self.assertIn("nucleo-mcuboot-fwu.conf", calls)
        self.assertIn("nucleo-mcuboot-flash.overlay", calls)

    def test_missing_key_does_not_build_or_flash(self):
        self.env["BOOT_KIND"] = "mcuboot"
        result, calls = self.run_smoke()
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("set KFSW_MCUBOOT_KEY", result.stdout)
        self.assertNotIn("build ", calls)
        self.assertNotIn("flash ", calls)

    def test_probe_failures_do_not_build_or_flash(self):
        for kind in ("error", "short"):
            with self.subTest(kind=kind):
                self.calls.unlink(missing_ok=True)
                self.env["BOOT_KIND"] = kind
                result, calls = self.run_smoke()
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertNotIn("build ", calls)
                self.assertNotIn("flash ", calls)

    def test_startup_evidence_is_complete_and_from_one_boot(self):
        cases = {
            "no output": ((), "nothing answered"),
            "no banner": (STARTUP[1:], "Zephyr banner: seen 0 times"),
            "no watchdog": ((BANNER, MOUNTED, BOOT, READY), "watchdog armed: seen 0 times"),
            "no storage": ((BANNER, ARMED, BOOT, READY), "storage mounted: seen 0 times"),
            "no ready": (STARTUP[:-1], "@READY: seen 0 times"),
            "late watchdog": ((BANNER, MOUNTED, ARMED, BOOT, READY),
                              "storage mounted came before watchdog armed"),
            "ready before boot": ((BANNER, ARMED, MOUNTED, READY, BOOT),
                                  "@READY came before @BOOT"),
            "two boots": (STARTUP * 2, "@READY: seen 2 times"),
            "repeated ready": ((*STARTUP, READY), "@READY: seen 2 times"),
            "restart after storage": ((BANNER, ARMED, MOUNTED, BANNER, BOOT, READY),
                                      "Zephyr banner: seen 2 times"),
            "restart after ready": ((*STARTUP, BANNER), "Zephyr banner: seen 2 times"),
            "wrong board": ((BANNER, ARMED, MOUNTED, BOOT.replace("l496", "f746"), READY),
                            "nucleo_f746zg/stm32f746xx answered"),
            "longer board name": ((BANNER, ARMED, MOUNTED, BOOT.replace("l496xx", "l496xx_other"),
                                   READY), "l496xx_other answered"),
        }
        for name, (lines, expected) in cases.items():
            with self.subTest(name):
                self.assert_refused(expected, *lines)

    def test_uptime_is_numeric_and_within_the_ceiling(self):
        for uptime, expected in (("", "no valid uptime_ms"), (" uptime_ms=", "no valid uptime_ms"),
                                 (" uptime_ms=-5", "no valid uptime_ms"),
                                 (" uptime_ms=12x", "no valid uptime_ms"),
                                 (" uptime_ms=99999999999999999999", "no valid uptime_ms"),
                                 (" uptime_ms=2001", "over the 2000 ms ceiling")):
            with self.subTest(uptime=uptime):
                self.assert_refused(expected, *STARTUP[:-1], "[INFO] @READY" + uptime)
        self.console(*STARTUP[:-1], "[INFO] @READY uptime_ms=2000")
        result, _ = self.run_smoke()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("ready in 2000 ms, ceiling 2000 ms", result.stdout)

    def test_invalid_ceiling_stops_before_hardware(self):
        for ceiling in ("0", "-1", "2s", "08", "99999999999999999999"):
            with self.subTest(ceiling=ceiling):
                self.env["KFSW_BOOT_CEILING_MS"] = ceiling
                result, calls = self.run_smoke()
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("KFSW_BOOT_CEILING_MS", result.stdout)
                self.assertEqual(calls, "")

    def test_configuration_selects_the_required_lines(self):
        self.config.write_text('CONFIG_BOARD_TARGET="nucleo_l496zg/stm32l496xx"\n'
                               '# CONFIG_KFSW_STORAGE is not set\n')
        self.console(BANNER, BOOT, READY)
        result, _ = self.run_smoke()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("arms no watchdog", result.stdout)
        self.assertIn("mounts no storage", result.stdout)
        self.assert_refused("watchdog armed: seen 1 times, expected 0", *STARTUP)

    def test_missing_configuration_does_not_flash(self):
        for text in (None, "CONFIG_KFSW_STORAGE=y\n"):
            with self.subTest(text=text):
                self.calls.unlink(missing_ok=True)
                self.config.unlink() if text is None else self.config.write_text(text)
                result, calls = self.run_smoke()
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("no CONFIG_BOARD_TARGET", result.stdout)
                self.assertNotIn("flash ", calls)

    def test_measurements_use_the_preflight_console_and_bus(self):
        directory = Path("tests/hil/stm32/nucleo-l496zg")
        (self.repo / directory).mkdir(parents=True)
        fixture_board(self.repo, self.root / "by-id")
        other = self.root / "other"
        other.touch()
        bench = self.repo / directory / "can-bench.env"
        bench.write_text("KFSW_CAN_INTERFACE=can1\nKFSW_CAN_GROUND_NODE=20\n")
        self.tool(self.bin / "python3", 'echo "console=$2 ground=${3:-}"')
        self.tool(self.bin / "ip", 'echo "$*" >>"$FIXTURE_ROOT/calls"; exit 1')
        self.tool(self.bin / "sudo", "exit 99")
        self.env.update(KFSW_DEBUG_SERIAL=str(self.serial), KFSW_NUCLEO_CONSOLE=str(other),
                        KFSW_CAN_INTERFACE="can1")
        for name in ("stack-margin.sh", "can-tx-accounting.sh"):
            script = self.repo / directory / name
            shutil.copy(REPO / directory / name, script)
            for shape, expected in (("", other), ("board-can", self.serial)):
                with self.subTest(name=name, shape=shape):
                    result = subprocess.run([str(script)], env=dict(self.env, KFSW_HIL_SHAPE=shape),
                                            text=True, capture_output=True, timeout=5)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn(f"console={expected} ", result.stdout)
                    if name == "can-tx-accounting.sh":
                        self.assertIn("ground=20", result.stdout)
                        self.assertEqual(self.calls.read_text(), "link show can1\n")
                        self.calls.unlink()

    def test_reset_smokes_flash_the_build_they_checked(self):
        directory = Path("tests/hil/stm32/nucleo-l496zg")
        (self.repo / directory).mkdir(parents=True)
        self.config.write_text("CONFIG_RTC=y\nCONFIG_KFSW_LASTWORDS=y\n"
                               "CONFIG_KFSW_LOG_HISTORY=y\nCONFIG_KFSW_LOG_HISTORY_RETAINED=y\n")
        self.tool(self.bin / "timeout", "exit 0")
        with (self.repo / "tools/_common.sh").open("a") as common:
            common.write('kfsw_west_flash() { echo "flash $*" >>"$FIXTURE_ROOT/calls"; return 1; }\n')
        for name in ("clock-smoke.sh", "diagnostics-reset-smoke.sh"):
            with self.subTest(name=name):
                script = self.repo / directory / name
                shutil.copy(REPO / directory / name, script)
                build = self.root / "isolated" / name
                self.calls.unlink(missing_ok=True)
                result = subprocess.run([str(script)], env=dict(self.env, KFSW_BUILD_DIR=str(build)),
                                        text=True, capture_output=True, timeout=5)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(f"flash -d {build} --runner openocd", self.calls.read_text())

    def test_full_erase_and_install_require_the_selected_probe(self):
        ports = self.root / "by-id"
        ports.mkdir()
        fixture_board(self.repo, ports)
        radio = ports / "radio"
        radio.symlink_to(fixture_port(self))
        default_key = self.root / "bootloader/mcuboot/root-ec-p256.pem"
        default_key.parent.mkdir(parents=True)
        default_key.touch()
        self.tool(self.repo / "tools/build.sh", '''
mkdir -p "$KFSW_BUILD_DIR/app/zephyr"
touch "$KFSW_BUILD_DIR/app/zephyr/zephyr.signed.bin"
''')
        for command in ("git", "socat", "timeout"):
            self.tool(self.bin / command, "exit 0")
        self.tool(self.bin / "python3", '''
if [[ "$1" != -c && "$2" == verify && "$4" == "$KFSW_MCUBOOT_KEY" && -z "${INVALID_KEY:-}" ]]; then
    echo "correctly validated"
fi
''')
        self.tool(self.bin / "openocd", '''
echo "$*" >>"$FIXTURE_ROOT/calls"
[[ "$*" != *"flash write_image"* ]]
''')
        for name in ("fwu/fwu-over-radio.sh", "mcuboot/rollback.sh"):
            script = self.repo / "tests/hil" / name
            script.parent.mkdir(parents=True)
            script.write_text((REPO / "tests/hil" / name).read_text().replace("/dev/serial/by-id", str(ports)))
            for probe in ("other", "fixture-probe"):
                with self.subTest(name=name, probe=probe):
                    self.calls.unlink(missing_ok=True)
                    console = ports / f"usb-STLink_{probe}-if02"
                    if not console.exists():
                        console.symlink_to(fixture_port(self))
                    env = dict(self.env, KFSW_DEBUG_SERIAL=str(console), KGROUND_HOLYBRO_DEVICE=str(radio),
                               KFSW_MCUBOOT_KEY=str(self.config))
                    result = subprocess.run(["bash", str(script)], env=env, text=True, capture_output=True, timeout=5)
                    self.assertNotEqual(result.returncode, 0)
                    if probe == "other":
                        self.assertFalse(self.calls.exists(), result.stderr)
                        continue
                    calls = self.calls.read_text().splitlines()
                    self.assertEqual(len(calls), 2)
                    self.assertIn("flash erase_sector", calls[0])
                    self.assertIn("flash write_image", calls[1])
                    for call in calls:
                        self.assertIn("-c adapter serial fixture-probe -c init", call)
                    if name == "mcuboot/rollback.sh":
                        self.calls.unlink()
                        result = subprocess.run(["bash", str(script)], env=dict(env, INVALID_KEY="1"),
                                                text=True, capture_output=True, timeout=5)
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("does NOT verify", result.stderr)
                        self.assertFalse(self.calls.exists())

    def test_uart_target_build_and_storage_selection(self):
        shutil.copy(REPO / "tests/uart-csp-smoke.sh", self.repo / "tests")
        (self.repo / "tests/support").mkdir()
        shutil.copy(REPO / "tests/support/csp-debug-checks.sh", self.repo / "tests/support")
        with (self.repo / "tools/_common.sh").open("a") as common:
            common.write('export KFSW_ROOT KFSW_BUILD_DIR\n')
        ftdi = self.root / "ftdi"
        ftdi.touch()
        self.tool(self.bin / "socat", "exit 0")
        self.tool(self.bin / "stty", "exit 77")
        self.tool(self.bin / "udevadm", '''
if [[ "$*" == *ftdi* ]]; then
    printf 'ID_VENDOR_ID=0403\\nID_MODEL_ID=6001\\n'
else
    printf 'ID_VENDOR_ID=0483\\nID_MODEL=STM32_STLink\\n'
fi
''')
        self.tool(self.bin / "readlink", '''
case "$*" in
    *ftdi*) echo /dev/ttyUSB-fixture ;;
    *console*) echo /dev/ttyACM-fixture ;;
    *) exec /usr/bin/readlink "$@" ;;
esac
''')
        self.tool(self.repo / "tools/build.sh", '''
echo "build $* conf=${KFSW_EXTRA_CONF_FILE:-} overlays=${KFSW_EXTRA_DTC_OVERLAY_FILE:-}" >>"$FIXTURE_ROOT/calls"
mkdir -p "$KFSW_BUILD_DIR/zephyr"
if [[ "$1" == linux ]]; then
    printf '#!/bin/sh\\nexit 0\\n' >"$KFSW_BUILD_DIR/zephyr/zephyr.exe"
    chmod +x "$KFSW_BUILD_DIR/zephyr/zephyr.exe"
elif [[ "$1" == nucleo_f746zg ]]; then
    printf 'CONFIG_KFSW_DEBUG_SHELL=y\\nCONFIG_KFSW_CSP_ADDRESS=3\\nCONFIG_BOARD_TARGET="nucleo_f746zg"\\n# CONFIG_KFSW_STORAGE is not set\\n' >"$KFSW_BUILD_DIR/zephyr/.config"
else
    printf 'CONFIG_KFSW_DEBUG_SHELL=y\\nCONFIG_KFSW_CSP_ADDRESS=2\\nCONFIG_BOARD_TARGET="nucleo_l496zg/stm32l496xx"\\nCONFIG_KFSW_STORAGE=y\\n' >"$KFSW_BUILD_DIR/zephyr/.config"
fi
''')
        for target in (None, "nucleo_f746zg"):
            with self.subTest(target=target):
                self.calls.unlink(missing_ok=True)
                # The cable is declared, not detected: say it is on whichever
                # board this case is about.
                self.env["KFSW_FTDI_BOARD"] = target or "nucleo_l496zg"
                args = [str(self.repo / "tests/uart-csp-smoke.sh"), "--ftdi", str(ftdi)]
                if target:
                    args += ["--target", target]
                result = subprocess.run(args, env=self.env, text=True,
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        timeout=10)
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("cannot read ST-LINK UART settings", result.stdout)
                self.assertTrue((self.root / "build/linux/zephyr/zephyr.exe").is_file())
                calls = self.calls.read_text()
                if target:
                    self.assertIn("f746-uart.conf", calls)
                    self.assertIn("f746-uart.overlay", calls)
                    self.assertIn("SKIP: storage info", result.stdout)
                else:
                    self.assertIn("build nucleo_l496zg", calls)
                    self.assertNotIn("SKIP: storage info", result.stdout)


class GoldenAuto(unittest.TestCase):
    """Run the whole script with every board, build and flash command replaced."""

    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="kfsw-golden-auto-")
        self.addCleanup(self.work.cleanup)
        self.root = Path(self.work.name)
        hil = self.root / "k-fsw/tests/hil"
        tools = self.root / "k-fsw/tools"
        key = self.root / "home/.config/kfsw/mcuboot-signing-key.pem"
        binary = self.root / "bin"
        for directory in (hil / "stm32/nucleo-l496zg", tools, key.parent, binary):
            directory.mkdir(parents=True)
        key.touch()
        self.script = hil / "golden-auto-smoke.sh"
        shutil.copy(REPO / "tests/hil/golden-auto-smoke.sh", self.script)
        self.bench = hil / "stm32/nucleo-l496zg/can-bench.env"
        self.bench.touch()
        ports = self.root / "by-id"
        ports.mkdir()
        fixture_board(self.root / "k-fsw", ports)
        self.console = ports / "usb-STLink_fixture-probe-if02"
        self.console.symlink_to(fixture_port(self))
        for tool in (tools / "build.sh", tools / "golden.sh", binary / "west", binary / "openocd"):
            BootSelection.tool(tool, "exit 0")
        # Called as "-c ..." for the pyserial check, "- console commands wait" for
        # an exchange and "- console wait" for a boot capture.
        BootSelection.tool(binary / "python3", r'''
[[ "$1" != -c ]] || exit 0
case "$#:$3" in
    4:mcuboot*) echo "confirmed: 1" ;;
    4:"golden status") printf "$GOLDEN_REPLY" ;;
    4:"golden attempts 1") echo "attempts left: 1 of 3" ;;
    3:*) echo "@READY left=0 image=golden reason=1" ;;
    *) exit 99 ;;
esac
''')
        self.env = fixture_environment()
        self.env.update(PATH=f"{binary}:{os.environ['PATH']}", HOME=str(self.root / "home"),
                        KFSW_STLINK_SERIAL="fixture-probe")

    def run_script(self, reply):
        self.env["GOLDEN_REPLY"] = "golden status\\r\\nreason=0 entries=0\\r\\n" + reply
        return subprocess.run([str(self.script), str(self.root / "evidence")], env=self.env,
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              timeout=10)

    def test_conflicting_private_devices_stop_before_build_or_flash(self):
        self.env.update(KFSW_HIL_SHAPE="board", KFSW_DEBUG_SERIAL=str(self.console),
                        KFSW_L496_STLINK="fixture-probe", KFSW_F746_STLINK="fixture-f746",
                        KFSW_F746_DEBUG_SERIAL="f746-console", KFSW_CAN_INTERFACE="can1")
        marker = self.root / "touched"
        for command in ("k-fsw/tools/build.sh", "k-fsw/tools/golden.sh", "bin/west", "bin/openocd"):
            BootSelection.tool(self.root / command, f"touch {marker}; exit 99")
        for name in ("KFSW_CAN_INTERFACE", "KFSW_STLINK_SERIAL", "KFSW_L496_STLINK", "KFSW_F746_STLINK",
                     "KFSW_DEBUG_SERIAL", "KFSW_F746_DEBUG_SERIAL"):
            with self.subTest(name=name):
                settings = f"{name}=other\n"
                self.bench.write_text(settings)
                result = self.run_script("")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(f"changes the selected {name}", result.stdout)
                self.assertFalse(marker.exists())
                self.assertEqual(self.bench.read_text(), settings)

    def test_named_run_does_not_replace_a_missing_console(self):
        self.env.update(KFSW_HIL_SHAPE="board", KFSW_DEBUG_SERIAL=str(self.console))
        result = self.run_script(r"recovery image: present\r\n")
        self.assertIn("GOLDEN AUTO RESULT: PASS", result.stdout)
        self.env["KFSW_DEBUG_SERIAL"] = str(self.root / "missing")
        result = self.run_script(r"recovery image: present\r\n")
        self.assertIn("NOT RUN - no matching L496 console", result.stdout)

    def test_only_a_present_recovery_image_is_accepted(self):
        for reply in (r"recovery image: present\r\nkfsw:~$ ", r"\033[mrecovery image: present\033[0m\r\n"):
            with self.subTest(reply=reply):
                result = self.run_script(reply)
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertIn("GOLDEN AUTO RESULT: PASS", result.stdout)
        for reply in (r"recovery image: absent\r\n", r"recovery image: \r\n", "",
                      r"recovery image: presentation\r\n", r"golden: 4096 bytes present\r\n"):
            with self.subTest(reply=reply):
                result = self.run_script(reply)
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("no recovery image reported", result.stdout)
                self.assertNotIn("PASS", result.stdout)


class Preflight(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="kfsw-preflight-")
        self.addCleanup(self.work.cleanup)
        self.root = Path(self.work.name)
        self.repo = self.root / "k-fsw"
        (self.repo / "tests/hil").mkdir(parents=True)
        (self.repo / "config/targets").mkdir(parents=True)
        # Discovery in these tests must never inspect the host's actual USB inventory.
        shutil.copy(REPO / "tests/hil/shapes.sh", self.repo / "tests/hil")
        preflight = self.repo / "tests/hil/preflight.sh"
        source = (REPO / "tests/hil/preflight.sh").read_text()
        source = source.replace("/dev/tty", f"{self.root}/dev/tty").replace("/sys/bus", f"{self.root}/sys/bus")
        preflight.write_text(source.replace("/dev/serial/by-id", f"{self.root}/dev/serial/by-id"))
        preflight.chmod(0o755)
        for board in ("nucleo_l496zg", "nucleo_f746zg"):
            (self.repo / f"config/targets/{board}.env").write_text(
                "KFSW_STLINK_USB_ID=0483:374b\nKFSW_STLINK_SERIAL=fixture-probe\n")
        self.bin = self.root / "bin"
        self.bin.mkdir()
        BootSelection.tool(self.bin / "robot", "exit 0")
        BootSelection.tool(self.bin / "ip", "exit 1")
        BootSelection.tool(self.bin / "udevadm", "exit 1")
        BootSelection.tool(self.bin / "lsusb", "echo '  iSerial 3 fixture-probe'")
        self.device = fixture_port(self)
        self.by_id = self.root / "dev/serial/by-id"
        self.by_id.mkdir(parents=True)
        fixture_board(self.repo, self.by_id)
        self.console = self.by_id / "usb-STMicroelectronics_STM32_STLink_fixture-probe-if02"
        self.console.symlink_to(fixture_port(self))
        radio = self.by_id / "radio"
        radio.symlink_to(fixture_port(self))
        self.env = fixture_environment()
        self.env.update(PATH=f"{self.bin}:{os.environ['PATH']}", HOME=str(self.root),
                        KFSW_DEBUG_SERIAL=str(self.console), KFSW_FTDI_DEVICE=self.device,
                        KFSW_RADIO_SERIAL=str(radio), KGROUND_HOLYBRO_DEVICE=str(radio))

    def run_preflight(self, *args):
        return subprocess.run([str(self.repo / "tests/hil/preflight.sh"), *args],
                              env=self.env, text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=5)

    def test_valid_devices_and_probe(self):
        for shape in ("software", "board", "board-uart", "radio"):
            with self.subTest(shape=shape):
                result = self.run_preflight(shape)
                self.assertEqual(result.returncode, 0, result.stdout)

    def test_direct_ftdi_uart_is_not_a_radio(self):
        self.env.pop("KFSW_RADIO_SERIAL")
        self.assertEqual(self.run_preflight("board-uart").returncode, 0)
        result = self.run_preflight("radio")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("KFSW_RADIO_SERIAL", result.stdout)
        exported = self.run_preflight("--export")
        self.assertNotIn("KFSW_RADIO_SERIAL=", exported.stdout)
        self.assertIn("KFSW_FTDI_DEVICE=", exported.stdout)

    def test_radio_requires_explicit_matching_device(self):
        result = self.run_preflight("--export", "radio")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertNotIn("KGROUND_HOLYBRO_DEVICE=", result.stdout)
        for path in ("", "/missing", str(self.console)):
            self.env["KGROUND_HOLYBRO_DEVICE"] = path
            result = self.run_preflight("--export", "radio")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("same radio", result.stdout)

    def test_hosted_export_does_not_query_usb(self):
        queried = self.root / "queried"
        BootSelection.tool(self.bin / "lsusb", f"touch {queried}")
        result = self.run_preflight("--export", "software")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertFalse(queried.exists())
        self.assertNotIn("KFSW_DEBUG_SERIAL=", result.stdout)

    def test_invalid_overrides(self):
        ordinary = self.root / "ordinary"
        ordinary.touch()
        missing = self.root / "missing"
        dangling = self.root / "dangling"
        dangling.symlink_to(missing)
        for variable, shape in (("KFSW_DEBUG_SERIAL", "board"),
                                ("KFSW_FTDI_DEVICE", "board-uart"),
                                ("KFSW_F746_DEBUG_SERIAL", "board-uart"),
                                ("KFSW_RADIO_SERIAL", "radio")):
            original = self.env.copy()
            for path in (ordinary, missing, dangling):
                with self.subTest(variable=variable, path=path):
                    self.env[variable] = str(path)
                    result = self.run_preflight(shape)
                    self.assertEqual(result.returncode, 1, result.stdout)
                    self.assertIn(variable, result.stdout)
                    self.assertIn("live character device", result.stdout)
                    self.assertIn("USB", result.stdout)
            self.env = original

    def test_console_must_match_selected_probe(self):
        other = self.by_id / "usb-STMicroelectronics_STM32_STLink_other-fixture-probe-if02"
        other.symlink_to(self.device)
        for device in (self.device, other):
            self.env["KFSW_DEBUG_SERIAL"] = str(device)
            result = self.run_preflight("--export", "board")
            self.assertEqual(result.returncode, 1, result.stdout)
            self.assertIn("KFSW_DEBUG_SERIAL", result.stdout)
            self.assertNotIn("KFSW_STLINK_SERIAL=", result.stdout)

    def test_adapter_cannot_alias_debug_console(self):
        for shape, variable in (("board-uart", "KFSW_FTDI_DEVICE"), ("radio", "KFSW_RADIO_SERIAL")):
            self.env[variable] = str(self.console.resolve())
            result = self.run_preflight("--export", shape)
            self.assertEqual(result.returncode, 1, result.stdout)
            self.assertIn(f"{variable} cannot share", result.stdout)
            self.env[variable] = self.device

    def test_diagnostics_ports_match_the_selected_board_and_ftdi(self):
        self.env.update(KFSW_DIAGNOSTICS_KISS=self.device, KFSW_DIAGNOSTICS_SHELL=str(self.console.resolve()))
        result = self.run_preflight("--export", "board-uart")
        self.assertEqual(result.returncode, 0, result.stdout)
        for name, wrong in (("KFSW_DIAGNOSTICS_KISS", str(self.console)), ("KFSW_DIAGNOSTICS_SHELL", self.device)):
            with self.subTest(name=name), mock.patch.dict(self.env, {name: wrong}):
                result = self.run_preflight("--export", "board-uart")
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn(name, result.stdout)
                self.assertNotIn("KFSW_STLINK_SERIAL=", result.stdout)

    def test_uart_requires_a_known_target_and_its_console(self):
        for board, reason in (("nucleo_typo", "KFSW_FTDI_BOARD"),
                              ("nucleo_f746zg", "KFSW_F746_DEBUG_SERIAL")):
            with self.subTest(board=board):
                self.env["KFSW_FTDI_BOARD"] = board
                result = self.run_preflight("--export", "board-uart")
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn(reason, result.stdout)
                self.assertNotIn("KFSW_STLINK_SERIAL=", result.stdout)

    def test_f746_profile_probe_is_exported_with_its_console(self):
        (self.repo / "config/targets/nucleo_f746zg.env").write_text("KFSW_STLINK_SERIAL=second\n")
        port = self.by_id / "usb-STLink_second-if02"
        port.symlink_to(fixture_port(self))
        self.env.update(KFSW_FTDI_BOARD="nucleo_f746zg", KFSW_F746_DEBUG_SERIAL=str(port),
                        KFSW_DIAGNOSTICS_SHELL=str(port))
        result = self.run_preflight("--export", "board-uart")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("KFSW_F746_STLINK=second", result.stdout)
        self.assertIn(f"KFSW_F746_DEBUG_SERIAL={port}", result.stdout)
        self.console.unlink()
        result = self.run_preflight("--export", "board-uart")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("KFSW_DEBUG_SERIAL", result.stdout)

    def test_selected_probe_and_console_reach_can_install(self):
        # Stop _common.sh from picking up an outer workspace when TMPDIR is inside it.
        (self.root / ".west").mkdir()
        self.env["KFSW_STLINK_SERIAL"] = "selected-probe"
        selected = self.by_id / "usb-STMicroelectronics_STM32_STLink_selected-probe-if02"
        selected.symlink_to(self.console.resolve())
        self.env["KFSW_DEBUG_SERIAL"] = str(selected)
        BootSelection.tool(self.bin / "lsusb", "echo '  iSerial 3 selected-probe'")
        BootSelection.tool(self.bin / "ip", """
case "$*" in
    '-brief link show type can') echo 'can0 UP' ;;
    'link show can0' | '-details link show can0') echo 'can0: state UP qlen 1000' ;;
    *) exit 1 ;;
esac
""")
        result = self.run_preflight("--export", "board-can")
        self.assertEqual(result.returncode, 0, result.stdout)
        devices = dict(line.split("=", 1) for line in result.stdout.splitlines())
        # The profile deliberately names a different probe and console.
        with (self.repo / "config/targets/nucleo_l496zg.env").open("a") as profile:
            profile.write('KFSW_SERIAL=fixture-console\nKFSW_SERIAL_BAUD=115200\n')
        (self.repo / "tests/hil/fwu").mkdir()
        (self.repo / "tools").mkdir()
        for path in ("tools/_common.sh", "tests/hil/fwu/can-images.sh"):
            shutil.copy(REPO / path, self.repo / path)
        for cmd in ("bash", "dirname", "readlink", "mkdir"):
            (self.bin / cmd).symlink_to(shutil.which(cmd))
        BootSelection.tool(self.repo / "tools/build.sh", "exit 0")
        for cmd in ("openocd", "west"):
            BootSelection.tool(self.bin / cmd, f'echo "{cmd} $*"')
        BootSelection.tool(self.bin / "stty", 'echo "stty $*"; exit 71')
        key = self.root / "key"
        key.touch()
        env = dict(self.env, **devices)
        env.update(KFSW_HIL_SHAPE="board-can", KFSW_MCUBOOT_KEY=str(key),
                   KFSW_JOBS="1", PATH=str(self.bin))
        install = self.repo / "tests/hil/fwu/can-images.sh"
        result = subprocess.run([str(install), "install"], env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=5)
        self.assertEqual(result.returncode, 71, result.stdout)
        self.assertEqual(result.stdout.count("adapter serial selected-probe"), 2, result.stdout)
        self.assertIn(f"stty -F {selected} ", result.stdout)
        with (self.repo / "config/targets/nucleo_f746zg.env").open("a") as profile:
            profile.write('KFSW_SERIAL=f746-console\nKFSW_STLINK_SERIAL=f746-probe\n')
        # A generic L496 override must never reach an F746 or a non-HIL target.
        for target, shape, expected in (("nucleo_f746zg", "board-can", "f746-probe f746-console"),
                                        ("nucleo_l496zg", "", "fixture-probe fixture-console")):
            result = subprocess.run(
                ["bash", "-c", 'source "$1" "$2"; echo "$KFSW_STLINK_SERIAL $KFSW_SERIAL"',
                 "target", str(self.repo / "tools/_common.sh"), target],
                env=dict(env, KFSW_HIL_SHAPE=shape), capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), expected)

    def test_missing_or_wrong_probe(self):
        for output in ("", "  iSerial 3 another-board"):
            BootSelection.tool(self.bin / "lsusb", f"echo '{output}'")
            for shape in ("board", "board-uart", "board-can", "radio"):
                result = self.run_preflight(shape)
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("ST-LINK USB 0483:374b serial fixture-probe", result.stdout)
            self.assertEqual(self.run_preflight("software").returncode, 0)

    def test_probe_override_and_export(self):
        self.env["KFSW_STLINK_SERIAL"] = "selected-probe"
        self.env["KFSW_STLINK_USB_ID"] = "0483:374e"
        selected = self.by_id / "usb-STMicroelectronics_STM32_STLink_selected-probe-if02"
        selected.symlink_to(self.console.resolve())
        self.env["KFSW_DEBUG_SERIAL"] = str(selected)
        BootSelection.tool(self.bin / "lsusb", """
[[ "$*" == '-v -d 0483:374e' ]] || exit 1
echo '  iSerial 3 selected-probe'
""")
        result = self.run_preflight("board")
        self.assertEqual(result.returncode, 0, result.stdout)
        result = self.run_preflight("--export")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("KFSW_STLINK_SERIAL=selected-probe", result.stdout)
        self.env["KFSW_L496_STLINK"] = "selected-probe"
        self.env["KFSW_STLINK_SERIAL"] = "ignored-probe"
        self.assertEqual(self.run_preflight("board").returncode, 0)
        self.env.pop("KFSW_L496_STLINK")
        self.env["KFSW_STLINK_SERIAL"] = "absent-probe"
        self.assertEqual(self.run_preflight("board").returncode, 1)

    def test_unavailable_can(self):
        result = self.run_preflight("board-can")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("a CAN interface with a board on it", result.stdout)

    def test_explicit_non_can_interface_is_rejected(self):
        BootSelection.tool(self.bin / "ip", """
case "$*" in
    '-brief link show type can') echo 'can0 UP' ;;
    'link show eth0' | '-details link show eth0') echo 'eth0: state UP qlen 1000' ;;
    *) exit 1 ;;
esac
""")
        self.env["KFSW_CAN_INTERFACE"] = "eth0"
        result = self.run_preflight("--export", "board-can")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertNotIn("KFSW_CAN_INTERFACE=", result.stdout)

    def test_can_queue_length(self):
        for queue, expected in (("qlen 10", 1), ("qlen 1000", 0), ("qlen 2000", 0), ("", 1)):
            with self.subTest(queue=queue):
                BootSelection.tool(self.bin / "ip", f'''
case "$*" in
    '-brief link show type can') echo 'can0 UP' ;;
    'link show can0' | '-details link show can0') echo 'can0: state UP {queue}' ;;
    *) exit 1 ;;
esac
''')
                for override in (False, True):
                    if override:
                        self.env["KFSW_CAN_INTERFACE"] = "can0"
                    else:
                        self.env.pop("KFSW_CAN_INTERFACE", None)
                    result = self.run_preflight("board-can")
                    self.assertEqual(result.returncode, expected, result.stdout)
                    if expected:
                        self.assertIn("txqueuelen of at least 1000", result.stdout)
                        self.assertIn("can-up.sh 500000 normal", result.stdout)


class HostedCan(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="kfsw-hosted-can-")
        self.addCleanup(self.work.cleanup)
        root = Path(self.work.name)
        self.output = root / "images"
        self.smoke = root / "tests/can-smoke.sh"
        self.smoke.parent.mkdir()
        shutil.copy(REPO / "tests/can-smoke.sh", self.smoke)
        tools = root / "tools"
        tools.mkdir()
        self.calls = root / "calls"
        self.env = fixture_environment()
        self.env.update(KFSW_OUTPUT_ROOT=str(self.output), CALLS=str(self.calls),
                        PATH=f"{tools}:{self.env['PATH']}")
        BootSelection.tool(tools / "ip", 'echo ip >>"$CALLS"; exit 1')
        BootSelection.tool(tools / "build.sh", """
echo "${KFSW_BUILD_DIR##*/}" >>"$CALLS"
if [[ "${FAIL_BUILD:-}" == "${KFSW_BUILD_DIR##*/}" ]]; then exit 23; fi
mkdir -p "$KFSW_BUILD_DIR/zephyr"
touch "$KFSW_BUILD_DIR/zephyr/zephyr.exe"
chmod +x "$KFSW_BUILD_DIR/zephyr/zephyr.exe"
""")

    def invoke(self, *args):
        return subprocess.run([self.smoke, "--routes", *args], env=self.env,
                              capture_output=True, text=True, timeout=5)

    def test_build_only_needs_no_bus_and_checks_all_images(self):
        for _ in range(2):
            result = self.invoke("--build-only")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.calls.read_text().splitlines(),
                         ["linux-can-routes", "linux-can-routes-17", "linux-kiss-16"] * 2)

    def test_build_failure_stops_before_next_node(self):
        self.env["FAIL_BUILD"] = "linux-can-routes-17"
        self.assertEqual(self.invoke("--build-only").returncode, 23)
        self.assertEqual(self.calls.read_text().splitlines(),
                         ["linux-can-routes", "linux-can-routes-17"])

    def test_run_only_rejects_missing_image_before_bus_or_build(self):
        result = self.invoke("--run-only")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("linux-can-routes/zephyr/zephyr.exe", result.stdout)
        self.assertFalse(self.calls.exists())

    def test_run_only_reaches_bus_without_building_again(self):
        self.assertEqual(self.invoke("--build-only").returncode, 0)
        result = self.invoke("--run-only")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("is unavailable", result.stdout)
        self.assertEqual(self.calls.read_text().splitlines(),
                         ["linux-can-routes", "linux-can-routes-17", "linux-kiss-16", "ip"])

    def test_default_build_pins_station_and_resolves_relative_root(self):
        root = self.smoke.parents[1]
        self.env.update(KGROUND_STATION_DIR="/not-the-fixture", KGROUND_BUILD_ROOT="other",
                        KFSW_OUTPUT_ROOT="images")
        BootSelection.tool(root / "tools/k-ground", """
[[ "$KGROUND_STATION_DIR" == "$PWD/ground-station" ]]
[[ "$KGROUND_BUILD_ROOT" == "$PWD/images/k-ground" ]]
[[ "$KFSW_OUTPUT_ROOT" == "$PWD/images" ]]
image="$KGROUND_BUILD_ROOT/kfsw-gnd-can-node-17/zephyr/zephyr.exe"
mkdir -p "$(dirname "$image")"
touch "$image"
chmod +x "$image"
""")
        result = subprocess.run([self.smoke, "--build-only"], env=self.env, cwd=root,
                                capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def delayed_exchange(self):
        BootSelection.tool(self.smoke.parents[1] / "tools/ip", "exit 0")
        for path in ("tests/linux-can", "k-ground/kfsw-gnd-can-node-17"):
            image = self.output / path / "zephyr/zephyr.exe"
            image.parent.mkdir(parents=True)
            BootSelection.tool(image, """
echo '@READY test'
while read -r line; do
    case "$line" in
        'csp ping '*) echo "CSP ping ${line##* }: success" ;;
        'csp ident 2') echo 'hostname: kfsw-can-2' ;;
        'param get 2 board_uid') echo '2:board_uid = test' ;;
        'param get 2 board_node_id') echo '2:board_node_id = 2' ;;
        'comms can info') echo 'bitrate: 500000' ;;
        'comms can test 2') echo 'CAN CSP test: PASS' ;;
        'comms can test 17')
            sleep 0.3
            touch "$CALLS"
            echo 'node 17 is not reached through CAN' ;;
        'csp interfaces') echo 'CAN addr=2/0 default=yes tx=1 rx=1' ;;
        'csp counters')
            echo 'buffer_out=0 conn_out=0 conn_ovf=0 conn_noroute=0 invalid_reply=0'
            if [[ "$*" == *--device_id=2* && -e "$CALLS" && -n "${LATE_ERROR:-}" ]]; then
                echo 'last_can_error=1'
            else
                echo 'last_can_error=0 (none)'
            fi ;;
    esac
done
""")
        return subprocess.run([self.smoke, "--run-only"], env=self.env,
                              capture_output=True, text=True, timeout=5)

    def test_late_error_on_first_node_fails_the_exchange(self):
        self.env["LATE_ERROR"] = "1"
        result = self.delayed_exchange()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("node2 reported a CAN framing error", result.stdout)

    def test_counters_can_arrive_after_ping_and_command_reply(self):
        result = self.delayed_exchange()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_conflicting_phases_stop_before_build(self):
        self.assertNotEqual(self.invoke("--build-only", "--run-only").returncode, 0)
        self.assertFalse(self.calls.exists())


class CanQueue(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location("can_update", REPO / "tests/hil/fwu/can-update.py")
        cls.bench = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.bench)

    def setUp(self):
        self.state = {"txqlen": 1000, "linkinfo": {"info_data": {
            "state": "ERROR-ACTIVE", "bittiming": {"bitrate": 500000}}}}

    def test_sufficient_queue(self):
        for queue in (1000, 2000):
            self.state["txqlen"] = queue
            self.bench.check_can(self.state, "can0")

    def test_short_or_missing_queue(self):
        for queue in (10, 0, None):
            with self.subTest(queue=queue):
                if queue is None:
                    self.state.pop("txqlen")
                else:
                    self.state["txqlen"] = queue
                with self.assertRaisesRegex(RuntimeError, "can0 txqueuelen is .*needs 1000.*can-up.sh"):
                    self.bench.check_can(self.state, "can0")

    def test_wrong_bitrate_or_state(self):
        for key, value in (("bittiming", {"bitrate": 250000}), ("state", "BUS-OFF")):
            with self.subTest(key=key):
                self.setUp()
                self.state["linkinfo"]["info_data"][key] = value
                with self.assertRaisesRegex(RuntimeError, "CAN must be ERROR-ACTIVE at 500000 bit/s"):
                    self.bench.check_can(self.state, "can0")

    def test_rejection_precedes_upload_and_serial(self):
        self.state["txqlen"] = 10
        with mock.patch.object(self.bench, "can_state", return_value=self.state), \
                mock.patch.object(self.bench.subprocess, "run") as run, \
                mock.patch.object(self.bench.serial, "Serial") as serial:
            with self.assertRaisesRegex(RuntimeError, "txqueuelen"):
                self.bench.run_test(argparse.Namespace(interface="can0"), None)
            run.assert_not_called()
            serial.assert_not_called()

    def test_acceptance_rejects_before_serial(self):
        spec = importlib.util.spec_from_file_location(
            "can_acceptance", REPO / "tests/hil/fwu/can-acceptance.py")
        acceptance = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(acceptance)
        self.state["txqlen"] = 10
        with tempfile.TemporaryDirectory(prefix="kfsw-can-acceptance-") as work:
            root = Path(work)
            flash = root / "flash.bin"
            flash.touch()
            arguments = ["can-acceptance.py", "--ground", "ground", "--image", "image",
                         "--flash", str(flash), "--serial", "/dev/serial/by-id/fixture",
                         "--seconds", "0", "--interruptions", "--output", str(root / "output")]
            # Input validation has its own tests; this one is about the CAN check's place.
            with mock.patch.object(sys, "argv", arguments), \
                    mock.patch.object(acceptance, "prepare_inputs",
                                      return_value=({"ground.exe": b""}, {})), \
                    mock.patch.object(acceptance.bench, "can_state", return_value=self.state), \
                    mock.patch.object(acceptance.serial, "Serial") as serial, \
                    mock.patch.object(acceptance.subprocess, "Popen") as process, \
                    mock.patch.object(sys, "stderr") as stderr:
                self.assertEqual(acceptance.main(), 1)
                self.assertIn("txqueuelen", "".join(call.args[0] for call in stderr.write.call_args_list))
                serial.assert_not_called()
                process.assert_not_called()


class CanBringup(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="kfsw-can-up-")
        self.addCleanup(self.work.cleanup)
        self.root = Path(self.work.name)
        self.calls = self.root / "calls"
        BootSelection.tool(self.root / "ip", 'echo "$*" >>"$CAN_CALLS"')
        BootSelection.tool(self.root / "cat", '''
[[ "$*" == /sys/class/net/can0/tx_queue_len ]] || exit 1
echo "$CAN_QUEUE"
''')
        self.env = dict(os.environ, PATH=f"{self.root}:{os.environ['PATH']}",
                        CAN_CALLS=str(self.calls), CAN_QUEUE="1000")

    def bring_up(self, mode="normal"):
        return subprocess.run(["bash", str(REPO / "tests/hil/stm32/nucleo-l496zg/can-up.sh"),
                               "500000", mode], env=self.env, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=5)

    def test_queue_set_before_interface_up(self):
        result = self.bring_up()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("can0 up at 500000 bps, normal, txqueuelen 1000", result.stdout)
        calls = self.calls.read_text().splitlines()
        self.assertLess(calls.index("link set can0 txqueuelen 1000"), calls.index("link set can0 up"))

    def test_readback_failure_leaves_interface_down(self):
        for queue in ("10", ""):
            with self.subTest(queue=queue):
                self.calls.write_text("")
                self.env["CAN_QUEUE"] = queue
                result = self.bring_up()
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("expected 1000", result.stdout)
                self.assertNotIn("link set can0 up", self.calls.read_text())

    def test_down_does_not_set_queue(self):
        result = self.bring_up("down")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(self.calls.read_text(), "link set can0 down\n")


class UartArguments(unittest.TestCase):
    def test_invalid_arguments(self):
        for arguments in (["--target", "linux"], ["--target"], ["--unknown"]):
            with self.subTest(arguments=arguments):
                result = subprocess.run([str(REPO / "tests/uart-csp-smoke.sh"), *arguments],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True, timeout=5)
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue("ERROR:" in result.stdout or "requires a board" in result.stdout)


if __name__ == "__main__":
    unittest.main()
