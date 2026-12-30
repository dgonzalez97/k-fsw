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
| `quality.sh` | `tests/build-options-test.sh` and `tests/ci-suite-test.py` (the build and CI scripts against stubs), the synthetic F746 proof tests, the release evidence and manifest fixture tests, requirement schema/reference and generated-page checks, ruff, clang-format, the description and health slot checks, cppcheck, ShellCheck |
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
`software.json` selects twelve hosted Robot cases (boot and ready, parameters
across a restart, watchdog recovery, corrupt LittleFS and eight interrupted
uploads); `l496.json` selects
two physical ones on the NUCLEO (boot and ready, the reset reason and log across
a reset).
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

CI splits UNIT and UBSAN into four parts each with Twister's `--subset`, and
`tools/ci/unit-parts.py` then checks that every suite in the plan ran in exactly
one part. Compiled objects are shared between build folders and kept between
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

Empty or malformed databases, analyzer failures, incomplete test analysis and
report-export failures fail the stage. Test reports and analyzer logs are in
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
on its own. The wrapper requires `flock` and holds an exclusive lock from
before preflight until it exits. A concurrent run using the same lock file
exits with status 75. The default file is `$XDG_CACHE_HOME/kfsw/hil.lock`,
or `$HOME/.cache/kfsw/hil.lock` if `XDG_CACHE_HOME` is unset. Set
`KFSW_HIL_LOCK_FILE` to a shared writable path when accounts with different
cache directories use the same fixture. Coordinate standalone HIL scripts
with the bench operator, as they do not acquire this lock.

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

Discovery excludes seven shell helpers, relative to `tests/hil`: `run.sh`,
`preflight.sh`, `shapes.sh`, `resources/board.sh`,
`resources/clear-parameters.sh`, `stm32/nucleo-l496zg/can-up.sh` and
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
