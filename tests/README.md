# K-FSW tests

![Choose a unit test for a component, Linux for network behavior and a physical board for wiring.](../docs/media/choose-test.svg)

Run from the west workspace. Start with one of these checks.

| Area | Command | Hardware |
| --- | --- | --- |
| Build options | `bash k-fsw/tests/build-options-test.sh` | None |
| Communications | `./k-fsw/tests/csp-smoke.sh --terminal` | Linux and socat |
| Storage | `./k-fsw/tools/ci/unit.sh -s kfsw.platform.storage_zms` | Linux simulator |
| Operator scenarios | `./k-fsw/tools/ci/robot.sh` | Software cases only |
| Board tests | `./k-fsw/tests/hil/run.sh --plan board` | Preview only |

See [board files](../app/boards/README.md), [tools](../tools/README.md)
and [bench wiring](../testbench/README.md) before running a physical case.

## Software suites

```bash
./k-fsw/tools/ci/unit.sh
./k-fsw/tools/ci/integration.sh
./k-fsw/tools/ci/valgrind.sh
./k-fsw/tools/ci/robot.sh
./k-fsw/tests/param-local-smoke.sh
./k-fsw/tools/ci/docs.sh
./k-fsw/tools/ci/all.sh
```

- `tools/ci/unit.sh` runs the ztest suites in `tests/unit/` with Twister on
  `native_sim/native/64` and `native_sim/native`. Results go to `build/twister/`, or to
  `KFSW_TWISTER_OUT_DIR`.
- `tools/ci/valgrind.sh` boots KFSW-Linux under Memcheck and keeps the logs in
  `build/valgrind/`.
- `tools/ci/integration.sh` builds the flight, ground and three-node routing
  images and runs the shell, CSP, parameter, persistence, storage, FTP,
  multi-KISS, housekeeping, ground watchdog and k-ground scripts.
  `tests/temperature-smoke.py` sends payload command 64 over CSP with a
  surplus argument and then with no arguments. Both paths preserve the
  configured 80 °C threshold and table 51 report. The hosted image has no
  sensor. The module unit test covers clearing nonzero counters.
  The `tests/ground-services-smoke.py` check uses temporary Linux flash images.
  Node 19 replaces a verified 4,096-byte file on node 1 with 127 bytes
  starting at offset 1. Two local comparisons must report `-EILSEQ` for
  the original versus its prefix and for the prefix versus the shifted slice.
  After node 1 restarts, the test checks the exact size and downloads a fresh
  copy for comparison through EOF. Truncating the original would fail.
  Use `--only ftp-replacement`, `--only procedure` or `--only param-and-hk` for one path.
  Robot exposes separate IDs `ground-services.ftp-replacement` and
  `ground-services.temperature`. Preview both with
  `./k-fsw/tests/hil/run.sh --plan software --id ground-services.ftp-replacement --id ground-services.temperature`.
  To run the temperature case on its own, build its named profile first.
  This leaves the default Linux image alone. CI points `KFSW_TEMPERATURE_IMAGE`
  at its combined test image, which already includes this module.

  ```bash
  ./k-fsw/tools/kfsw-linux build --profile linux-temperature
  ./k-fsw/tests/hil/run.sh software --id ground-services.temperature
  ```

- `tools/ci/robot.sh` checks every Robot suite and runs the cases that are not
  tagged `physical`. It reports executed, skipped and failed counts; unavailable
  optional host tools or vcan cases skip by default. Set
  `KFSW_ROBOT_ACCEPTANCE=1` to require all software prerequisites and zero skips.
  `KFSW_HOST_TOOLS=1` separately opts into building the Rust host tools.
  The counter's `--required` option also requires named evidence; see the
  [requirement map](requirements/README.md).
- `tools/ci/all.sh` runs all of these plus the build, quality and
  documentation checks. Use it before a commit; before a tag use
  `tools/ci/all.sh --suite board` on a prepared bench. The board stage reports
  unavailable cases as NOT RUN with reasons and fails only executed failures.
  See `docs/testing/index.md` for inputs and destructive effects.
- `tools/ci/unit.sh` also runs `services_fwu/check_recovery.py` against the
  recovery build Twister made. `tools/ci/quality.sh` runs `f746-proof-test.py`.

`tests/param-local-smoke.sh` builds a native image with local parameters and
persistence but without CSP, and checks list, get, set, defaults, save, load
and clear.

`tests/multi-kiss-smoke.sh` also stops one native peer, checks its timeout while
the other UART still carries traffic, and reconnects the restarted peer.
`tests/config/nucleo-peer-uart.{conf,overlay}` builds the existing interrupt
backend on USART3 and UART4 PC10/PC11. See `docs/architecture/warm-redundancy.md`
for the build command and the limits of this software evidence.

## Robot Framework

Robot runs the system scenarios and wraps the hardware scripts in `tests/hil/`.
Install its dependency and check every suite without hardware:

```bash
pip install -r ./k-fsw/tests/hil/requirements.txt
./k-fsw/tests/hil/run.sh --dryrun
```

### Hosted CAN

Use `./k-fsw/tests/hil/run.sh software --id can.hosted-mixed-routes` for
the three simulated nodes. This needs `vcan0`, iproute2 and socat. Robot
gives each hosted CAN case up to 15 minutes to build its images, then
starts a separate five-minute limit for the link checks. Inspect
`virtual-can-routes-build.out` for compiler errors and `virtual-can-routes.out`
for forwarding and counter checks. The two-node case uses `virtual-can`
as the log prefix. Each case clears its two logs before preflight.

The direct `./k-fsw/tests/can-smoke.sh --routes` command does both steps.
For an offline compile add `--build-only`. Use `--run-only` only after
a successful build in the same output root. That option checks for
executables and trusts their contents. Give concurrent runs separate
output roots and exclusive use of their virtual bus.

### Bench shapes

What can run depends on what is on the desk, and tags alone do not say: the
`nucleo` tag also sits on tests that need a CAN transceiver or a second serial
adapter. So the runner takes a shape name.

```bash
./k-fsw/tests/hil/run.sh              # the shapes, and which this bench can run
./k-fsw/tests/hil/preflight.sh        # the same report on its own
./k-fsw/tests/hil/run.sh board        # run one shape
```

| Shape | Needs | Covers |
| --- | --- | --- |
| `software` | nothing; this is what software CI runs | every scenario that needs no hardware |
| `terminal` | tmux and the `robot-terminal-runner` submodule | operator-style shell sessions |
| `board` | a NUCLEO-L496ZG on its ST-LINK debug UART | boot and readiness, the clock across a reset, what a reset leaves behind, parameter tables |
| `board-uart` | the L496 debug console and a separate FTDI adapter, plus the F746 console for its case | CSP over the physical UART, telemetry capture, the echo benchmark, command retries |
| `board-can` | the board with a CAN transceiver, plus a host CAN adapter | CSP over CAN, firmware update over CAN with both slots read back |
| `radio` | a pair of Holybro radios | the raw and CSP links, firmware update over the radio, beacons |

Each physical scenario belongs to one shape. `run.sh <shape>` checks the
base equipment before starting. Individual tests can still skip. Preview
the selected cases and their prerequisites offline with `--plan`.

For UART smoke tests, keep the L496 debug console connected for preflight.
Run each case separately after confirming the FTDI connection. The default
`KFSW_FTDI_BOARD=nucleo_l496zg` selects L496 USART3. Set
`KFSW_FTDI_BOARD=nucleo_f746zg` when the adapter is wired to F746 USART6.
The other board's UART smoke test skips. See the [bench guide](../docs/testing/index.md)
for probe and console selection. Passing Robot options without a shape
bypasses bench preflight.

```bash
./k-fsw/tests/hil/run.sh --plan board-uart --id uart.debug-shell-csp
./k-fsw/tests/hil/run.sh --plan board-uart --id uart.f746-csp
```

Device paths must be `/dev/serial/by-id/...`; the numbered `/dev/ttyACM*` paths
move between boots. `preflight.sh` says so when it finds one.

`boot.robot` checks `@BOOT` and `@READY` with `hil-smoke.sh`. `uart.robot`
checks the shell, `status`, CSP ping in both directions and the UART test with
`uart-csp-smoke.sh`. Reports go to `build/robot/`. The tags are `smoke`,
`software`, `physical`, `terminal`, `shell`, `csp`, `uart`, `param`,
`storage`, `ftp` and `persistence`, plus `holybro`, `radio` and `raw` for the
radio tests. CI runs the dry run and the cases selected by
`--exclude physical`, so it never needs a board.

The Holybro radio has two scripts. The raw one flashes a test peer on the
NUCLEO and exchanges bytes without CSP. The CSP/KISS one builds the 57600-baud
NUCLEO and ground images and checks the module status, routes, ping in both
directions, parameters, error cases and counters. See
`testbench/radio-uhf/holybro/README.md`.

The shell-only boards share one script:

```bash
./k-fsw/tests/hil/shell-smoke.sh frdm_k64f
./k-fsw/tests/hil/shell-smoke.sh rpi_pico_w
```

Each target file gives the Zephyr board, flash USB ID, runner, console, baud
rate and prompt. The script builds, flashes, and checks the prompt, `status`,
`version` and `help`. After copying a Pico UF2 by hand, set `KFSW_FLASH=0` to
skip flashing.

### Terminal runner

[`robot-terminal-runner`](https://github.com/dgonzalez97/robot-terminal-runner)
is a submodule at `tests/platform/robot-terminal-runner`. Robot uses it to
drive the KFSW-Linux console. Initialize it after cloning:

```bash
git submodule update --init --recursive
```

The terminal tests run two native nodes over CSP. They cover `csp ping 2`,
remote parameter get, set and read-back, unknown names, read-only parameters,
`storage info`, `storage test`, and the `ftp` command: create a file and a
remote directory, upload, list, stat, download, compare, and try a missing file
and path traversal. `tests/csp-smoke.sh` also transfers files from zero bytes
to 8 KiB and checks ping, parameters and CSP buffers afterwards.

The terminal suite also restarts a node with a persistent flash file, checks
that saved parameters come back, and checks `defaults`, `load` and `clear`.

```bash
./k-fsw/tests/hil/run.sh --include terminal
```

`tests/build-warm-roles.sh` builds fixed A/B software role fixtures for
native_sim and NUCLEO. `tests/warm-roles-smoke.py` checks the peer heartbeats,
cooperative A-to-B-to-A handoff and suspect-safe behavior after a killed peer.
Selection is simulated on both targets. See `docs/testing/warm-roles.md` for
commands, window-watchdog scheduling and the remaining hardware contract.
