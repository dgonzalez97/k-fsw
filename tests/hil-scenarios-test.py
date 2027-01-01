#!/usr/bin/env python3
"""Software-only checks for HIL image selection and argument validation."""
import argparse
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

REPO = Path(__file__).resolve().parents[1]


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
        self.env = {key: value for key, value in os.environ.items()
                    if not key.startswith("KFSW_")}
        self.env["KFSW_ROBOT_OUT_DIR"] = str(self.root / "output")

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
        self.assertIn("Undescribed", result.stdout)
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
                              capture_output=True, text=True, timeout=5)

    def test_existing_shape_selections(self):
        selections = {
            "software": ["--exclude", "physical"],
            "terminal": ["--include", "terminal"],
            "board": ["--include", "physicalANDnucleo", "--exclude", "can",
                      "--exclude", "uart", "--exclude", "fwu", "--exclude", "holybro"],
            "board-uart": ["--include", "physicalANDuart", "--include",
                           "physicalANDdiagnostics", "--include", "physicalANDfirmware-batches",
                           "--exclude", "holybro", "--exclude", "can"],
            "board-can": ["--include", "physicalANDcan"],
            "radio": ["--include", "physicalANDholybro"],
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
        BootSelection.tool(self.hil / "preflight.sh", "exit 1")
        result = self.run_shape("radio", "--dryrun")
        self.assertEqual(result.returncode, 1)
        self.assertNotIn("--outputdir", result.stdout)


BANNER = "*** Booting Zephyr OS build v4.4.0 ***"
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
            env = {key: value for key, value in os.environ.items()
                   if not key.startswith("KFSW_")}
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
        self.env = dict(os.environ, PATH=f"{self.bin}:{os.environ['PATH']}",
                        FIXTURE_ROOT=str(self.root), BOOT_KIND="plain")
        self.env.pop("KFSW_MCUBOOT_KEY", None)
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
        (hil / "stm32/nucleo-l496zg/can-bench.env").touch()
        for tool in (tools / "build.sh", tools / "golden.sh", binary / "west", binary / "openocd"):
            BootSelection.tool(tool, "exit 0")
        BootSelection.tool(binary / "find", 'echo fixture-console; if [[ -n "${EXTRA_CONSOLE:-}" ]]; then echo second; fi')
        # Called as "-c ..." for the pyserial check, "- console commands wait" for
        # an exchange and "- console wait" for a boot capture.
        BootSelection.tool(binary / "python3", r'''
[[ "$1" != -c ]] || exit 0
case "$#:$3" in
    4:mcuboot*) echo "confirmed: 1" ;;
    4:"golden status") printf "$GOLDEN_REPLY" ;;
    4:"golden attempts 1") echo "attempts left: 1 of 3" ;;
    3:*)
        if [[ "$3" == 120 ]]; then
            printf '%b' "$RECOVERY_BOOT"
        else
            printf '%b' "$FLIGHT_BOOT"
        fi ;;
    *) exit 99 ;;
esac
''')
        self.env = {name: value for name, value in os.environ.items()
                    if not name.startswith("KFSW_")}
        self.env.update(PATH=f"{binary}:{os.environ['PATH']}", HOME=str(self.root / "home"),
                        KFSW_STLINK_SERIAL="fixture-probe")

        self.env["FLIGHT_BOOT"] = "@BOOT image=application unit=a\\r\\nBoot budget: left=0 max=3 reason=0 entries=0\\r\\n@READY\\r\\n"
        self.env["RECOVERY_BOOT"] = "@BOOT image=golden unit=a\\r\\nBoot budget: left=0 max=3 reason=1 entries=1\\r\\n@READY\\r\\n"

    def test_requires_matching_image_budget_and_ready_from_one_boot(self):
        original = self.env.copy()
        for key, old, new in (
                ("FLIGHT_BOOT", "application", "golden"),
                ("FLIGHT_BOOT", "left=0", "left=1"),
                ("RECOVERY_BOOT", "reason=1", "reason=10"),
                ("RECOVERY_BOOT", "reason=1", "reason=2"),
                ("RECOVERY_BOOT", "image=golden", "image=golden-old"),
                ("RECOVERY_BOOT", "@READY", ""),
                ("RECOVERY_BOOT", "Boot budget:", "@BOOT image=application\\nBoot budget:")):
            with self.subTest(key=key, old=old, new=new):
                self.env = original.copy()
                self.env[key] = original[key].replace(old, new)
                result = self.run_script(r"recovery image: present\\r\\n")
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("expected ready", result.stdout)

    def run_script(self, reply):
        self.env["GOLDEN_REPLY"] = "golden status\\r\\nreason=0 entries=0\\r\\n" + reply
        return subprocess.run([str(self.script), str(self.root / "evidence")], env=self.env,
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              timeout=10)

    def test_missing_bench_configuration_reports_not_run(self):
        (self.script.parent / "stm32/nucleo-l496zg/can-bench.env").unlink()
        result = self.run_script("recovery image: present")
        self.assertIn("NOT RUN - missing L496 bench configuration", result.stdout)
        self.assertFalse((self.root / "evidence/build.log").exists())

    def test_ambiguous_console_fails_before_build(self):
        self.env["EXTRA_CONSOLE"] = "1"
        result = self.run_script("recovery image: present")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("multiple consoles", result.stdout)
        self.assertFalse((self.root / "evidence/build.log").exists())

    def test_alternate_key_path_is_checked_before_build(self):
        key = self.root / "home/.config/kfsw/mcuboot-signing-key.pem"
        alternate = self.root / "test key.pem"
        key.rename(alternate)
        self.env["KFSW_MCUBOOT_KEY"] = str(alternate)
        result = self.run_script("recovery image: present")
        self.assertIn("GOLDEN AUTO RESULT: PASS", result.stdout)
        alternate.unlink()
        result = self.run_script("recovery image: present")
        self.assertIn("NOT RUN - no MCUboot signing key", result.stdout)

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
        for name in ("preflight.sh", "shapes.sh"):
            shutil.copy(REPO / "tests/hil" / name, self.repo / "tests/hil")
        for board in ("nucleo_l496zg", "nucleo_f746zg"):
            (self.repo / f"config/targets/{board}.env").write_text(
                "KFSW_STLINK_USB_ID=0483:374b\nKFSW_STLINK_SERIAL=fixture-probe\n")
        self.bin = self.root / "bin"
        self.bin.mkdir()
        BootSelection.tool(self.bin / "robot", "exit 0")
        BootSelection.tool(self.bin / "ip", "exit 1")
        BootSelection.tool(self.bin / "udevadm", "exit 1")
        BootSelection.tool(self.bin / "lsusb", "echo '  iSerial 3 fixture-probe'")
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        self.device = os.ttyname(slave)
        self.env = {key: value for key, value in os.environ.items() if not key.startswith("KFSW_")}
        self.env.update(PATH=f"{self.bin}:{os.environ['PATH']}",
                        KFSW_DEBUG_SERIAL=self.device, KFSW_FTDI_DEVICE=self.device,
                        KFSW_RADIO_SERIAL=self.device)

    def run_preflight(self, shape):
        return subprocess.run([str(self.repo / "tests/hil/preflight.sh"), shape],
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
            for path in (ordinary, missing, dangling):
                with self.subTest(variable=variable, path=path):
                    self.env[variable] = str(path)
                    result = self.run_preflight(shape)
                    self.assertEqual(result.returncode, 1, result.stdout)
                    self.assertIn(variable, result.stdout)
                    self.assertIn("live character device", result.stdout)
                    self.assertIn("USB", result.stdout)
            self.env[variable] = self.device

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
