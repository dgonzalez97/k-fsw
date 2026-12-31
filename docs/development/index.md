# Contributing {#development}

[TOC]

## Start a change

Keep one responsibility per branch, with the tests and docs that change
needs. Save existing work before updating any repository.

Before switching branches or updating Zephyr, follow the patch removal
steps in @ref update_workspace. Keep any local dependency edits separate.

From the workspace root:

```bash
git -C k-fsw status -sb
git -C k-fsw switch develop
git -C k-fsw pull --ff-only
. .venv/bin/activate
west manifest --validate
west update
./k-fsw/tools/zephyr-patch.sh
```

Dependencies normally end up detached at their manifest SHA. Create a branch
before committing changes in one.

## Branches and commits

Push changes to `develop`, directly or through a feature PR. Update `main`
only by merging reviewed release changes; do not push commits directly to it.
Tag the release merge only after its CI/CD checks pass. Fix failed checks
through `develop` and merge the correction before releasing.
Keep unreleased work on `develop`; do not move published tags.

Use `<type>/<issue>-<slug>`, or `<type>/<slug>` when no issue exists.

| Type | Example |
| --- | --- |
| Feature | `feature/42-command-router` |
| Fix | `fix/43-storage-timeout` |
| Refactor | `refactor/23-param-csp` |
| Documentation | `docs/wiki-layout` |

Check your identity before committing:

```bash
git config user.name
git config user.email
```

The subject is one or two uppercase subsystem or change-type tags, then the
thing that changed as a noun phrase:

```text
[MODULES] Button debounce fix
[PLATFORM] Reset cause support
[SHELL] Help line width fix
```

The first tag names the subsystem or kind of change, such as `[MODULES]`,
`[PLATFORM]`, `[SHELL]` or `[DOCS]`. The optional second tag names the feature.
Never use `[BACKLOG]`. Capitalise the first word of the description. Keep the
subject under about 72 characters, with no trailing period.

Use a body when the reason or evidence needs explanation, wrapped at 72
characters. Put backlog card IDs such as `B204` or `item-57` in the body,
not in the subject.

Make one commit per coherent change; related fixes in the same area go in the
same commit.

## Pull requests

Use the same title format as commits. Keep the body to the change, relevant
checks, and issue number if there is one:

```text
[DOCS] Task grouping and demo colours

Checked: Doxygen, PDF, links, desktop and mobile layout.
```

Before opening the PR:

```bash
git status --short
git diff --stat
git diff --check
```

Run the checks that cover the change; @ref testing lists them. A docs change
needs Doxygen, the PDF, the link checks and a look at the result. Record a
physical test only when someone observed it on the bench.

## Change a west dependency

Each reusable repository has its own branch and PR. The composition PR pins
the dependency commit and contains the integration changes.

1. Branch from the dependency's current manifest pin.
2. Implement, test, and commit there.
3. Publish the dependency branch and open its PR.
4. Copy its exact SHA into `k-fsw/west.yml`.
5. Test the composition and open the `k-fsw` PR.
6. Merge the dependency first, then the composition.

For example, inside `kfsw-services`:

```bash
git status -sb
git switch -c feature/30-new-service
```

After publishing the dependency commit, from the workspace root:

```bash
git -C kfsw-services rev-parse HEAD
# Put this SHA in k-fsw/west.yml.
west manifest --validate
west update kfsw-services
git -C kfsw-services rev-parse HEAD
```

The checked-out SHA must match the manifest, and hosted CI must be able to
fetch it from the declared remote.

## Forked dependencies

`libcsp` and `libparam` are pinned to K-FSW forks, `dgonzalez97/kfsw-libcsp`
and `dgonzalez97/kfsw-libparam`. Check `west.yml` for the exact revisions and
each fork's `KFSW.md` for its changes from upstream.

Carry a change as one commit with its reason in the message, rebase the branch
onto upstream instead of merging upstream into it, and move the `west.yml`
revision the same way as any other dependency. Before tagging a release, check
whether upstream has new commits or tags since the pin.

A merge commit preserves the pinned SHA. Squash or rebase produces a new
SHA; update the pin and rerun composition CI if either is used. Do not
rewrite a commit already pinned by another PR.

## Choose the repository

| Change | Repository |
| --- | --- |
| Time, reset, watchdog, storage mechanism | `kfsw-platform` |
| Reusable service behaviour | `kfsw-services` |
| CSP, routing, packet buffers, transports | `kfsw-comms` |
| Device or subsystem client | `kfsw-modules` |
| Startup, targets, shell adapters, tools, integration tests, docs | `k-fsw` |

Public APIs go in that repository's `include/kfsw/` headers and private
helpers in its source tree. Put module shell handlers inside the module,
behind its own `*_SHELL` Kconfig option. The app supplies shared parents for
all enabled children, including UHF when CSP is off.

Board or SoC-specific platform code belongs in
`kfsw-platform/boards/<board>/`, with board-local Kconfig and source selection.
Provide a generic unsupported fallback for other compositions. Zephyr driver
adapters that do not name a board stay generic.

Sensor modules select the platform's shared sensor workqueue by default.
Offer a module-specific private queue option with default `n` when measured
latency requires isolation. Allocate neither queue without a sensor backend,
and keep hardware I/O outside cache locks.

For a new service, add its Kconfig dependencies, conditional build, public
API, application startup, and tests for enabled and disabled configurations.
Use devicetree for devices and wiring. See @ref architecture.

## VS Code and debugging

Open the multi-repository workspace:

```bash
code k-fsw/K-FSW.code-workspace
```

It includes the five project repositories and `build/active`. Select the
compilation database for the target you are editing:

```bash
./k-fsw/tools/build.sh linux
./k-fsw/tools/select-intellisense.sh linux
```

Use `nucleo_l496zg` for MCU configuration. The selector updates symlinks to
the selected build; it refuses to overwrite regular files. Rebuild to
refresh generated headers and `compile_commands.json`.

For NUCLEO debugging, run these in separate terminals:

```bash
./k-fsw/tools/debugserver.sh nucleo_l496zg
./k-fsw/tools/debug.sh nucleo_l496zg
```

Use `build/nucleo_l496zg/zephyr/zephyr.elf` and check that build's
`.config` and `zephyr.dts` when diagnosing target-specific behaviour.

## Documentation

Edit guides under `docs/` and document public C APIs in their headers. For a
procedure, give the command, the expected result and its limits. Link to
upstream references for RTOS and protocol background.

Draw diagrams as fenced code blocks marked `mermaid`. GitHub draws them in
place, and `tools/docs/build.sh` passes them through `tools/docs/mermaid-filter.py`
so the HTML manual draws the same source with a pinned Mermaid release. To read
the manual offline, point `KFSW_MERMAID_JS` at a local `mermaid.min.js` before
building. The PDF shows the diagram source.

From the workspace root:

```bash
./k-fsw/tools/docs/build.sh
./k-fsw/tools/docs/pdf.sh
git -C k-fsw diff --check
```

Check navigation, images, tables, and links in HTML and PDF. Keep generated
output out of Git. Update @ref project_status from source and recorded
test results when capabilities change.

## Bench gate before a tag

Software CI shows that the code builds and behaves in simulation. Whether the
board keeps a log across a reset, answers over CAN, or comes back from an
interrupted update needs the bench, so the bench runs before a tag. Back the
bench up first.

| Step | Command | Needs |
| --- | --- | --- |
| 1 | `tests/hil/preflight.sh` | device inventory; confirm wiring separately |
| 2 | `tools/ci/all.sh --suite board` | software first, then every available automatic board check; reflashes and resets boards |
| 3 | `tests/hil/shell-smoke.sh rpi_pico_w` | a person to copy the UF2 and reconnect the console |
| 4 | `tests/hil/button-test/button-acceptance.sh` | a person to press the button and judge its behaviour |

Step 2 reports steps 3 and 4 as NOT RUN. CAN acceptance and encrypted radio
need prepared baselines and inputs (@ref testing); run them separately if
another fixture has replaced those baselines.

Record which steps ran, which were skipped for want of hardware, and the exact
output of each. The tag notes list the skipped steps.

### Preconditions that nothing checks for you

Every one of these has cost a bench session at least once.

- **Export the devices.** `run.sh <shape>` does it from `preflight.sh`. Calling a
  fixture directly does not, and the numbered `/dev/ttyACM*` you get by default
  is whichever board enumerated first.
- **Flash the image the fixture expects.** `can.robot` runs the CAN fixture with
  `--no-build`, so it tests whatever is already on the board. Build and flash it
  first, or run the fixture without Robot so it builds.
- **Clear the CAN error counters.** They saturate and stay saturated. The CAN
  fixture refuses to start unless the interface is `ERROR-ACTIVE`, and one of its
  assertions wants the counters at zero, so a bus that misbehaved earlier fails a
  run that is otherwise clean. Bring it up again:
  `sudo tests/hil/stm32/nucleo-l496zg/can-up.sh 500000 normal`
- **Set the SocketCAN transmit queue.** The same `can-up.sh` command sets and
  verifies `txqueuelen 1000`. Check `ip -details link show can0` for `qlen 1000`
  or higher. The default queue of 10 can drop CFP1 FWU frames and leave the
  native driver's CAN TX waiting for a completion that never arrives. The
  `board-can` preflight and both CAN FWU scripts reject a short or missing
  queue length. Software tests on the default `vcan0` do not use this queue.
- **One ground profile per build directory.** `tools/k-ground` includes the
  profile and node number in each build directory, so `kfsw-gnd-can`,
  `kfsw-gnd-uhf` and a local `-bench.env` variant never overwrite each other's
  configuration. For example, CAN uses `build/k-ground/kfsw-gnd-can-node-17`;
  CSP v1 adds the `-csp1` suffix.
- **A serial bridge needs its driver.** On a kernel that builds `ftdi_sio` as a
  module it has to be loaded, and a module whose BTF does not validate has to have
  that section stripped before it will load.

### Firmware update over CAN

This one changes the board: it installs MCUboot and moves the application into a
signed slot. Back the board up first, and keep the backup until the tag is out.

```bash
OCD=$ZEPHYR_SDK_INSTALL_DIR/hosttools/sysroots/x86_64-pokysdk-linux/usr/bin/openocd
S=$ZEPHYR_SDK_INSTALL_DIR/hosttools/sysroots/x86_64-pokysdk-linux/usr/share/openocd/scripts
$OCD -s $S -f ../zephyr/boards/st/nucleo_l496zg/support/openocd.cfg \
  -c init -c "reset halt" \
  -c "dump_image board-backup.bin 0x08000000 0x100000" \
  -c "reset run" -c shutdown
sha256sum board-backup.bin > board-backup.sha256
```

That is the whole 1 MB, so it covers the application, the golden region at
`0x080c0000` and LittleFS at `0x080f0000` without having to reason about which
matters. Restore it the same way with `flash write_image erase`.

Program only the bootloader and the image slots. Do not pass `--erase` to
`west flash`: the openocd runner has `stm32l4x mass_erase 0` configured as its
erase command, which takes the golden region and LittleFS with it.

Then follow `tests/hil/fwu/README.md`, which builds the ground node and the two
signed images, installs the baseline, and runs the acceptance.

The acceptance leaves the board running the candidate, and a second run
refuses because the candidate and running revisions must differ. Reinstall and
confirm the baseline between runs.

Robot runs the same acceptance when both images are named:

```bash
export KFSW_FWU_CAN_GROUND=$B/ground/zephyr/zephyr.exe
export KFSW_FWU_CAN_IMAGE=$B/after/app/zephyr/zephyr.signed.bin
tests/hil/run.sh board-can
```

Without them that case is skipped and reported as NOT RUN.

## Release builds

`tools/release.py` checks the source and signing inputs, builds twice, and
compares the unsigned application payloads. For each application build it
verifies the compiler, signature, version and bootloader trust key. It repeats
these checks on the L496 recovery image before copying it into the bundle.
A missing L496 recovery profile fails the build. Other targets have no
recovery image in this bundle. The command creates no tag and publishes
no artifacts.

Use `tools/release.py freeze` to record the active west checkouts. For projects
pinned to full commit IDs, both freeze and validation require the declared
revision. For tags and branches, verify the intended commit before freezing.
The input check compares every checkout with its recorded commit.

Use the MCUboot profiles in @ref firmware_update, then set:

| Input | Value |
| --- | --- |
| `KFSW_IMAGE_VERSION` | MCUboot version, for example `1.0.0+0` |
| `KFSW_RELEASE_SOURCE` | Full `k-fsw` commit SHA |
| `KFSW_RELEASE_MANIFEST` | Frozen manifest from `tools/release.py freeze` |
| `SOURCE_DATE_EPOCH` | Fixed source timestamp, in Unix seconds |
| `ZEPHYR_SDK_INSTALL_DIR` | SDK directory |
| `KFSW_RELEASE_COMPILER_SHA256` | SHA256 of the SDK's `arm-zephyr-eabi-gcc` |
| `KFSW_MCUBOOT_KEY` | Private ECDSA P-256 signing key; development keys are rejected |

From `k-fsw`, with the workspace virtual environment active:

```bash
python tools/release.py check
python tools/release.py build --output ../build/release-1.0.0
```

The output directory must be new. Keep `artifacts/release.json` with the images;
it records sources, compiler and build tool versions, public-key fingerprint,
and artifact hashes. Install `tools/ci/requirements.txt` in the workspace virtual
environment before running the release tool.

The bundle has `schema_version: 1`, a `target`, and an overall `status` of
`PASS` or `FAIL`. `results` records the requirements check, input checks, each
application build (including signature and trust-key verification), payload
comparison, and recovery build. Checks that were not reached say `NOT RUN`;
a target without recovery says `NOT APPLICABLE`. A failure leaves
`artifacts/release.json` with the failed check and error, then exits nonzero.
A failed bundle is diagnostic evidence and must not be used for deployment.
`configuration_sha256` records the app and MCUboot `.config` hashes for both
builds and, when present, the recovery build. `hil` is always `NOT RUN` because
this command does not perform physical acceptance.

`tests/requirements/release/requirements.json` maps release-tooling requirements to test
files and labels each verification as `software` or `hil`. It is an initial
release-tooling inventory, not a complete flight-system requirements baseline.
`tools/requirement_trace.py` checks it against `tests/requirements/release/schema.json`,
rejects duplicate IDs, and requires every test path to name an existing file
inside the repository's `tests` directory. The quality CI stage runs this
check and its regression tests. Run it locally with:

```bash
python tools/requirement_trace.py
```

The release bundle includes hashed copies named `requirements.json` and
`requirements.schema.json`. These references describe planned verification;
they do not assert that the referenced tests ran or passed for the release.
The release command's `results` covers only the checks it actually runs.
Keep separate CI and human-observed HIL evidence for release acceptance.

The image to upload is `artifacts/kfsw-<target>-<version>.signed.bin`, for
example `kfsw-nucleo_l496zg-v1.1.0.signed.bin`, where the version is
`git describe` of the release commit. Images for different targets and versions
can then sit side by side on a node or a ground station. The name is at most 64
characters of letters, digits, `.`, `_` and `-`, so it always fits an FTP path;
a longer or odd name stops the release instead of being cut. The build output
itself stays `zephyr.signed.bin`.

### The recovery image

A release also carries `kfsw-<target>-recovery.signed.bin`, built from the same
tree by `tools/golden.sh` and recorded in `release.json` as `recovery_image`.
It is the composition in `config/profiles/nucleo-golden.conf`: CSP over the
UART and CAN links, remote parameters, the command server, FWU lite,
remote logs, health and the ground watchdog. No console, no filesystem, no
housekeeping. It exists
to be reachable and to take a new image, and `tools/golden.sh` checks that it
fits the 188 KiB golden partition. A target without that partition has no
recovery image and `recovery_image` is null.

Flash it once per board, at `0x080C0000`, with `tools/golden.sh flash`. The
release does not flash it, and it stays the same when the flight image
changes.

#### How recovery works

MCUboot validates and runs Golden directly from its partition after completing
swaps and reverts. Provision the newly linked Golden before the bootloader;
older slot0-linked recovery images fail the reset-vector check.

`golden_enter <pin>` requests recovery by setting the budget to zero and
rebooting. MCUboot also selects Golden at zero budget or with an invalid
primary, including failures before application initialization. Every primary
start spends an attempt, including commanded reboots. A valid trial has
precedence at zero so MCUboot can revert it.

Golden remains latched until ground refills the budget or activates a new
flight image. It runs startup supervision, never confirms slot0 and never
refills itself. The early budget survives confirmation and revert; stable
flight runs can refill it. @ref firmware_update describes the counters,
persistent entry evidence, error paths and the HIL contract.

`tests/boot-budget-smoke.sh` checks decisions and persistent NVS across process
restarts, including interrupted entry writes. It does not execute MCUboot.
`tests/hil/golden-hang-smoke.sh confirmed` covers an early hang and
`tests/hil/golden-slot0-smoke.sh` covers invalid slot0 and both-invalid behaviour.
HIL requires a separate authorized bench session and both CAN and KISS evidence.

## Release evidence

M1's unsigned release manifest uses `tools/release/build.sh`,
`tools/release/manifest.py` and `tools/release/verify.sh`; see @ref testing for
the commands and comparison limits. It compares raw MCU payloads and an
explicitly normalized Linux executable across fresh builds.

B085's `tools/release.py` owns the signed-release evidence bundle and signing
checks. Both paths share source validation, exact Zephyr patch validation,
configuration hashing and the requirement registry under
`tests/requirements/release`. M1 adds no second signing policy or physical
acceptance result.
