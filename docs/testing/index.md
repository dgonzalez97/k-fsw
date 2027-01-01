# Tests<!-- {#testing} -->

Choose a check for the change you made. A software run can exercise a
complete network without a board. Check wiring and timing on hardware.

![Use Twister for a component, Linux and Robot for interacting nodes, and a separate bench plan for board wiring.](../media/choose-test.svg)

Run from the west workspace. Preview the stages first.

```bash
./k-fsw/tools/ci/all.sh --plan
./k-fsw/tools/ci/all.sh --stage quality --stage docs
./k-fsw/tools/ci/all.sh --stage unit --stage integration
```

- **Software suite** · `./k-fsw/tools/ci/all.sh` runs the full set before a commit.
- **Board preview** · `./k-fsw/tools/ci/all.sh --plan --suite board` lists the physical cases without running them.
- **Parallel runs** · Give each run a separate absolute `KFSW_OUTPUT_ROOT`.
  Leave `KFSW_BUILD_DIR` unset for multi-target runs. Use `--help` for stage names.

| Stage | Also runs |
| --- | --- |
| `quality.sh` | `tests/build-options-test.sh` and `tests/ci-suite-test.py` (the build and CI scripts against stubs), the synthetic F746 proof tests, the release evidence and manifest fixture tests, requirement schema/reference and generated-page checks, ruff, clang-format, the description and health slot checks, cppcheck, ShellCheck |
| `unit.sh` | Twister on both native widths over `tests/unit` and `kfsw-modules/tests`, then the FWU recovery guard and restart check |

A pass has exit status 0 and every stage completed. The first failure stops the run. If the
documentation stage stops without a result line, read `build/docs/doxygen-warnings.log`.

Run one native suite.

```bash
./k-fsw/tools/ci/unit.sh -s kfsw.services.fwu
```

- Both native widths run by default. Select one with
  `-p native_sim/native/64` or `-p native_sim/native`.
- A pass requires a fresh JSON report with at least one executed suite.
- If a selection is empty, check the platforms in its `testcase.yaml`.
- `--no-update` is for debugging and gives no pass verdict.
- A dry run writes a plan only. Use a separate output directory to keep the last results.

```bash
KFSW_TWISTER_OUT_DIR="$PWD/build/plan" ./k-fsw/tools/ci/unit.sh --dry-run
KFSW_JOBS=4 ./k-fsw/tools/ci/asan.sh -s kfsw.services.fwu
```

| `KFSW_JOBS` | Workers |
| --- | --- |
| Unset, `CI` unset, empty, `0` or `false` | Half the CPUs, minimum one, maximum two |
| Unset, other `CI` values | Half the CPUs, minimum one |
| Positive count | That count, with one compiler per Twister worker |
| `0` | Automatic scheduling |

ASan selects the 64-bit platform. Unit, ASan and UBSan write to `twister`, `asan` and
`ubsan` under `KFSW_OUTPUT_ROOT` (default `build`).

`kfsw.app.fuzz` feeds damaged requests, serial bytes and files to the hosted application. For
a longer run, build `tests/unit/app_fuzz` with `CONFIG_ASAN=y` and `CONFIG_UBSAN=y`, then
start its `zephyr.exe` with `-fuzz-seed=<n>` and `-fuzz-scale=<n>`. Each seed repeats the same
inputs.

#### Keep repeated runs small

Use a disposable folder for one suite. This command **deletes that folder's previous
contents** before running.

```bash
KFSW_TWISTER_OUT_DIR="$PWD/build/twister-local" \
  ./k-fsw/tools/ci/unit.sh -s kfsw.app.startup.staged \
  --clobber-output --runtime-artifact-cleanup=pass
```

It keeps reports, logs and failed builds. Use the normal full run for recovery tests,
coverage and CodeChecker, which need the files that cleanup removes.

#### Complete local runs with less disk use

Run one mode. The default is `unit`.

```bash
./k-fsw/tools/ci/compact.sh
./k-fsw/tools/ci/compact.sh ubsan
./k-fsw/tools/ci/compact.sh asan
```

Look for `COMPACT RESULT: PASS`.

- Each run prints a fresh directory under `KFSW_OUTPUT_ROOT` (default `build`).
- Passing builds are cleaned as the run proceeds. Logs, reports, receipts and two hosted
  executables remain. A failed check keeps its files.
- Remove old run directories by hand.

### Release manifest

Use a clean checkout at the release commit. Run from the workspace root.

```bash
./k-fsw/tools/release/build.sh build/release-images 2.0.0+1
python3 k-fsw/tools/release/manifest.py write --version 2.0.0+1 \
  --builds build/release-images
./k-fsw/tools/release/verify.sh k-fsw/release/manifest-2.0.0+1.json
```

Success prints the comparison scope and `VERIFY RESULT: PASS`.

| Result | Exit |
| --- | --- |
| `VERIFY RESULT: PASS` | 0 |
| `MISMATCH <field>` | 1 |
| CLI argument error | 2 |
| Missing artifact or invalid input | Nonzero |

The build output directory must be new. These builds use MCUboot's public development key.
`--without-f746` skips the optional F746 Golden build.

| Image | Build directory under `--builds` | Compared artifact |
| --- | --- | --- |
| `linux` | `linux` | Normalized `zephyr/zephyr.exe` |
| `nucleo_l496zg` | `nucleo_l496zg` | Raw unsigned `zephyr/zephyr.bin` |
| `nucleo_l496zg-golden` | `ci-golden-nucleo_l496zg` | Raw unsigned `app/zephyr/zephyr.bin` |
| `nucleo_f746zg-golden` (optional) | `ci-golden-nucleo_f746zg` | Raw unsigned `app/zephyr/zephyr.bin` |

**Manifest contents.** Schema 2 records:

- Sources, declared west revisions, resolved commits, manifest and patch digests
- Build recipes, tool versions, compiler hashes, boards, profiles, overlays and
  required flags
- Comparison hashes, plus raw image sizes and hashes and raw configuration
  hashes as artifact evidence

Versions have 1 to 40 letters, digits, periods, plus signs, underscores or hyphens and begin
with a letter or digit.

**Source checks.**

- Project HEADs must match their declared revisions in `west.yml`. Dirty sources are refused.
- Verification allows only the selected, untracked `release/manifest-<version>.json`.
- Existing manifests are never overwritten.
- The checkout must be at `workspace/k-fsw`.

**Build inputs.** The driver records sources, version, epoch, recipes and tools in
`build-inputs.json` and checks them again after compilation.

- `SOURCE_DATE_EPOCH` must be a valid UTC Unix timestamp. The default is the application
  commit timestamp.
- `release-manifest.conf` enables `CONFIG_BUILD_OUTPUT_STRIP_PATHS=y` and
  `CONFIG_CSP_REPRODUCIBLE_BUILDS=y`.

**Verification.** A fresh build at a different path must match the recorded sources, recipes,
epoch, tools, configuration choices and hashes. The Linux executable is normalized first, on
a temporary copy.

```text
objcopy --strip-debug --remove-section=.note.gnu.build-id
```

Code or data differences still fail. Raw Linux and configuration hashes can contain absolute
paths and are not compared. Failed builds keep their diagnostics. Set `KFSW_VERIFY_OUTPUT` to
choose the output path.

Check outputs that are already built.

```bash
./k-fsw/tools/release/verify.sh k-fsw/release/manifest-2.0.0+1.json \
  --builds build/release-images
```

Limits:

- Rebuild when the origin of supplied files is uncertain.
- A same-host match does not show cross-machine reproducibility.
- Signed images, MCUboot, map files and other ELF files are not compared. Use
  `tools/release.py` to check signatures and assemble the signed bundle.

The `Release manifest` workflow runs these steps on `develop` and manual runs. HIL needs
separate evidence.

### Published software metrics

Run `tools/ci/metrics.sh`. It builds and runs Linux, then writes
`build/metrics/metrics.json`. CI uploads that directory as `software-metrics`.

Unknown values are JSON `null` with `not measured` and a reason.

| Metric | Scope and limits |
| --- | --- |
| Tightest simulator stack margin | Unused bytes / allocated stack bytes, plus readable stacks / all enumerated threads. Native threads run on host stacks. MCU stack margins remain `not measured` and need physical evidence. |
| Source thread declarations and create sites | Names and locations across all configurations, including disabled code. Threads that ran / enumerated threads remains `not measured`. Stack enumeration cannot prove execution or provide a per-thread runtime inventory. |
| Lizard complexity | Cyclomatic complexity sum / C function count, maximum and per-function locations. Missing Lizard or no recognized functions is `not measured`. Install the pinned `tools/ci/requirements.txt` for CI parity. |
| Allocator calls | Lexical call sites / scanned C and header files, with the explicit API list and locations. Comments and strings are excluded. Indirect calls and APIs outside the list are not measured. This is not a preprocessed, linked-image or runtime heap audit. |

Source metrics cover first-party code in the five repositories, across all configurations.
Tests, third-party and build directories are excluded. Complexity and allocation have no
acceptance threshold.

#### Static stack reservations

Compare the stacks of existing builds without running them.

```bash
.venv/bin/python k-fsw/tools/ci/metrics.py \
  --stack-image build/nucleo_l496zg/zephyr/zephyr.elf \
  --stack-image build/linux/zephyr/zephyr.exe \
  --output build/metrics/stacks.json
```

`stack_reservations` lists requested and linked bytes per K-FSW stack.

- Linked size can include guard space and alignment.
- `reserved_bytes` is `null` with a reason when a symbol is missing or ambiguous.
- CAN and ZeroMQ both use a local `rx_stack` symbol. With both enabled, check the map file.
- Kernel stacks, dynamic allocations and Linux host stacks are excluded.

Check `coverage` before budgeting RAM. Run `resmon threads` on hardware to check remaining
stack space under load.

### Both native widths

Twister runs `native_sim/native/64` and the 32-bit `native_sim/native`. Select one with `-p`.

```bash
./k-fsw/tools/ci/unit.sh -s kfsw.services.param_replies -p native_sim/native
```

libparam needs an 8-byte `param_t` alignment on both widths. The pinned fork sets
`_Alignas(8)`.

See [shared 64-bit state](64-bit-state.md) for synchronization of timestamps, sequences and
counters.

### Ground firmware upload

`tests/k-ground-fwu-lite-smoke.sh` sends, validates and activates an image between two Linux
nodes, then compares the slot with the source bytes. It also checks that a missing host image
is rejected.

| Case | Timeout and required result |
| --- | --- |
| Hosted loss and contact | 200 ms replies through the last block, then 2,000 ms for each control reply. A new connection can then outlast the receiver's 200 ms wait on the previous one. |
| Premature activation | Explicit invalid-state refusal and an unchanged receiver snapshot. A lookup timeout fails. |
| Activation after validation | Sent once. Reconcile an unknown outcome against the receiver. |
| Reset | Lite sender timeout set to 2,000 ms before the first upload. The receiver still uses 200 ms. If the sender stops before the selected reset point, the case fails without waiting ten minutes for a marker. A successful reset requires the exact flash offset and readback of the interrupted and recovered slot. |

After a failure, check `stats.json` in the printed evidence directory, then the node logs.

- `activation_requests` must be exactly two, one premature and one after a successful VERIFY.
- `control_trace` holds up to 32 recent control requests and replies. `control_trace_omitted`
  counts older ones.

Golden recovery on physical CAN still requires HIL.

### CSP 1

`tools/ci/csp-v1.sh` repeats the CSP checks under CSP 1.

- NUCLEO builds with and without CAN
- A build failure for an address outside the CSP 1 range
- The CSP and multi-KISS smokes
- No answer between a CSP 2 node and a CSP 1 node
- FWU lite and FTP updates on clean and lossy links, with 126 lite blocks or 105 FTP blocks
  for the 20017-byte image

Robot's `fwu` suite has the same exchanges tagged `software` and `csp1`. Unit suites that
depend on address width have a `.csp1` scenario. CSP 1 gets less exercise than the default
CSP 2.

## Required evidence

The @ref boot_update_flowdown "boot and update flowdown" maps SUIT and MCUboot requirements to
test cases, deviations and gaps. It lists available tests and does not report physical
execution.

- Without arguments, `tests/hil/run.sh` only reports bench availability.
- **A Robot dry run can show PASS.** `robot-counts.py` accepts only executed runs.
- Collect a fresh report for each check.

`tests/requirements/` maps requirements to named test cases.

| Manifest | Selected Robot cases |
| --- | --- |
| `software.json` | Twelve hosted cases covering boot and ready, parameters across a restart, watchdog recovery, corrupt LittleFS and eight interrupted uploads |
| `l496.json` | Two physical NUCLEO cases covering boot and ready, and the reset reason and log across a reset |

`tools/ci/robot-counts.py` requires each selected case to appear exactly once with PASS. With
`KFSW_ROBOT_ACCEPTANCE=1`, the Robot stage ignores `ROBOT_OPTIONS`, rejects skips and checks
`software.json`.

Save any prior reports first. **The stage replaces `robot/dry-run` and `robot/software`** under
the output root.

```bash
KFSW_ROBOT_ACCEPTANCE=1 ./k-fsw/tools/ci/all.sh --stage robot &&
  python3 k-fsw/tools/ci/robot-counts.py "${KFSW_OUTPUT_ROOT:-build}/robot/software/output.xml" \
    --required k-fsw/tests/requirements/software.json
```

The board stage does not apply `l496.json`. Check it by hand on the board report.

```bash
python3 k-fsw/tools/ci/robot-counts.py "${KFSW_OUTPUT_ROOT:-build}/robot/board/board/output.xml" \
  --board --required k-fsw/tests/requirements/l496.json
```

To bind a report to its image and `.config` by hash, see `tests/requirements/image-binding.md`.

@ref requirements publishes `tests/requirements/*/requirements.json`. After changing a
manifest, regenerate the page with `tools/requirement_trace.py --write`. `quality.sh` runs the
`--check` form, which rejects:

- Schema errors and duplicate IDs across manifests
- Missing or mismatched source selectors
- Missing Twister scenarios
- An outdated generated page

These checks cover links only. A listed test is no evidence of a PASS or of physical
acceptance. Results come from the Twister, Robot and bench reports.

### Hosted recovery

Build the standard Linux image first. Run from the workspace root.

```bash
KFSW_BUILD_DIR="$PWD/build/tests/linux-recovery" \
  KFSW_EXTRA_CONF_FILE="$PWD/k-fsw/tests/config/linux-rx-stall.conf" \
  KFSW_EXTRA_DTC_OVERLAY_FILE="$PWD/k-fsw/tests/config/linux-watchdog.overlay" \
  ./k-fsw/tools/build.sh linux
KFSW_ROBOT_OUT_DIR="$PWD/build/robot/recovery" \
  ./k-fsw/tests/hil/run.sh --suite Watchdog --suite Filesystem
```

Use a fresh output directory for each run. Add `--dryrun` to validate the suites without
starting nodes. For a single scenario, run `tests/recovery-smoke.py` with `watchdog` or
`filesystem`, `--executable` and `--output`.

**Watchdog suite**

1. Suspend the actual watched `main` thread.
2. Require health to name `app` and stop feeding.
3. Require a fresh boot, then reconnect the existing ground process to the new
   flight PTY. A missing reset fails the case.
4. Ping both ways over CSP and read `boot_reset_cause` from ground.

native_sim reports `0x00000002` (`software`). Check the silicon watchdog reset cause on a
board.

**Filesystem suite**

1. Check healthy writable storage and stop the node.
2. Validate the resolved reference layout before touching media.
3. Overwrite only the private LittleFS partition with non-erased corruption.
4. Boot twice against the same flash. Both boots must report
   `@SERVICES degraded`, answer fresh CSP parameters and ground-watchdog feeds,
   and refuse storage operations.

The node must stay commandable and leave the corrupt partition unchanged. No repair is
expected.

Logs, configuration and flash files are in each case's output tree. Physical watchdog and
filesystem acceptance remain separate.

## Analysis

Run these stages before a release or after a change to memory handling. `all.sh` does not
include them. Each prints `<STAGE> RESULT: PASS` or `FAIL` and writes to `build/`.

| Stage | Finds | Time on a desktop |
| --- | --- | --- |
| `sca.sh` | GCC's `-fanalyzer`: null dereferences, leaks, use after free, along paths through the code. The NUCLEO image, plus the services only Linux carries, built with the board's compiler | under a minute |
| `asan.sh` | AddressSanitizer and LeakSanitizer over the unit suites, 64-bit native_sim | about 5 minutes |
| `codechecker.sh` | clang-tidy through CodeChecker, the same sources as `sca.sh`; HTML report in `build/codechecker/html`. `--tests-only` consumes existing UNIT compilation databases | depends on compilation variants |
| `sbom.sh` | SPDX 2.3 bill of materials for the NUCLEO image, in `build/sbom/spdx` | under a minute |
| `ubsan.sh` | Undefined behaviour in the unit suites | about 5 minutes |
| `footprint.sh` | Flash and RAM per symbol, see @ref footprint | under a minute |

Install the pinned analysis tools from the workspace root.

```bash
./.venv/bin/pip install -r k-fsw/tools/ci/analysis-requirements.txt
sudo apt-get install shellcheck
```

`sca.sh` and `codechecker.sh` fail on a finding in a K-FSW repository. Mark a reviewed false
positive at its location with a `codechecker_false_positive` or `codechecker_intentional`
comment and the reason.

**ShellCheck.** `quality.sh` checks shell files under `tools/` and `tests/` at warning/error
severity. Run `k-fsw/tools/ci/shellcheck.sh` for this check alone.

**Build warnings**

| Check | Behaviour |
| --- | --- |
| Application C sources | PRIVATE `-Wextra -Werror`. Dependency-library compilation is unchanged. |
| Kconfig | Undefined symbols and Kconfiglib validation warnings are fatal. Mismatches between assigned and effective values are reported and are not fatal on the pinned version. |
| Devicetree | `EXTRA_GEN_EDT_ARGS` appends `--edtlib-Werror`. Deprecated properties and unknown vendor prefixes are errors on the pinned Zephyr. |

**CI partitions.** UNIT and UBSAN each run in four parts with Twister's `--subset`. The
aggregate job fails if a planned configuration is missing, duplicated or has no passing cases.
It checks each platform separately, and it checks the boot budget and FWU restart scripts
against the checkout. Accepted runtime skips are listed in `tools/ci/unit-cases.py`.

**Test analysis.** Run this after Twister. It needs no new build.

```bash
k-fsw/tools/ci/codechecker.sh --tests-only build/twister
```

- It enables `bugprone-sizeof-expression`, `bugprone-suspicious-memset-usage`,
  `bugprone-misplaced-widening-cast` and `clang-analyzer-core.*`.
- Any finding in `.c` files under `tests/` fails the stage. An analyzer error or an empty
  selection fails it too.
- Use a narrow `NOLINT` with a reason for a dependency macro false positive.
- HIL and standalone testbench programs are not covered.

Reports are in `build/codechecker-tests/`. The application analysis fails on MEDIUM or worse
in the application and the four K-FSW dependency repositories.

**Not covered**

- Clang as a second compiler and sparse, which need system packages.
- LTO, which does not link on the pinned Zephyr. It needs `ISR_TABLES_LOCAL_DECLARATION`,
  which conflicts with shared interrupts. See @ref project_status.

## Linux diagnostics

Run the ground-tool and HK capture tests from `k-fsw`. The integration stage includes them.

```bash
tools/kfsw-linux build
tools/kfsw-linux csp-tools build
tools/kfsw-linux diagnostics ../build/diagnostics/run-1
```

The console, flash file and captures are in the new output directory. Focused tests are
`tests/ground/` and the Twister suite `kfsw.comms.ifstats`. The physical case in Robot's
`diagnostics` suite has **not run**. See `tests/hil/diagnostics/README.md` for its inputs.

## Bench tests

**Physical tests can flash or reboot the target and clear saved parameters.** Run from the
west workspace root.

1. Preview the cases offline. Check the equipment, preconditions and
   `destructive` flags in the YAML plan.

   ```bash
   ./k-fsw/tests/hil/run.sh --plan board
   ```

2. Check which devices the bench can use.

   ```bash
   ./k-fsw/tests/hil/preflight.sh
   ```

   It reports the debug UART, a second serial adapter, a radio port, a CAN
   interface that is up, and which of the six bench shapes can run.

3. Confirm the probe serial and console belong to the intended board. Check
   wiring, bitrate and power. Back up the current image and settings and confirm
   how to restore them. Then run the selected cases.

   ```bash
   ./k-fsw/tests/hil/run.sh board
   ```

The shapes are `software`, `terminal`, `board`, `board-uart`, `board-can` and `radio`.
`software` and `terminal` need no hardware.

**`radio`.** Set `KFSW_RADIO_SERIAL` and `KGROUND_HOLYBRO_DEVICE` to the same host radio.
**The firmware test erases the selected board.** Confirm the probe, console and radio first.

**`board-uart`.** Every run needs the L496 ST-LINK debug console and a separate FTDI adapter,
also when testing the F746. **Both UART smoke cases flash their targets.** Confirm each probe
and the FTDI wiring first.

| Case ID | Connect the FTDI adapter to | Set for this run |
| --- | --- | --- |
| `uart.debug-shell-csp` | L496 USART3 | `KFSW_FTDI_BOARD=nucleo_l496zg` (default) |
| `uart.f746-csp` | F746 USART6 | `KFSW_FTDI_BOARD=nucleo_f746zg` |

- Run the cases separately. The runner skips cases for the other board.
- Diagnostics and firmware batches require the L496.
- If set, `KFSW_DIAGNOSTICS_SHELL` must match the debug console of the board wired to the
  adapter. `KFSW_DIAGNOSTICS_KISS` must match `KFSW_FTDI_DEVICE`.
- To select another port, change the environment and rerun preflight.

| Board | Probe variable | Console variable |
| --- | --- | --- |
| Another L496 | `KFSW_L496_STLINK` | `KFSW_DEBUG_SERIAL`, matching path under `/dev/serial/by-id/` |
| F746 | `KFSW_F746_STLINK` | `KFSW_F746_DEBUG_SERIAL` |

The board-specific probe takes precedence over `KFSW_STLINK_SERIAL`. A console
cannot double as an FTDI or radio port.

**`board-can`.** This shape checks the L496 and a physical CAN adapter.

- Mesh cases also need the F746 on the same bus.
- Two-link limits need a separate FTDI wired to the L496.
- Check that `tests/hil/stm32/nucleo-l496zg/can-bench.env` names the selected bus.
- Run `fwu.can-interrupted` alone on its prepared baseline.
- To repeat a CAN update, set `KFSW_FWU_CAN_OUTPUT` to a fresh path.

### Plan a Robot run offline

Put `--plan` before the shape to print YAML.

```bash
./k-fsw/tests/hil/run.sh --plan terminal
./k-fsw/tests/hil/run.sh --plan terminal --id terminal.storage --id terminal.ftp
./k-fsw/tests/hil/run.sh --plan board-uart --id uart.f746-csp
./k-fsw/tests/hil/run.sh --plan board-can --exclude destructive
```

A plan touches no hardware and runs no test. It needs Robot Framework and PyYAML.

- Keep the listed order, because one test can change the image the next one finds.
- Check `unknown_durations` before reserving bench time. `measured_seconds` is `null` if
  nothing was measured.
- The plan cannot predict runtime skips or confirm that equipment is available.
- `can.unacked-frame-not-sent` takes the CAN adapter down and tries to restore it on exit.
  Reserve the adapter first.

Use the same `--id` arguments to plan and run.

```bash
./k-fsw/tests/hil/run.sh terminal --id terminal.storage --id terminal.ftp
```

- Duplicate IDs or IDs outside the shape fail before device discovery.
- The planner also accepts Robot's `--suite`, `--test`, `--include` and `--exclude`. Multiple
  includes are alternatives within the shape.
- Physical shapes reject `--settag`.
- **Robot options without a shape bypass bench preflight.**
- Standalone scripts are outside the Robot plan.

### Sharing a bench

`tests/hil/run.sh` and `tools/ci/board.sh` share one lock. A competing run exits with status 75
and names the busy lock file.

| Run | Lock |
| --- | --- |
| Physical shape | From before preflight through Robot teardown |
| Board suite | Across all cases, including nested shapes |
| Plans, dry runs, `software`, `terminal` | Normally none. A named physical dry run still checks the bench inventory. |
| No shape | When Robot selects any physical case or reads a previous report to rerun failures |
| Custom parsers, listeners or additional pre-run modifiers | Taken, because they can change the selection |
| Standalone scripts and direct `python -m robot` | Bypassed. Coordinate with the bench operator. |

The default file is `$XDG_CACHE_HOME/kfsw/hil.lock` or
`$HOME/.cache/kfsw/hil.lock`. When accounts share a fixture, set `KFSW_HIL_LOCK_FILE` to one
writable regular file, with an absolute path outside the build and test output. Keep it in
place between runs. Symlinks are rejected.

**Back up the bench before a physical run.** The runners do not restore the image, saved
parameters or radio settings. After every run, follow the scenario's restoration procedure and
verify the image and settings.

### Bench procedures

| Check | Procedure |
| --- | --- |
| CAN firmware upload, slot readback, rollback, confirmation | `tests/hil/fwu/README.md` |
| Loaded timing, soak, interrupted erase/write | `tests/hil/fwu/can-acceptance.py` |
| NUCLEO CAN setup | `tests/hil/stm32/nucleo-l496zg/` |
| Holybro serial and CSP link | `testbench/radio-uhf/holybro/` |
| Encrypted radio, wrong keys, captured-frame replay | `testbench/radio-uhf/holybro/crypto-smoke.py` |
| Image scrub: a reference across a reset, a changed slot | `tests/hil/scrub/learned-reference.sh` |
| A procedure over the bus, the queue releasing alone, remote execution | `tests/hil/fbo/pass-plan.sh` |
| A parameter limit releasing a command on two links at once | `tests/hil/limits/released-on-two-links.sh` |
| Bootloader revert and the wrong signing key | `tests/hil/mcuboot/rollback.sh` |
| Robot scenarios | `tests/hil/` |

Save source commits, configuration, device identities, routes, interface counters and console
logs with each result. @ref project_status has the recorded coverage.

### The board suite

Before a tag, back up the bench and run the board suite.

```bash
./k-fsw/tools/ci/all.sh --suite board
```

This runs the software sequence, then `tools/ci/board.sh`. **The board cases reflash boards,
rewrite firmware slots and Golden, and reset nodes.** Radio update takes tens of minutes. CAN
acceptance adds an hour.

The board cases run in this order.

1. CAN acceptance, then encrypted radio, before the other cases overwrite their
   baselines. Each skips without its inputs.
2. Robot's `board`, `board-uart`, `board-can` and `radio` shapes.
3. The standalone watchdog, health, MCUboot rollback, Golden automatic start,
   Golden hang in its trial and confirmed forms, damaged Golden, Golden recovery,
   CAN limit (`tests/hil/limits/released-over-can.sh`) and CAN mesh checks.
4. The FRDM shell check, when its probe and serial path are present.
5. `tools/f746-proof.sh build`, an offline build and image check with no hardware
   IO, when `KFSW_MCUBOOT_KEY` or `~/.config/kfsw/mcuboot-signing-key.pem` is
   readable.

Keep the Golden order. `golden-hang-confirmed` ends on Golden without a flight image, and
`golden-corrupt` flashes the flight image back.

Button acceptance and the Pico shell smoke always print NOT RUN because they need a person. Run
them separately (@ref development).

| Case | Prepare | Supply |
| --- | --- | --- |
| CAN acceptance | Install and confirm the probes-enabled baseline in `tests/hil/fwu/README.md`; set `KFSW_FWU_CAN_ACCEPTANCE_READY=1` | `KFSW_FWU_CAN_GROUND`, `KFSW_FWU_CAN_IMAGE`, `KFSW_FWU_CAN_FLASH` (the ground flash holding `/candidate.bin`) |
| Encrypted radio | Prepare the baseline in `testbench/radio-uhf/holybro/README.md`; set `KFSW_RADIO_CRYPTO_READY=1` | `KFSW_RADIO_CRYPTO_GROUND`, `KFSW_RADIO_CRYPTO_KEY_FILE` |

Encrypted radio leaves its key configured.

A case that cannot run prints NOT RUN with its reason and does not fail the command. Check the
final line for skipped shapes and cases, and record every NOT RUN in the tag notes.

### HIL description catalog

Validate the catalog from `k-fsw` without running a test.

```bash
python tools/hil/test_descriptions.py check tests/hil/catalog.yaml tests/hil --repo-root .
python tests/hil-descriptions-test.py
```

`tests/hil/catalog.yaml` describes:

- Every Robot case under `tests/hil`
- Shell and Python bench tests under `tests/hil` and `testbench`
- Standalone entry points under `tests` registered in
  `tools/hil/test_descriptions.py`, which are `hil-smoke.sh`, `hk-smoke.sh`,
  `uart-csp-smoke.sh`, `param-tables-smoke.sh`, `diagnostics-smoke.py`,
  `csp-iperf-smoke.py`, `command-retry-smoke.py`, `fbo-utc-smoke.py` and
  `journal-smoke.py`

`quality.sh`, `tools/ci/robot.sh` and `tests/hil/run.sh` check the catalog before execution.
Missing descriptions, removed tests, ambiguous names and invalid requirement links fail.

To add a test, copy a nearby entry and give it a unique, stable `id`. One script entry covers
all its modes.

| Kind | Identity fields |
| --- | --- |
| Robot | `suite` is the normalized file suite name and `test` is the exact case heading. For example, `diagnostics-reset.robot` becomes `Diagnostics-Reset`. |
| Script | `kind: script` and a canonical repository-relative `path` |

```yaml
tests:
  - id: script.example
    kind: script
    path: tests/hil/example.sh
    purpose: Checks the board's response across the declared bench link.
    tags: [bench]
    requirements: []
    hardware: [nucleo, can-adapter]
    duration_s: null
    destructive: false
    preconditions:
      - A dedicated board with the required image, wiring and explicit device identities.
    evidence:
      - Console captures, effective routes, counters and functional results.
```

- Every entry requires `purpose`, `tags`, `requirements`, `hardware`,
  `duration_s`, `destructive`, `preconditions` and `evidence`.
- Strings must be nonempty. List fields contain strings.
- Duration is a nonnegative finite number, or `null` until measured. Hosted durations are from
  a 2026-12-05 run and are not acceptance evidence.
- Record wiring, image and configuration prerequisites, supported modes and evidence locations.
- **Set `destructive: true` if any mode, setup or helper can reset, erase or flash a physical
  board or overwrite stored journal records.**

Exclude destructive Robot cases from a bench run.

```bash
./k-fsw/tests/hil/run.sh board --exclude destructive
```

Remaining cases can still change clocks, parameters, files or interface state.

- **The `board` and `board-can` shapes clear the saved parameters before the first destructive
  test.** `--exclude destructive` and `--dryrun` skip the clear.
- Interruption tests skip if an earlier test may have overwritten their baseline.
- The filters do not apply to scripts started directly. Check a script's catalog entry first.
- Preserve bench `.env` files and radio settings.

**Requirement IDs**

- Copy IDs exactly from `tests/requirements/software.json`, `l496.json` and
  `tests/requirements/*/requirements.json`.
- A Robot entry lists every ID whose verification names that file, suite and case.
- A script entry lists every ID whose verification names that path.
- Missing and unbacked IDs are rejected. A `test: none` gap stays a gap.

**Discovery exclusions**, relative to `tests/hil`:

- Eight shell helpers, which are `run.sh`, `preflight.sh`, `shapes.sh`,
  `resources/board.sh`, `resources/clear-parameters.sh`,
  `resources/refill-attempts.sh`, `stm32/nucleo-l496zg/can-up.sh` and
  `fwu/can-images.sh`
- Python infrastructure, which is `software-preflight.py`, `resources/Ground.py`
  and `resources/4800baud_link.py`

Other `.sh` and `.py` files in these directories need entries. Register standalone bench paths
under `tests` in `STANDALONE_SCRIPTS`.

#### Extending the test format

The checker comes from `dgonzalez97/robot-terminal-runner` commit
`3ce5f98fc3e0b1216b97470c175b5f30391a5b8d`, with its MIT notice alongside
`tools/hil/test_descriptions.py`. K-FSW extends it as follows.

- `kind: robot` is optional.
- `kind: script` requires a unique `path` and disallows `suite`/`test`. Absolute, traversal,
  noncanonical and escaping symlink paths are rejected.
- Script coverage and requirement checks need `--repo-root`, or `repo_root` in
  `run_check(catalog, robot_paths, *, repo_root=None)`.
- Coverage errors return 1, argument errors return 2, and success prints `ok`.
