# Tests {#testing}

From the west workspace root, preview the suite or run selected stages.

```bash
./k-fsw/tools/ci/all.sh --plan
./k-fsw/tools/ci/all.sh --stage quality --stage docs
./k-fsw/tools/ci/all.sh --stage unit --stage integration
```

A plan lists the stages without building, probing devices or running tests.
A repeated stage runs once, in suite order. Use `--help` for names.
Set `KFSW_OUTPUT_ROOT` to an absolute, separate directory for each concurrent
run. Leave `KFSW_BUILD_DIR` unset for multi-target runs.

Before a commit, run `./k-fsw/tools/ci/all.sh` for the whole software suite.
This includes the workspace patch and manifest checks, builds, metrics, ICD,
Golden recovery builds, quality, unit, coverage, integration, CSP 1, Valgrind,
Robot and documentation. Only `--suite board` adds physical checks. It cannot
be combined with individual stages. Use `--plan --suite board` to preview it.

| Stage | Also runs |
| --- | --- |
| `quality.sh` | `tests/build-options-test.sh` and `tests/ci-suite-test.py` (the build and CI scripts against stubs), the synthetic F746 proof tests, the release evidence and manifest fixture tests, requirement schema/reference and generated-page checks, ruff, clang-format, the description and health slot checks, cppcheck, ShellCheck |
| `unit.sh` | Twister on both native widths over `tests/unit` and `kfsw-modules/tests`, then the FWU recovery guard and restart check |

Check the exit status and the number of completed stages. The first failure
stops the run and preserves its exit status. Doxygen writes its
warnings to `build/docs/doxygen-warnings.log`, not the console, with
`WARN_AS_ERROR` set: a failing documentation build stops before its result
line with nothing unusual on screen.

For a focused native suite:

```bash
./k-fsw/tools/ci/unit.sh -s kfsw.services.fwu
```

Twister runs both native widths by default. Use `-p native_sim/native/64`
or `-p native_sim/native` to select one. A dry run writes a plan without
running any tests. Use a separate output directory to keep the last results.
A passing run requires a fresh JSON report with at least one executed suite.
If a focused selection is empty, check the platforms in its `testcase.yaml`.
Use `--no-update` only for debugging. It cannot provide a pass verdict.

```bash
KFSW_TWISTER_OUT_DIR="$PWD/build/plan" ./k-fsw/tools/ci/unit.sh --dry-run
KFSW_JOBS=4 ./k-fsw/tools/ci/asan.sh -s kfsw.services.fwu
```

Builds use half the available CPUs by default, with a minimum of one worker.
Local runs cap that default at two workers. This cap applies when `CI` is
unset, empty, `0` or `false`. For example, a 16-CPU host defaults to two
workers locally and eight with `CI=true`.
Set `KFSW_JOBS` to a positive worker count to override the default or `0` for
automatic scheduling. With a positive count, Twister runs one compiler per
worker. ASan selects the 64-bit platform. Unit, ASan and UBSan write under
`KFSW_OUTPUT_ROOT` (default `build`) in `twister`, `asan` and `ubsan` respectively.

`kfsw.app.fuzz` runs the hosted application and gives its services changed
requests, damaged serial bytes and damaged files, always the same ones for a
seed. For a longer campaign, build `tests/unit/app_fuzz` with `CONFIG_ASAN=y`
and `CONFIG_UBSAN=y` and start its `zephyr.exe` with `-fuzz-seed=<n>` and
`-fuzz-scale=<n>`.

#### Keep repeated runs small

Twister normally rotates the previous output into `.1`, `.2` and so on.
For quick iterations, reserve a disposable folder for one suite.
This command **deletes that folder's previous contents** before running.
It keeps reports, logs and failed builds and removes most build files after
a pass. Existing numbered directories remain untouched.

```bash
KFSW_TWISTER_OUT_DIR="$PWD/build/twister-local" \
  ./k-fsw/tools/ci/unit.sh -s kfsw.app.startup.staged \
  --clobber-output --runtime-artifact-cleanup=pass
```

Use the normal full run for CI, recovery tests, coverage and CodeChecker.
The recovery check and source analysis need files that cleanup removes.
Keep the output separate from any other run in progress.

#### Complete local runs with less disk use

From the west workspace root, choose one mode. The default is `unit`.

```bash
./k-fsw/tools/ci/compact.sh
./k-fsw/tools/ci/compact.sh ubsan
./k-fsw/tools/ci/compact.sh asan
```

Each run creates a fresh directory under `KFSW_OUTPUT_ROOT` (default
`build`) and prints its path. Compact runs use their own build directory
even if `KFSW_BUILD_DIR` is set. Twister cleans passing bulk builds as it
runs. The runner keeps the FWU recovery build for the restart check and
runs the hosted boot budget check. Once it verifies both reports and
revision receipts against the full plan, it removes object files and static
libraries from those two builds. It also removes generated Ninja rules
from the bulk runs. Logs, reports, receipts and the two hosted executables
remain available. Failed checks skip this final cleanup.
Look for `COMPACT RESULT: PASS`. Earlier runs remain on disk until you remove
their directories. Use the regular runners for focused selections, coverage
and CodeChecker.

### Release manifest

From the workspace root, with a clean checkout at the intended commit:

```bash
./k-fsw/tools/release/build.sh build/release-images 2.0.0+1
python3 k-fsw/tools/release/manifest.py write --version 2.0.0+1 \
  --builds build/release-images
./k-fsw/tools/release/verify.sh k-fsw/release/manifest-2.0.0+1.json
```

The build output directory must be new. The driver reuses `tools/build.sh`
and `tools/ci/golden.py`, including Golden composition and partition-fit checks.
It explicitly selects MCUboot's public development key for those checks.
`--without-f746` skips the optional F746 Golden build. An existing F746 build
directory with a missing image is an error.

| Image | Build directory under `--builds` | Compared artifact |
| --- | --- | --- |
| `linux` | `linux` | Normalized `zephyr/zephyr.exe` |
| `nucleo_l496zg` | `nucleo_l496zg` | Raw unsigned `zephyr/zephyr.bin` |
| `nucleo_l496zg-golden` | `ci-golden-nucleo_l496zg` | Raw unsigned `app/zephyr/zephyr.bin` |
| `nucleo_f746zg-golden` (optional) | `ci-golden-nucleo_f746zg` | Raw unsigned `app/zephyr/zephyr.bin` |

Schema 2 records sources, declared west revisions and resolved commits,
manifest and patch digests, build recipes, tool versions, compiler hashes,
boards, profiles, overlays, required flags and comparison hashes. It retains
raw image sizes and hashes and raw configuration hashes as artifact evidence.
The earlier schema 1 draft is rejected. JSON keys are sorted; no current time
is inserted. Versions accept 1 to 40 letters, digits, periods, plus signs,
underscores or hyphens, beginning with a letter or digit.

Source discovery reads this checkout's `west.yml`, including imports and active
groups. It reuses the source and exact Zephyr patch checks in `tools/release.py`.
Project HEADs must match their declared revisions. Dirty sources are refused.
Only the explicitly selected, untracked `release/manifest-<version>.json` is
allowed during verification; edits to tracked files are always rejected.
Existing manifests are never overwritten. Use a clean candidate workspace with
this commit at `workspace/k-fsw`: the pinned services revision banner still
reads that location. A differing or dirty banner checkout is rejected.

Before compilation, the driver writes `build-inputs.json` with the source
snapshot, version, epoch, recipes and build tools. It validates those inputs
again after compilation and during collection. Collection requires a completed
receipt. A supplied `SOURCE_DATE_EPOCH` must be a valid UTC Unix timestamp;
otherwise the application commit timestamp is used. Verification restores the
recorded epoch. Builds enable `CONFIG_BUILD_OUTPUT_STRIP_PATHS=y` and
`CONFIG_CSP_REPRODUCIBLE_BUILDS=y` through `release-manifest.conf` and set
`KFSW_IMAGE_VERSION` explicitly.

Fresh verification builds at a different output path and compares sources,
recipes, epoch, tools, configuration choices and comparison hashes. For Linux,
it uses the build's `CMAKE_OBJCOPY` on a temporary copy:

```text
objcopy --strip-debug --remove-section=.note.gnu.build-id
```

The original executable is untouched. The manifest records this normalization
identifier and the tool's version and SHA-256. No other sections are removed.
Code or data differences must still fail. Raw Linux identity and configuration
hashes remain evidence, outside rebuild equality because they can contain
absolute paths. This is not a claim of complete manifest JSON equality.

Success prints the comparison scope and `VERIFY RESULT: PASS`, exiting 0.
A mismatch prints `MISMATCH <field>` and exits 1. CLI argument errors exit 2;
missing artifacts and invalid inputs exit nonzero. Verification rejects a
reference manifest that changes during the rebuild or collection.
Failed fresh builds retain
their temporary diagnostics; `KFSW_VERIFY_OUTPUT` selects a new persistent
output path. For a consistency check of supplied outputs:

```bash
./k-fsw/tools/release/verify.sh k-fsw/release/manifest-2.0.0+1.json \
  --builds build/release-images
```

A receipt and cache cannot attest the provenance of arbitrary supplied files.
Rebuild when their origin is uncertain. Same-host comparisons do not establish
cross-machine reproducibility; compilers, binutils, libraries and build tools
must also match. Signed images, MCUboot, map files and other ELF files are
outside the comparison. B085's `tools/release.py` owns signing policy, signature
verification and signed-release evidence. M1 does not replace that gate.

The `Release manifest` workflow builds, collects, performs a fresh verification,
and uploads the manifest and diagnostics on `develop` and manual runs. Collection
alone does not establish reproducibility. Fixture coverage runs through
`tests/release-manifest-test.py` in `tools/ci/quality.sh`. These are software
checks; publication, cross-machine comparison and HIL require separate evidence.

### Published software metrics

`tools/ci/metrics.sh` builds Linux, runs startup, `status` and one `resmon sample`
for two simulated seconds, and writes `build/metrics/metrics.json`. The Linux CI
build uploads this directory as `software-metrics`, including the raw log,
resolved configuration and image/configuration hashes. `all.sh` runs it too.
`tests/metrics-test.py` checks the report in the quality stage.

Each ratio carries a numerator, denominator, unit and status. Unknown values
are JSON `null` with `not measured` and a reason, never zero. The report includes:

- Tightest simulator stack margin as unused bytes / allocated stack bytes,
  plus readable stacks / all enumerated threads. Native threads run on host
  stacks: MCU stack margins remain `not measured` and need physical evidence.
- Source thread declarations and create sites, with names and locations.
  These cover all configurations, including disabled code. Threads that ran /
  enumerated threads remains `not measured`: stack enumeration cannot prove
  execution and does not provide a per-thread runtime inventory.
- Lizard cyclomatic complexity sum / C function count, maximum complexity and
  per-function locations. Missing Lizard or no recognized functions is reported
  as `not measured`. Install the pinned `tools/ci/requirements.txt` for CI parity.
- Lexical allocator call sites / scanned C and header files, with the explicit
  API list and locations. This excludes comments and strings. It is not a
  preprocessed, linked-image or runtime heap audit; indirect calls and APIs
  outside the list are not measured.

Source metrics cover first-party code in the five repositories, excluding tests,
third-party and build directories. Every scanned file has a SHA-256 digest.
They describe source across configurations, not the set compiled into Linux.
There is no complexity or allocation acceptance threshold in this report.

#### Static stack reservations

`metrics.sh` includes the Linux image. To compare existing builds without
running either image, use the workspace environment and the final binaries
beside their resolved `.config` files.

```bash
.venv/bin/python k-fsw/tools/ci/metrics.py \
  --stack-image build/nucleo_l496zg/zephyr/zephyr.elf \
  --stack-image build/linux/zephyr/zephyr.exe \
  --output build/metrics/stacks.json
```

Each `stack_reservations` entry records the target, image and configuration
hashes, and the requested and linked bytes per recognized K-FSW stack.
The linked size can include guard space and alignment. The subtotal counts
identical address ranges once. Missing or ambiguous symbols, unknown requests,
undersized objects or partial overlaps leave `reserved_bytes` as `null` with
a reason. Check `coverage` and the individual rows before budgeting RAM.
For CSP over CAN, the requested bytes are the receiver count times the
stack size. The linked object covers the whole array. CAN and ZeroMQ both
use a local `rx_stack` symbol. When both are enabled, check the map file
before assigning bytes to either receiver. The report excludes kernel
stacks, dynamic allocations and Linux host stacks.
Use `resmon threads` on hardware to check remaining stack space under load.

### Both native widths

The [shared 64-bit state audit](64-bit-state.md) lists synchronization and
thread ownership for service and platform timestamps, sequences and counters.

Twister runs `native_sim/native/64` and the 32-bit `native_sim/native`. They
differ in pointer width, type alignment and structure padding, which is where
a vendored library's assumptions show up.

`kfsw.services.param_replies` links the vendored libparam, whose `param_list.c`
derives the record stride from `__alignof__(param_t)` and asserts it is 8.
`param_t` leads with a `uint64_t`, 8-aligned on x86-64 and 4-aligned under
`-m32`, so the suite failed to compile on the 32-bit target until the fork
pinned in `west.yml` set `_Alignas(8)` on that member.

Run one suite on one width with `-p`:

```bash
./k-fsw/tools/ci/unit.sh -s kfsw.services.param_replies -p native_sim/native
```

### Ground firmware upload

The clean `tests/k-ground-fwu-lite-smoke.sh` run uses `kfsw-ops` built by
`tools/k-ground` with no extra Kconfig or overlay. It checks the resolved
FWU lite and host-file defaults, rejects a missing host image, then sends,
validates and activates an image on a native receiver with only the lite
front end enabled. Slot readback must match the source bytes.

The hosted loss and contact cases keep the 200 ms reply timeout
through the last block. After upload the sender allows 2,000 ms for each control
reply. A new connection can then outlast the receiver's 200 ms wait on
the previous connection. The premature activation probe requires an
explicit invalid-state refusal and an unchanged receiver snapshot.
A lookup timeout fails that check. After validation, activation is sent
once. An unknown outcome requires reconciliation against the receiver.

The reset cases set the lite sender's timeout to 2,000 ms before the
first upload. The receiver still uses 200 ms. If the sender stops before
the selected reset point, the case fails without waiting ten minutes for
a marker. A successful reset still requires the exact flash offset and
readback of the interrupted and recovered slot.

Check `stats.json` in the printed evidence directory. `activation_requests`
must count exactly two requests, one premature and one after a successful
VERIFY. The bridge counts retries even if it drops them. `control_trace`
retains up to 32 recent control requests and replies. Match the request
ID, port and transfer generation. Check elapsed time and dropped bytes.
`control_trace_omitted` counts older events. The trace describes what
crossed the bridge. Use the node logs and flash readback for the result.
Golden recovery on physical CAN still requires HIL.

### CSP 1

`tools/ci/csp-v1.sh` repeats the CSP checks under CSP 1: the NUCLEO builds with
and without CAN, an address CSP 1 cannot carry fails the build, the CSP and
multi-KISS smokes pass, and a CSP 2 node gets no answer from a CSP 1 node. It
also runs the FWU lite and FTP update smokes under CSP 1 on clean and lossy
links, checking the receiver's CRC32 and byte count, 126 lite blocks or 105 FTP
blocks for the 20017-byte image, and retransmissions after loss. Robot's `fwu`
suite has the same exchanges tagged `software` and `csp1`, checked on the
remote PARAM replies the ground received. CSP 1 has five address bits, so the fixtures use
exact-node routes instead of `/14`, and separate `-csp1` builds. Unit suites that depend on
the address width have a `.csp1` scenario. CSP 1 is a compatibility option and
gets less exercise than the default CSP 2.

## Required evidence

The @ref boot_update_flowdown "boot and update flowdown" maps public SUIT and
MCUboot parents to local requirements, exact unit/Robot cases, deviations and
verification gaps. Coverage describes available tests; it does not report
physical execution.

Without arguments, `tests/hil/run.sh` only reports bench availability.
Robot can mark a valid dry run as PASS. The root suite starts with
`KFSW execution` set to `preview`. The counter requires both `executed` and a passing
`BuiltIn.Set Suite Metadata` setup on the root suite. A command-line metadata
override cannot turn a dry run into a passing result. Keep historical XML
and collect a fresh report for the current check.

`tests/requirements/` maps a few requirements to named test cases.
`software.json` selects twelve hosted Robot cases (boot and ready, parameters
across a restart, watchdog recovery, corrupt LittleFS and eight interrupted
uploads); `l496.json` selects
two physical ones on the NUCLEO (boot and ready, the reset reason and log across
a reset).
`tools/ci/robot-counts.py` requires each selected case to appear exactly once
with PASS. With `KFSW_ROBOT_ACCEPTANCE=1`, the Robot stage checks software
prerequisites, ignores `ROBOT_OPTIONS` so filters cannot narrow the run,
rejects skips and checks `software.json`. Default runs keep developer filters
and allow skips. CI repeats the manifest check after the stage succeeds.
To reproduce both checks from the workspace root, use the commands below.
Save any prior reports first. The stage replaces `robot/dry-run` and
`robot/software` under the output root.

```bash
KFSW_ROBOT_ACCEPTANCE=1 ./k-fsw/tools/ci/all.sh --stage robot &&
  python3 k-fsw/tools/ci/robot-counts.py "${KFSW_OUTPUT_ROOT:-build}/robot/software/output.xml" \
    --required k-fsw/tests/requirements/software.json
```

The board stage does not apply `l496.json`; check it by hand on the board
report:

```bash
python3 k-fsw/tools/ci/robot-counts.py "${KFSW_OUTPUT_ROOT:-build}/robot/board/board/output.xml" \
  --board --required k-fsw/tests/requirements/l496.json
```

The optional hash binding of a report to its image and `.config` is in
`tests/requirements/image-binding.md`; CI does not use it.

@ref requirements publishes the requirement definitions under
`tests/requirements/*/requirements.json`, including bootloader, watchdog and
filesystem obligations. `tools/requirement_trace.py --check` runs in
`quality.sh` and rejects schema errors, duplicate IDs across manifests, missing
or mismatched source selectors, missing Twister scenarios and an outdated
generated page. Robot tags are resolved through Robot's parser. The existing
HIL catalog checker enforces Robot and bench-script backlinks. Regenerate the
page explicitly with `tools/requirement_trace.py --write` after changing a
manifest; checking never rewrites it.

These are source-link checks. Execution results come from the existing
Twister, Robot and bench campaigns. The page retains missing verification,
partial evidence and deviations; a listed test supplies no execution PASS or
physical acceptance by itself.

### Hosted recovery

The software ROBOT job builds a separate `tests/linux-recovery` image using
`tests/config/linux-rx-stall.conf` and `tests/config/linux-watchdog.overlay`.
The Watchdog suite suspends the actual watched `main` thread, requires health
to name `app` and stop feeding, and requires a fresh boot before reconnecting
the existing ground process to the new flight PTY. Both nodes then ping over
CSP and ground reads `boot_reset_cause`. native_sim re-executes its process
and reports `0x00000002` (`software`), so this cannot prove a silicon watchdog
reset cause or retained diagnostics. A missing reset fails the case.

The Filesystem suite first checks healthy writable storage, then stops the
node and overwrites only its private LittleFS partition with non-erased
corruption. It validates the resolved reference layout before touching media.
Two boots against the same flash must report `@SERVICES degraded`, answer
fresh CSP parameters and ground-watchdog feeds, and refuse storage operations.
Recovery means continued commandable degraded operation: neither boot may
format or change the corrupt partition. No filesystem repair is expected.

From the workspace root, after building the standard Linux image:

```bash
KFSW_BUILD_DIR="$PWD/build/tests/linux-recovery" \
  KFSW_EXTRA_CONF_FILE="$PWD/k-fsw/tests/config/linux-rx-stall.conf" \
  KFSW_EXTRA_DTC_OVERLAY_FILE="$PWD/k-fsw/tests/config/linux-watchdog.overlay" \
  ./k-fsw/tools/build.sh linux
KFSW_ROBOT_OUT_DIR="$PWD/build/robot/recovery" \
  ./k-fsw/tests/hil/run.sh --suite Watchdog --suite Filesystem
```

Use a fresh output directory for each run. Add `--dryrun` to validate the
suites without starting nodes. `tests/recovery-smoke.py` also accepts either
`watchdog` or `filesystem`, `--executable` and `--output` for a single scenario.
Each Robot case stores stdout, node and bridge logs, resolved configuration,
devicetree and private flash files under its output tree. CI uploads Robot
diagnostics on success and failure. These are hosted software scenarios;
physical watchdog and filesystem acceptance remain separate.

## Analysis

These stages are not part of `all.sh`. Run them before a release or after a
change to memory handling. Each prints `<STAGE> RESULT: PASS` or `FAIL` and
keeps its output under `build/`.

| Stage | Finds | Time on a desktop |
| --- | --- | --- |
| `sca.sh` | GCC's `-fanalyzer`: null dereferences, leaks, use after free, along paths through the code. The NUCLEO image, plus the services only Linux carries, built with the board's compiler | under a minute |
| `asan.sh` | AddressSanitizer and LeakSanitizer over the unit suites, 64-bit native_sim | about 5 minutes |
| `codechecker.sh` | clang-tidy through CodeChecker, the same sources as `sca.sh`; HTML report in `build/codechecker/html`. `--tests-only` consumes existing UNIT compilation databases | depends on compilation variants |
| `sbom.sh` | SPDX 2.3 bill of materials for the NUCLEO image, in `build/sbom/spdx` | under a minute |
| `ubsan.sh` | Undefined behaviour in the unit suites | about 5 minutes |
| `footprint.sh` | Flash and RAM per symbol, see @ref footprint | under a minute |

`sca.sh` and `codechecker.sh` fail on a finding in a K-FSW repository; Zephyr,
its modules and the libcsp and libparam forks are left out. A finding reviewed
as a false positive is marked where it is, with a `codechecker_false_positive`
or `codechecker_intentional` comment and the reason. Install the pinned analysis
tools from the workspace root:

```bash
./.venv/bin/pip install -r k-fsw/tools/ci/analysis-requirements.txt
sudo apt-get install shellcheck
```

QUALITY runs ShellCheck at warning/error severity on tracked shell files under
`tools/` and `tests/`, including extensionless shell entrypoints. Third-party
directories are excluded. A missing checker or checker failure fails the stage.
Run `k-fsw/tools/ci/shellcheck.sh` for this check alone.

The application target compiles its C sources with PRIVATE `-Wextra -Werror`; these
options do not change dependency-library compilation. Zephyr checks Kconfig
during configuration. Undefined symbols and Kconfiglib validation warnings are
fatal; mismatches between assigned and effective values are reported but are
not fatal on the pinned version. Application configuration also appends
`--edtlib-Werror` through `EXTRA_GEN_EDT_ARGS`: deprecated properties and unknown
vendor prefixes become errors on the pinned Zephyr. Devicetree parsing, binding
validation and Kconfig checks run during builds. This does not make every dtc
warning fatal or check every possible Kconfig composition.

CI splits UNIT and UBSAN into four parts each with Twister's `--subset`.
Each worker runs `tools/ci/unit-parts.py passed` to check its report.
The aggregate job runs `tools/ci/unit-cases.py` on the full plan and each
set of four reports. A planned configuration must pass exactly once.
A missing part, a duplicate or a suite with no passing cases fails the job.

Twister discovers tests that some variants compile out. The audit checks
the combined cases for each source directory and platform, so a 64-bit run
cannot cover a missing 32-bit test. It prints the matching build for each
runtime skip. Only the documented alternatives in `unit-cases.py` count.
Two multi-boot tests need separate evidence. The boot budget and FWU
restart scripts each write a revision file after success, and the aggregate
job checks both against the checkout. Focused local runs need no artifacts
from other jobs.

Compiled objects are shared between build folders and kept between
runs; the release manifest job does not share them, because its two builds must
be independent.

Each UNIT part runs the following after Twister, without another build:

```bash
k-fsw/tools/ci/codechecker.sh --tests-only build/twister
```

The test profile enables `bugprone-sizeof-expression`,
`bugprone-suspicious-memset-usage`, `bugprone-misplaced-widening-cast` and
`clang-analyzer-core.*` through an explicit clang-tidy configuration, since
CodeChecker's normal checker selection omits the analyzer group. Dependency
macro false positives use narrow `NOLINT` directives with a reason. The profile
selects owned `.c` translation units under `tests/`,
excludes third-party directories and retains distinct working-directory/command
variants. Any finding in the selected tests fails this curated gate. The normal
application analysis retains its MEDIUM-or-worse gate for the application and
the four K-FSW dependency repositories, resolved by path rather than checkout
name. Dependency findings must be reported to their owner.

An empty merged selection, malformed input, analyzer failures, incomplete test
analysis or failed report exports fail the stage. Test reports and analyzer logs are in
`build/codechecker-tests/`; CI uploads them separately from the application
reports. `KFSW_OUTPUT_ROOT` changes both analysis output locations. Test C files
outside the UNIT build selection, including HIL and standalone testbench
programs, have no compilation database in that run and are not covered by this
profile. These are software checks and provide no physical acceptance evidence.

Not in place yet: clang as a second compiler and sparse, which need system
packages, and LTO. LTO does not link on the pinned Zephyr: it needs
`ISR_TABLES_LOCAL_DECLARATION`, which conflicts with the shared interrupts this
composition builds with, so the saving has never been measured. @ref
project_status carries that lever with the others.

## Linux diagnostics

The integration stage includes the ground-tool tests and the HK capture and
replay fixture. To add the optional CSP tools fork, from `k-fsw`:

```bash
tools/kfsw-linux build
tools/kfsw-linux csp-tools build
tools/kfsw-linux diagnostics ../build/diagnostics/run-1
```

The fixture starts its own native node and keeps its console, flash file and
captures in the new output directory. Focused tests
are `tests/ground/` and the Twister suite `kfsw.comms.ifstats`. Robot's
`diagnostics` suite has software cases and one physical case, not yet run;
`tests/hil/diagnostics/README.md` lists its bench inputs and side effects.

## Bench tests

Physical tests can flash or reboot the target and clear saved parameters.
Start from the west workspace root.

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

3. Confirm the probe serial and console belong to the intended board.
   Check wiring, bitrate and power. Back up the current image and settings
   and confirm how to restore them before running the selected cases.

   ```bash
   ./k-fsw/tests/hil/run.sh board
   ```

The shapes are `software`, `terminal`, `board`, `board-uart`, `board-can` and
`radio`. Named runs check the base inventory once and export those devices to
Robot. Hosted selections skip USB and physical CAN discovery. For `radio`, set
`KFSW_RADIO_SERIAL` and `KGROUND_HOLYBRO_DEVICE` explicitly to the same
confirmed host radio. The firmware test erases the selected board and
installs two images. Confirm the probe, console and radio before starting it.

Every `board-uart` run needs the L496 ST-LINK debug console and a separate
FTDI adapter for preflight, even with a single `--id`. Keep the L496 console
connected when testing the F746. Confirm the probe for each connected
board and the FTDI wiring. Both UART smoke cases flash their targets.

| Case ID | Connect the FTDI adapter to | Set for this run |
| --- | --- | --- |
| `uart.debug-shell-csp` | L496 USART3 | `KFSW_FTDI_BOARD=nucleo_l496zg` (default) |
| `uart.f746-csp` | F746 USART6 | `KFSW_FTDI_BOARD=nucleo_f746zg` |

Run the cases separately. Export `KFSW_FTDI_BOARD` to match the physical
connection. The runner skips cases for the other board. Diagnostics and
firmware batches require the L496. If set, `KFSW_DIAGNOSTICS_SHELL`
must match the debug console of the board wired to the adapter and
`KFSW_DIAGNOSTICS_KISS` must match `KFSW_FTDI_DEVICE`. A named bench run compares Robot's
effective port variables with the preflight settings before touching a
board. Change the environment and rerun preflight to select another port.

For another L496 probe, set `KFSW_L496_STLINK` and the matching
`KFSW_DEBUG_SERIAL` path under `/dev/serial/by-id/`. The board-specific probe
takes precedence over `KFSW_STLINK_SERIAL`. For the F746, use
`KFSW_F746_STLINK` and `KFSW_F746_DEBUG_SERIAL`. A console cannot double
as an FTDI or radio port.

The `board-can` shape checks the L496 and a physical CAN adapter. Mesh cases
also need the F746 on the same bus. Two-link limits need a separate FTDI wired
to the L496. The CAN smoke, accounting and mesh scripts read the private
`tests/hil/stm32/nucleo-l496zg/can-bench.env`. Confirm that file agrees with
the selected bus. Run `fwu.can-interrupted` alone on its prepared baseline.
The standard CAN update installs a different image. Its readbacks need a
new directory. To repeat the case, set `KFSW_FWU_CAN_OUTPUT` to a fresh path.

### Plan a Robot run offline

Put `--plan` before the shape to print YAML without probing a bench, starting
tmux or a test, or changing the output directory. Planning needs Robot
Framework and PyYAML. It checks the catalog and its requirement links, then
uses Robot's tag filters on the same suites as a run.

```bash
./k-fsw/tests/hil/run.sh --plan terminal
./k-fsw/tests/hil/run.sh --plan terminal --id terminal.storage --id terminal.ftp
./k-fsw/tests/hil/run.sh --plan board-uart --id uart.f746-csp
./k-fsw/tests/hil/run.sh --plan board-can --exclude destructive
```

The CAN preview still includes `can.unacked-frame-not-sent`. When run, this
test takes the adapter down and attempts to restore it on exit. Reserve the
adapter before running the selection.

Each batch groups consecutive tests with the same hardware, destructive
status and terminal runner requirement. The `tmux` flag identifies tests using
the pinned terminal library. It drives subprocesses over pipes. Each case lists
its catalog preconditions. The plan keeps Robot's order because one test
can change the image the next test finds. `measured_seconds` sums recorded
durations and stays `null` if none were measured. Check `unknown_durations`
before reserving bench time.
The plan cannot predict runtime skips or confirm that equipment is available.

Use the same exact `--id` arguments to plan and run cases. Duplicate IDs or
IDs outside the filtered shape fail before device discovery. Standalone
scripts have separate catalog entries and are outside the Robot plan. You
can also quote the full `selector` with `--test`.

```bash
./k-fsw/tests/hil/run.sh terminal --id terminal.storage --id terminal.ftp
```

The planner accepts Robot's `--suite`, `--test`, `--include` and `--exclude`
filters. Multiple includes are alternatives within the shape. For example,
`terminal --include can` selects no cases and cannot run a physical CAN test.
Named physical shapes reject `--settag` because changing tags after selection
could remove a required fixture check. Direct Robot options without a shape
bypass bench preflight.

### Sharing a bench

`tests/hil/run.sh` and `tools/ci/board.sh` use the same exclusive `flock`.
A physical shape takes the lock before preflight and holds it through Robot
teardown. The board suite holds it across all cases, including nested shapes.
A competing run exits with status 75 and names the busy lock file.

The default is `$XDG_CACHE_HOME/kfsw/hil.lock` or `$HOME/.cache/kfsw/hil.lock`.
The lock path must be absolute because the runners can use different working
directories. When accounts share a fixture, set `KFSW_HIL_LOCK_FILE` to the
same writable regular file in a trusted directory outside the build and test
output directories. Keep the file in place between runs. Symlinks are
rejected. Standalone scripts and direct `python -m robot` commands bypass
the lock. Coordinate them with the bench operator.

Plans, dry runs, `software` and `terminal` normally need no lock. A named
physical dry run still checks the bench inventory. Without a shape, the
runner locks when Robot selects any physical case or reads a previous report
to rerun failures. Custom parsers, listeners or additional pre-run modifiers
can change the selection, so the runner takes the lock for those executions too.

Back up the bench before a physical run. Neither runner restores the
original image, saved parameters or radio settings automatically. After
success, failure or interruption, follow the scenario's restoration procedure
and verify the expected image and settings before handing the bench back.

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

Keep the source commits, configuration, device identities, routes, interface
counters and console logs with each result. @ref project_status has the
recorded coverage.

### The board suite

Before a tag, prepare and back up the bench, then run:

```bash
./k-fsw/tools/ci/all.sh --suite board
```

This runs the software sequence, then `tools/ci/board.sh`, which can also run
on its own.

The board suite runs the following cases in order.

1. CAN acceptance, then encrypted radio, before the other cases overwrite
   their baselines. Each skips without its inputs.
2. Robot's `board`, `board-uart`, `board-can` and `radio` shapes.
3. The standalone watchdog, health, MCUboot rollback, Golden automatic
   start, Golden hang in its trial and confirmed forms, damaged Golden,
   Golden recovery, CAN limit (`tests/hil/limits/released-over-can.sh`) and
   CAN mesh checks.
4. The FRDM shell check, when its probe and serial path are present.
5. `tools/f746-proof.sh build`, an offline build and image check with no
   hardware IO, when `KFSW_MCUBOOT_KEY` or
   `~/.config/kfsw/mcuboot-signing-key.pem` is readable.

The Golden cases run in a fixed order. `golden-hang-confirmed` ends with the
board running Golden and no flight image, and `golden-corrupt` flashes the
flight image back, so a case placed between them starts from Golden.

These cases reflash boards, rewrite firmware slots and Golden, and reset
nodes. Radio update takes tens of minutes; CAN acceptance adds an hour. Button acceptance and the Pico shell smoke always print NOT RUN because
they need a person; run them separately (@ref development).

| Case | Prepare | Supply |
| --- | --- | --- |
| CAN acceptance | Install and confirm the probes-enabled baseline in `tests/hil/fwu/README.md`; set `KFSW_FWU_CAN_ACCEPTANCE_READY=1` | `KFSW_FWU_CAN_GROUND`, `KFSW_FWU_CAN_IMAGE`, `KFSW_FWU_CAN_FLASH` (the ground flash holding `/candidate.bin`) |
| Encrypted radio | Prepare the baseline in `testbench/radio-uhf/holybro/README.md`; set `KFSW_RADIO_CRYPTO_READY=1` | `KFSW_RADIO_CRYPTO_GROUND`, `KFSW_RADIO_CRYPTO_KEY_FILE` |

CAN acceptance resets interrupted secondary-slot erases and writes. Encrypted
radio leaves its key configured. The usual preflight serial and CAN overrides
apply.

A case that cannot run prints NOT RUN with its reason, and the final line
names the skipped shapes and cases. Missing hardware, scripts or tools do not
fail the command; a case that runs and fails does. Record every NOT RUN in the
tag notes.

### HIL description catalog

`tests/hil/catalog.yaml` describes every Robot case under `tests/hil`, shell
and Python bench tests under `tests/hil` and `testbench`, and the standalone
bench entry points registered in `tools/hil/test_descriptions.py`:
`hil-smoke.sh`, `hk-smoke.sh`, `uart-csp-smoke.sh`, `param-tables-smoke.sh`,
`diagnostics-smoke.py`, `csp-iperf-smoke.py`, `command-retry-smoke.py`,
`fbo-utc-smoke.py` and `journal-smoke.py`, all under `tests`.
Wrappers and their Python entry points each have an entry. One script entry
describes all its supported modes.

From `k-fsw`, validate the catalog without running a test:

```bash
python tools/hil/test_descriptions.py check tests/hil/catalog.yaml tests/hil --repo-root .
python tests/hil-descriptions-test.py
```

`quality.sh`, `tools/ci/robot.sh` and direct `tests/hil/run.sh` runs check the
catalog before execution. Missing descriptions, removed tests, ambiguous Robot
suite/case identities and invalid requirement links fail the check. The runner
adds documentation and catalog tags with an absolute pre-run modifier path;
existing Robot tags remain in the report.

To add a test, copy a nearby catalog entry and give it a unique, stable `id`.
Robot entries use the file suite name and exact case heading as `suite` and
`test`. The suite name follows Robot's filename normalization, for example
`diagnostics-reset.robot` becomes `Diagnostics-Reset`. Script entries use
`kind: script` and a canonical repository-relative `path` instead:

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

Every entry requires `purpose`, `tags`, `requirements`, `hardware`,
`duration_s`, `destructive`, `preconditions` and `evidence`. Strings must be
nonempty; list fields contain strings. Duration is a nonnegative finite number
or `null` when unknown. Existing hosted durations came from the upstream
2026-12-05 run; they are historical measurements, not acceptance evidence.
Keep physical durations unknown until measured. Record actual wiring, image
and configuration prerequisites, supported modes and evidence locations.

Set `destructive: true` if any mode, setup or helper can reset, erase or flash
a physical board or overwrite stored journal records. This includes wrappers
that provision firmware before their checks. A fresh hosted flash file alone does not make a test destructive.
For a bench run that excludes those Robot cases:

```bash
./k-fsw/tests/hil/run.sh board --exclude destructive
```

The `board` and `board-can` shapes check optional fixture tags before
attempting to clear the saved parameter snapshot for the first selected
destructive test. An interruption test uses its prepared baseline and skips
if an earlier test may have overwritten it. `--exclude destructive` and
Robot's `--dryrun` skip the clear. Only the bench echo benchmark clears its
old `iperf-bench` directory after checking the required inputs.

Remaining cases can still change clocks, parameters, files or interface state.
Script entries describe scripts; the modifier neither executes them nor filters
direct script invocations. Check a script's entry and options before running it.
Manual button acceptance still needs human observation. Software checks do not
establish physical acceptance. Preserve bench `.env` files and radio settings,
and follow the scenario's restoration procedure.

Preserve Robot selection requirement IDs from `tests/requirements/software.json`
and `l496.json`. Add each requirement ID exactly as recorded whenever
`tests/requirements/*/requirements.json` names the Robot case as a
verification. The checker reads those manifests and the execution selections
using JSON. Every catalog requirement must exist; each explicit Robot
verification must match its source file, suite and exact case and have its ID
in the corresponding catalog entry. Robot IDs must exactly equal the IDs
derived from those manifests. Script IDs must exactly equal the IDs from
verification records naming that catalogued script path; missing and unbacked
IDs are rejected. A `test: none` gap stays a gap.

Discovery excludes eight shell helpers, relative to `tests/hil`: `run.sh`,
`preflight.sh`, `shapes.sh`, `resources/board.sh`,
`resources/clear-parameters.sh`, `resources/refill-attempts.sh`,
`stm32/nucleo-l496zg/can-up.sh` and
`fwu/can-images.sh`. The Python
`software-preflight.py`, `resources/Ground.py` and `resources/4800baud_link.py`
are infrastructure too. New `.sh` and `.py` files in the declared roots need
entries unless they are reviewed infrastructure exclusions. Register additional
standalone bench paths in `STANDALONE_SCRIPTS` when adding them under `tests`.

#### Format extension for upstream

The vendored implementation comes from `dgonzalez97/robot-terminal-runner`
commit `3ce5f98fc3e0b1216b97470c175b5f30391a5b8d`; its MIT notice is alongside
`tools/hil/test_descriptions.py`. Changes to propose upstream:

- Optional `kind: robot` preserves the legacy Robot shape and normalized output.
- `kind: script` requires `path` and disallows `suite`/`test`. Common metadata
  stays the same; script paths and IDs must be unique. Absolute, traversal,
  noncanonical and escaping symlink paths are rejected.
- The modifier indexes Robot entries only and keeps existing tags.
- `run_check(catalog, robot_paths, *, repo_root=None)` and CLI `--repo-root`
  retain the two-argument Robot API. Script coverage requires a repository root.
  Project inventory and requirement checks are enabled explicitly by that root.
  Coverage errors return 1, argument errors return 2, and success prints `ok`.
- K-FSW's discovery roots, helper exclusions, standalone registry and requirement
  manifests are project policy; other projects should supply their own inventory.
