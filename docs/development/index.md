# Contributing<!-- {#development} -->

## Start a change

Save existing work and remove the old Zephyr patches first (@ref update_workspace). Then run
from the workspace root.

```bash
git -C k-fsw status -sb
git -C k-fsw switch develop
git -C k-fsw pull --ff-only
. .venv/bin/activate
west manifest --validate
west update
./k-fsw/tools/zephyr-patch.sh
```

Keep one responsibility per branch, with its tests and docs. West leaves dependencies on a
detached `HEAD`, so create a branch before committing in one.

## Branches and commits

- Branch from `develop`. Open a pull request against `develop` and wait for CI.
- Update `main` only by merging reviewed release changes.
- Tag the release merge after its CI/CD checks pass. Fix failed checks through `develop`.
- Do not move published tags.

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

Example commit subjects:

```text
[MODULES] Button debounce fix
[PLATFORM] Reset cause support
[SHELL] Help line width fix
```

- Start with an uppercase subsystem tag such as `[MODULES]`, `[PLATFORM]`, `[SHELL]` or
  `[DOCS]`. A second tag can name the feature.
- Describe the change as a capitalised noun phrase, under about 72 characters, with no
  trailing period.
- Put reasons, evidence and issue references in the body, wrapped at 72 characters.
- Make one commit per coherent change.

## Pull requests

Use the commit title format. List the change, the checks and any issue number in the body.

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

Run the checks in @ref testing that cover the change. For docs, build the HTML and PDF and look
at the result. Record a physical test only when someone observed it on the bench.

## Change a west dependency

Use one PR in the dependency and one in `k-fsw`, which pins the dependency commit.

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

After publishing the dependency commit, update the pin from the workspace root.

```bash
git -C kfsw-services rev-parse HEAD
# Put this SHA in k-fsw/west.yml.
west manifest --validate
west update kfsw-services
git -C kfsw-services rev-parse HEAD
```

The checked-out SHA must match the manifest. Hosted CI must be able to fetch it
from the declared remote.

## Forked dependencies

`libcsp` and `libparam` are pinned to `dgonzalez97/kfsw-libcsp` and
`dgonzalez97/kfsw-libparam`. See `west.yml` for exact revisions and each fork's
`KFSW.md` for changes from upstream.

- Carry a change as one commit with its reason in the message.
- Keep published commits reachable when updating from upstream.
- Move the `west.yml` revision as for any other dependency.
- Before tagging a release, check upstream for new commits or tags since the pin.

Use a merge commit to keep the pinned SHA. After a squash or rebase, update the pin and rerun
CI. Do not rewrite a commit already pinned by another PR.

## Choose the repository

| Change | Repository |
| --- | --- |
| Time, reset, watchdog, storage mechanism | `kfsw-platform` |
| Reusable service behaviour | `kfsw-services` |
| CSP, routing, packet buffers, transports | `kfsw-comms` |
| Device or subsystem client | `kfsw-modules` |
| Startup, targets, shell adapters, tools, integration tests, docs | `k-fsw` |

| Code | Location and rule |
| --- | --- |
| Public API | That repository's `include/kfsw/` headers |
| Private helper | That repository's source tree |
| Module shell handler | Inside the module, behind its own `*_SHELL` Kconfig option |
| Shared shell parent | The app, for all enabled children, including UHF when CSP is off |
| Board or SoC-specific platform code | `kfsw-platform/boards/<board>/`, with board-local Kconfig and source selection and a generic unsupported fallback |
| Zephyr driver adapter that names no board | Generic platform code |

**Sensor modules** use the platform's shared sensor workqueue. Add a private queue option with
default `n` only when measured latency requires it. Keep hardware I/O outside cache locks.

**A new service** needs Kconfig dependencies, a conditional build, a public API, application
startup, and tests with the service enabled and disabled. Use devicetree for devices and
wiring. See @ref architecture.

## VS Code and debugging

Open the workspace.

```bash
code k-fsw/K-FSW.code-workspace
```

Select the compilation database for the target you are editing:

```bash
./k-fsw/tools/build.sh linux
./k-fsw/tools/select-intellisense.sh linux
```

Use `nucleo_l496zg` for MCU code. Rebuild to refresh generated headers and
`compile_commands.json`.

For NUCLEO debugging, run these in separate terminals:

```bash
./k-fsw/tools/debugserver.sh nucleo_l496zg
./k-fsw/tools/debug.sh nucleo_l496zg
```

The ELF is `build/nucleo_l496zg/zephyr/zephyr.elf`. For target-specific problems, check
`.config` and `zephyr.dts` in the same directory.

## Documentation

From the workspace root:

```bash
./k-fsw/tools/docs/build.sh
./k-fsw/tools/docs/pdf.sh
git -C k-fsw diff --check
```

Check navigation, images, tables and links in HTML and PDF. Keep generated output
out of Git.

- Edit guides under `docs/`. Document public C APIs in their headers.
- For a procedure, give the command, the expected result and its limits.
- Link to upstream references for RTOS and protocol background.
- Draw diagrams as fenced code blocks marked `mermaid`.
- Update @ref project_status from source and recorded test results when
  capabilities change.

GitHub and the HTML manual draw the diagrams. The PDF shows their source. For an offline
manual, point `KFSW_MERMAID_JS` at a local `mermaid.min.js` before building.

## Bench gate before a tag

Back up the bench, then run these steps before a tag.

| Step | Command | Needs |
| --- | --- | --- |
| 1 | `tests/hil/preflight.sh` | device inventory; confirm wiring separately |
| 2 | `tools/ci/all.sh --suite board` | software first, then every available automatic board check; reflashes and resets boards |
| 3 | `tests/hil/shell-smoke.sh rpi_pico_w` | a person to copy the UF2 and reconnect the console |
| 4 | `tests/hil/button-test/button-acceptance.sh` | a person to press the button and judge its behaviour |

Step 2 reports steps 3 and 4 as NOT RUN. CAN acceptance and encrypted radio need prepared
baselines and inputs (@ref testing).

Save the exact output of each step. List the skipped steps in the tag notes.

### Before a hardware run

- **Export the devices** when calling a fixture directly. `run.sh <shape>` does it from
  `preflight.sh`. The default `/dev/ttyACM*` can be the wrong board.
- **Flash the image the fixture expects.** `can.robot` tests the image already on the board.
- **Clear the CAN error counters.** Earlier bus errors fail a clean run. Reset them with
  `sudo tests/hil/stm32/nucleo-l496zg/can-up.sh 500000 normal`.
- **Set the SocketCAN transmit queue.** The same command sets `txqueuelen 1000`. Check
  `ip -details link show can0` for `qlen 1000` or higher. The default queue of 10 can drop
  CFP1 FWU frames and stop CAN TX.
- **Load the serial bridge driver.** Load `ftdi_sio` if the kernel builds it as a module. If
  the module's BTF does not validate, strip that section before loading.

### Firmware update over CAN

This procedure installs MCUboot and moves the application into a signed slot. **Back up the
board first.** Keep the backup until the release is tagged.

```bash
OCD=$ZEPHYR_SDK_INSTALL_DIR/hosttools/sysroots/x86_64-pokysdk-linux/usr/bin/openocd
S=$ZEPHYR_SDK_INSTALL_DIR/hosttools/sysroots/x86_64-pokysdk-linux/usr/share/openocd/scripts
$OCD -s $S -f ../zephyr/boards/st/nucleo_l496zg/support/openocd.cfg \
  -c init -c "reset halt" \
  -c "dump_image board-backup.bin 0x08000000 0x100000" \
  -c "reset run" -c shutdown
sha256sum board-backup.bin > board-backup.sha256
```

The 1 MB dump includes the golden region at `0x080c0000` and LittleFS at `0x080f0000`. Restore
it the same way with `flash write_image erase`.

**Do not pass `--erase` to `west flash`.** It runs `stm32l4x mass_erase 0`, which also erases the
golden region and LittleFS. Program only the bootloader and the image slots.

Then follow `tests/hil/fwu/README.md` to build the images, install the baseline and run the
acceptance. Reinstall and confirm the baseline before a second run, because the candidate and
running revisions must differ.

Name both images to run the same acceptance with Robot.

```bash
export KFSW_FWU_CAN_GROUND=$B/ground/zephyr/zephyr.exe
export KFSW_FWU_CAN_IMAGE=$B/after/app/zephyr/zephyr.signed.bin
tests/hil/run.sh board-can
```

Without them the case reports NOT RUN.

## Release builds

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

Install `tools/ci/requirements.txt` in the workspace virtual environment and
activate it. From `k-fsw`:

```bash
python tools/release.py check
python tools/release.py build --output ../build/release-1.0.0
```

The output directory must be new. The command creates no tag and publishes no artifacts.

**Freeze.** `tools/release.py freeze` records the active west checkouts. For projects pinned to
a tag or branch, verify the commit first.

**Build.** `tools/release.py build` builds twice and compares the unsigned payloads. It checks
the compiler, signature, version and bootloader trust key, also for the L496 recovery image.

**Bundle.** Keep `artifacts/release.json` with the images.

| Field | Content |
| --- | --- |
| `schema_version` | `1` |
| `target` | Release target |
| `status` | `PASS` or `FAIL` overall |
| `results` | Requirements check, input checks, each application build (including signature and trust-key verification), payload comparison and recovery build |
| `configuration_sha256` | App and MCUboot `.config` hashes for both builds and, when present, the recovery build |
| `hil` | Always `NOT RUN` because this command performs no physical acceptance |

A failure exits nonzero and leaves the failed check and error in `artifacts/release.json`.
Checks that were not reached say `NOT RUN`. A target without recovery says `NOT APPLICABLE`.
**Do not deploy a failed bundle.**

**Requirements.** `tests/requirements/release/requirements.json` maps release-tooling
requirements to test files. It does not cover the complete flight system. Check it locally.

```bash
python tools/requirement_trace.py
```

The bundled `requirements.json` and `requirements.schema.json` do not show that the listed tests
ran or passed. Keep separate CI and human-observed HIL evidence for release acceptance.

**Upload image.** Use `artifacts/kfsw-<target>-<version>.signed.bin`, for example
`kfsw-nucleo_l496zg-v1.1.0.signed.bin`. The version is `git describe` of the release commit. A
name over 64 characters, or with characters other than letters, digits, `.`, `_` and `-`, stops
the release.

### The recovery image

A release also carries `kfsw-<target>-recovery.signed.bin`, built by `tools/golden.sh`.

| Item | Value |
| --- | --- |
| Composition | `config/profiles/nucleo-golden.conf` |
| Includes | CSP over the UART and CAN links, remote parameters, the command server, FWU lite, remote logs, health and the ground watchdog |
| Excludes | Console, filesystem and housekeeping |
| Size limit | 188 KiB golden partition, checked by `tools/golden.sh` |
| Target without that partition | No recovery image, `recovery_image` is null |

Flash it once per board, at `0x080C0000`, with `tools/golden.sh flash`. It stays the same when
the flight image changes.

#### How recovery works

**Provision Golden before the bootloader.** Older slot0-linked recovery images fail the
reset-vector check.

| Event | Result |
| --- | --- |
| `golden_enter <pin>` | Sets the budget to zero and reboots to request recovery |
| Zero budget or invalid primary | MCUboot selects Golden, including after failures before application initialization |
| Any primary start, including a commanded reboot | Spends an attempt |
| Valid trial at zero budget | Takes precedence so MCUboot can revert it |
| Ground refill or new flight image activation | Ends the Golden latch |

Golden never confirms slot0 and never refills the budget. Stable flight runs can refill it. See
@ref firmware_update for the counters and bench tests.

| Test | Covers |
| --- | --- |
| `tests/boot-budget-smoke.sh` | Software decisions and persistent NVS across process restarts, including interrupted entry writes. Does not execute MCUboot. |
| `tests/hil/golden-hang-smoke.sh confirmed` | Early hang |
| `tests/hil/golden-slot0-smoke.sh` | Invalid slot0 and both-invalid behaviour |

The HIL scripts need a dedicated bench session and evidence from both CAN and KISS.

## Release evidence

| Path | Output |
| --- | --- |
| `tools/release/build.sh`, `tools/release/manifest.py`, `tools/release/verify.sh` | Unsigned release manifest. Compares raw MCU payloads and an explicitly normalized Linux executable across fresh builds. |
| `tools/release.py` | Signature checks and the signed release bundle |

See @ref testing for the manifest commands and limits. Record bench results separately.
