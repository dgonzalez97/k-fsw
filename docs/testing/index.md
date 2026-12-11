# Tests {#testing}

Run the checks that cover the change. From the workspace root:

```bash
./k-fsw/tools/ci/quality.sh
./k-fsw/tools/ci/unit.sh
./k-fsw/tools/ci/integration.sh
```

Before a commit, run `./k-fsw/tools/ci/all.sh`. It defaults to
`--suite software`: the Zephyr patch check, the manifest, the CI builds, the
metrics report, the ICD check, the golden recovery builds (`golden.py`), then `quality.sh`,
`unit.sh`, `coverage.sh`, `integration.sh`, `csp-v1.sh`, `valgrind.sh`,
`robot.sh` and `docs.sh`.

| Stage | Also runs |
| --- | --- |
| `quality.sh` | `tests/build-options-test.sh` and `tests/ci-suite-test.py` (the build and CI scripts against stubs), the synthetic F746 proof tests, the release evidence tests, requirement schema/reference and generated-page checks, ruff, clang-format, the description and health slot checks, cppcheck |
| `unit.sh` | Twister on both native widths over `tests/unit` and `kfsw-modules/tests`, then the FWU recovery guard and restart check |

The exit status of `all.sh` is the verdict. Every stage prints
`<STAGE> RESULT: PASS`, and `set -Eeuo pipefail` stops the run at the first
failure, so a log that ends mid-stage failed there. Doxygen writes its
warnings to `build/docs/doxygen-warnings.log`, not the console, with
`WARN_AS_ERROR` set: a failing documentation build stops before its result
line with nothing unusual on screen.

For a focused native suite:

```bash
./k-fsw/tools/ci/unit.sh -s kfsw.services.fwu
```

### Published software metrics

`tools/ci/metrics.sh` builds Linux, runs startup, `status` and one `resmon sample`
for two simulated seconds, and writes `build/metrics/metrics.json`. The Linux CI
build uploads this directory as `software-metrics`, including the raw log,
resolved configuration and image/configuration hashes. `all.sh` runs it too.
`tests/metrics-test.py` checks the report in the quality stage.

Each metric carries a numerator, denominator, unit and status. Unknown values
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
front end enabled. Slot readback must match the source bytes. Loss and contact
resume runs use shorter reply timeouts and fewer retries. These are hosted
UART/KISS checks; Golden recovery over physical CAN still requires HIL.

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

`tests/requirements/` maps a few requirements to named test cases.
`software.json` selects two hosted Robot cases (boot and ready, parameters
across a restart); `l496.json` selects two physical ones on the NUCLEO (boot
and ready, the reset reason and log across a reset).
`tools/ci/robot-counts.py` checks a Robot report against a selection: each
selected case must appear exactly once, with PASS. The Robot CI job checks
`software.json` after its scenarios run:

```bash
python3 k-fsw/tools/ci/robot-counts.py build/robot/software/output.xml \
  --required k-fsw/tests/requirements/software.json
```

The board stage does not apply `l496.json`; check it by hand on the board
report:

```bash
python3 k-fsw/tools/ci/robot-counts.py build/robot/board/board/output.xml \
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

## Analysis

These stages are not part of `all.sh`. Run them before a release or after a
change to memory handling. Each prints `<STAGE> RESULT: PASS` or `FAIL` and
keeps its output under `build/`.

| Stage | Finds | Time on a desktop |
| --- | --- | --- |
| `sca.sh` | GCC's `-fanalyzer`: null dereferences, leaks, use after free, along paths through the code. The NUCLEO image, plus the services only Linux carries, built with the board's compiler | under a minute |
| `asan.sh` | AddressSanitizer and LeakSanitizer over the unit suites, 64-bit native_sim | about 5 minutes |
| `codechecker.sh` | clang-tidy through CodeChecker, the same sources as `sca.sh`; HTML report in `build/codechecker/html` | under a minute |
| `sbom.sh` | SPDX 2.3 bill of materials for the NUCLEO image, in `build/sbom/spdx` | under a minute |
| `ubsan.sh` | Undefined behaviour in the unit suites | about 5 minutes |
| `footprint.sh` | Flash and RAM per symbol, see @ref footprint | under a minute |

`sca.sh` and `codechecker.sh` fail on a finding in a K-FSW repository; Zephyr,
its modules and the libcsp and libparam forks are left out. A finding reviewed
as a false positive is marked where it is, with a `codechecker_false_positive`
or `codechecker_intentional` comment and the reason. CodeChecker needs
`./.venv/bin/pip install codechecker clang-tidy`.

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

Physical tests are opt-in, and some flash or reboot the target. Check the
board, wiring, bitrate and power first.

1. Ask the bench what it can serve:

   ```bash
   ./k-fsw/tests/hil/preflight.sh
   ```

   It reports the debug UART, a second serial adapter, a radio port, a CAN
   interface that is up, and which of the six bench shapes can run.
2. Run one shape:

   ```bash
   ./k-fsw/tests/hil/run.sh board
   ```

The shapes are `software`, `terminal`, `board`, `board-uart`, `board-can` and
`radio`; `tests/README.md` says what each needs and covers. A shape the bench
cannot serve is refused with the reason before it starts.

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
on its own. In order, it runs:

1. CAN acceptance, then encrypted radio, before the other cases overwrite
   their baselines. Each skips without its inputs.
2. Robot's `board`, `board-uart`, `board-can` and `radio` shapes.
3. The standalone watchdog, health, MCUboot rollback, Golden automatic
   install, Golden hang in its trial and confirmed forms, damaged Golden,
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

Discovery excludes six shell helpers, relative to `tests/hil`: `run.sh`,
`preflight.sh`, `shapes.sh`, `resources/board.sh`,
`stm32/nucleo-l496zg/can-up.sh` and `fwu/can-images.sh`. The Python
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
