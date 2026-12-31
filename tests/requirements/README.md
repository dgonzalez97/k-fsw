# Required evidence

These selections map a small set of requirements to existing tests. A test name
is its exact suite path plus its case name; a bare case name is insufficient.
The manifest's `id` names the requirement and `source` points to its Robot file.
Both requirement IDs and selected test identities must be unique.
Selections may also declare `evidence_kind` as `hosted` or `physical`.

Without arguments, `tests/hil/run.sh` only reports bench availability.
Robot can mark a valid dry run as PASS. The root suite starts with
`KFSW execution` set to `preview`. The counter requires both `executed` and a passing
`BuiltIn.Set Suite Metadata` setup on the root suite. A command-line metadata
override cannot turn a dry run into a passing result. Keep historical XML
and collect a fresh report for the current check.

The optional [image binding check](image-binding.md) compares actual report,
image and resolved configuration hashes with an independently recorded expected
source/profile context. It checks consistency; the controlled runner must retain
the build and execution record that establishes the pair.

From the workspace root, run the hosted Robot stage and check its report
only if the stage succeeds. Save any prior reports first. The stage
replaces `robot/dry-run` and `robot/software` under the output root.

```bash
./k-fsw/tools/ci/all.sh --stage robot &&
  python3 k-fsw/tools/ci/robot-counts.py "${KFSW_OUTPUT_ROOT:-build}/robot/software/output.xml" \
    --required k-fsw/tests/requirements/software.json
```

For the board stage's L496 Robot report:

```bash
python3 k-fsw/tools/ci/robot-counts.py "${KFSW_OUTPUT_ROOT:-build}/robot/board/board/output.xml" \
  --board --required k-fsw/tests/requirements/l496.json
```

An explicit `tests/hil/run.sh board` invocation defaults to `build/robot/output.xml`;
use its actual output path instead. The counter does not execute tests or flash.
Each selected test must appear exactly once with PASS. Missing, skipped, failed,
duplicate or malformed evidence fails. Unselected skips retain the normal
developer behavior; `KFSW_ROBOT_ACCEPTANCE=1` still requires zero software skips.
The Robot CI job checks the software selection after running its scenarios.
The fixtures run through `tests/ci-suite-test.py`, already part of quality checks.

| Requirement | Code or check | Software evidence | Physical evidence |
| --- | --- | --- | --- |
| Startup readiness | [Application startup](../../app/src/main.c) | `startup.hosted`: `Hil / Boot / Hosted Image Reports Boot And Ready` | `startup.l496`: `Hil / Boot / NUCLEO Reports Boot And Ready` |
| Saved parameters survive restart | [PARAM shell](../../app/src/shell/shell_param.c) | `parameters.persistence.hosted`: `Hil / Terminal / KFSW Linux Persists Parameters Across Restart` | Silicon reset and flash endurance are outside this selection. |
| `health.supervision`: an overdue component stops watchdog feeds | [Health registration](../../app/src/startup_monitors.c), [unit cases](../unit/services_health/src/main.c) | `kfsw.services.health`: `services_health.test_a_component_is_late_before_it_is_overdue` checks deadlines and overdue reporting only. This unit suite has no watchdog and does not verify feed withdrawal. | [health-reset.sh](../hil/health/health-reset.sh) checks the watchdog reset and table 31 slots; standalone, outside the Robot gate. |
| Reset reason and log numbering survive reset | [Reset case](../hil/diagnostics-reset.robot) | native_sim re-executes; it cannot prove retained RAM. | `reset.retention.l496`: `Hil / Diagnostics-Reset / A Reset Leaves Its Reason And The Log Behind` |

The map records obligations, not current PASS claims. Physical evidence remains
NOT RUN until an observed bench run records its image, device identities and raw
results. A passing software selection does not cover health HIL or reset retention.
The L496 selection covers only its two named Robot cases; health's standalone
report must be checked separately. Do not use a dry-run report as execution
evidence. This counter checks report structure and identities; it does not attest
to report provenance, hardware identity, freshness or source revision.

## Reference image configurations

`reference-minimal.conf` selects PARAM with persistence, LittleFS, FTP, both
update entry points, CSP, command/status control and bounded diagnostic logs.
`reference-obc.conf` adds tables, events and the persistent journal, HK with
beacons and storage, FBO schedules, limits, ground watchdog, resource monitoring
and the existing remote-command allowlist. Both keep the bench debug shell,
use CSP v2 and exclude device demos, test parameters and semihosting.

The fragments apply after the target's transport and boot fragments. On L496,
retain the existing MCUboot, Golden and boot-budget arrangement. The OBC image
also retains its scrub selection; the minimal image disables scrub. Hosted
companions have emulated flash and no MCUboot activation, hardware watchdog or
retained reset note. The declared differences are checked in
[profiles/reference.json](profiles/reference.json).

From the workspace root, build the hosted companions in separate directories:

```bash
set -e
P="$PWD/k-fsw/config/profiles"
B="$PWD/build/reference-images"
for profile in minimal obc; do
  KFSW_OUTPUT_ROOT="$B/$profile-hosted" \
  KFSW_BUILD_DIR="$B/$profile-hosted/linux" \
  KFSW_EXTRA_CONF_FILE="$P/reference-$profile.conf" \
    k-fsw/tools/build.sh linux
  python3 k-fsw/tools/ci/profile-config.py \
    "$B/$profile-hosted/linux/zephyr/.config" --profile "$profile-hosted"
done
```

For signed L496 images, use the existing partition overlays and signing key:

```bash
set -e
for profile in minimal obc; do
  KFSW_OUTPUT_ROOT="$B/$profile-l496" \
  KFSW_BUILD_DIR="$B/$profile-l496/image" \
  KFSW_SYSBUILD=1 \
  KFSW_MCUBOOT_KEY="$HOME/.config/kfsw/mcuboot-signing-key.pem" \
  KFSW_EXTRA_CONF_FILE="$P/nucleo-mcuboot.conf;$P/nucleo-mcuboot-fwu.conf;$P/nucleo-mcuboot-fwu-lite.conf;$P/nucleo-can.conf;$P/reference-$profile.conf" \
  KFSW_EXTRA_DTC_OVERLAY_FILE="$P/nucleo-mcuboot-flash.overlay;$P/nucleo-mcuboot.overlay;$P/nucleo-mcuboot-fwu.overlay;$P/nucleo-can.overlay" \
  KFSW_MCUBOOT_DTC_OVERLAY_FILE="$P/nucleo-mcuboot-flash.overlay" \
    k-fsw/tools/build.sh nucleo_l496zg
  python3 k-fsw/tools/ci/profile-config.py \
    "$B/$profile-l496/image/app/zephyr/.config" --profile "$profile-l496"
done
```

These commands build only. They do not flash. Set a numeric
`CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION`, such as `"0.1.0+1"`, in a final extra
configuration fragment when a campaign needs a particular MCUboot image
version. `KFSW_IMAGE_VERSION` sets that signing version only in a release build.
Preserve the actual `.config`, ELF, signed image and bootloader hashes with the
build logs. Keep private signing keys out of evidence bundles.

Run the hosted behavior check on each hosted companion. It refuses an image
whose configuration differs from the profile, and records the image,
configuration and source identities with `evidence_kind` `hosted`:

```bash
for profile in minimal obc; do
  python3 k-fsw/tests/reference-smoke.py \
    --executable "$B/$profile-hosted/linux/zephyr/zephyr.exe" \
    --profile "$profile" --output "$B/$profile-hosted/smoke"
done
```

It covers status, storage, both updater status commands, PARAM refusal and
restart persistence, and the mission commands (absent in minimal, present in
OBC). Each output contains a private executable/configuration/DTS copy, raw logs,
a private emulated flash shared across two process starts, and `record.json`.
The record includes failed command attempts and launch/interruption failures.
It rechecks captured and original inputs before PASS. Use a new output directory
for every attempt. It does not transfer files or updates. Source identities are
observed at execution; retain build commands, logs, tool versions and source
snapshots separately to establish which inputs produced those artifacts.

The checker requires every declared setting, including `CONFIG_BOARD_TARGET`,
to match the resolved `.config`.
It rejects duplicate or malformed input and reports all value mismatches.
Disabled or absent symbols match `n`; `y` requirements must be present. Strings
and numbers match their exact Kconfig serialization. This proves the declared
selection, not that disabled symbols still exist in Kconfig, image provenance,
startup readiness or service behavior. The `minimal-hosted`, `obc-hosted`,
`minimal-l496` and `obc-l496` names identify distinct compositions.

Keep runtime results bound to the executable actually run. The existing PARAM
fixture fragment adds `test_u32` and therefore creates a separate bench image.
The updater composition tests also build their own images. Their results do
not prove that a reference image passed those cases. A complete acceptance run
still needs PARAM validation and restart persistence, filesystem and FTP error
paths, both update paths, trial/confirm/revert where applicable, and separate
idle/loaded results. Updates need baseline, candidate and post-boot identities.
Board tests also require observed CAN and UART/KISS results and restoration of
the saved initial state. Hosted results cannot supply that physical evidence.

## Reference campaign required cases

Each row needs its own actual execution record for the selected image. Unit and
composition fixtures exercise separate images and cannot fill a reference-image
row. The inventory records coverage and outstanding obligations, not a PASS
claim; check the retained record's result, artifact hashes and raw logs.

| Required case | Runner | Evidence kind | Coverage or pending work |
| --- | --- | --- | --- |
| Required/forbidden resolved settings | `tools/ci/profile-config.py`, four profile names | Build | All four selections require fresh build records. |
| Startup, storage self-test, updater status | `tests/reference-smoke.py` | Hosted | Both selected hosted executables; recorded per run. |
| PARAM range refusal and persistence over restart | `tests/reference-smoke.py` | Hosted | Invalid write leaves value unchanged; second process loads the saved value. |
| Mission command selection | `tests/reference-smoke.py` | Hosted | Minimal absence and OBC availability only. |
| Filesystem retention, path/capacity errors; FTP missing/invalid/oversized/read-only paths, retry and interruption | Existing storage/FTP fixtures, selected-image campaign still needed | Hosted and physical separately | OPEN for the selected reference binaries. |
| Invalid/incomplete/wrong update images, ownership/BUSY, conflicting requests, retry and cleanup | Existing FWU unit/composition fixtures; selected-image cases still needed | Hosted and physical separately | OPEN for selected reference images; status commands do not cover these. |
| FTP and lite trial, revert and confirm, signed phase identities | `tests/hil/fwu/can-update.py` within `can-campaign.py` | Physical | HIL: NOT RUN. Hosted images have no MCUboot swap. |
| Complete flash backup, installed-image checks and verified restoration | `tests/hil/fwu/can-campaign.py` | Physical | HIL: NOT RUN; offline tests do not establish physical restoration. |
| Idle/load timing, transfer verification and OBC HK progress | `tests/hil/fwu/can-acceptance.py` | Physical | HIL: NOT RUN. Twenty idle pairs precede target transfers and fixture HK setup. |
| Firmware transfer under load, with validation/activation/reboot in controlled phases | Update/load fixtures need selected-image orchestration | Hosted and physical separately | OPEN; the existing runners do not combine this workload. |
| Interrupted secondary-slot uploads | Instrumented OBC interruption fixture | Physical | HIL: NOT RUN; requires separate enclosing backup/restoration. |
| OBC HK, events/journal, procedures/schedules, limits, resource monitor, supervision and allowlist functional/negative cases | Existing service fixtures; selected-image campaign still needed | Hosted and physical separately | OPEN; command availability is not functional acceptance. |
| CAN and UART/KISS effective routes, counters, bidirectional ping and functional negatives | Board acceptance, normal and Golden where present | Physical | HIL: NOT RUN, both links required. |

Load conditions include persisted target activity found at entry. Interleaved
command maxima are observations, not mission deadline guarantees; latency limits
remain unspecified. Load and interruption campaigns need their own complete
starting-state backup and verified restoration. Memory comparison and RTC/PPS
hardware evidence remain deferred. Robot and integration run in the parent
validation stage; they must use the final source state and retain their results.

## Release tooling requirements

[release/requirements.json](release/requirements.json) records release-tooling
requirements and test-file references. Its
[JSON Schema](release/schema.json) is checked by `tools/requirement_trace.py`
in the quality stage. These records describe verification obligations, while
the Robot selections above require actual report results. Neither file references
nor schema validation establish a passing execution result.

## Public requirements and source links

`bootloader/requirements.json`, `watchdog/requirements.json` and
`filesystem/requirements.json` extend the same schema with the R1 records.
Their IDs and `status: derived` remain explicit; `FILE-040` is reserved and
absent. Optional component metadata describes behaviour, failure modes and
acceptance obligations. Existing boot/update parent mappings, deviations and
missing verification remain in `boot-update/requirements.json`.

Each requirement uses `description` and a nonempty `verification` list.
A missing obligation uses `test: none`, its verification `kind`, and a specific
`reason`, including any planned campaign. Partial links do not replace gaps.
A physical bench script uses its registered repository path and describes the
supported invocation or mode in `configuration`. Robot references name the
source file, leaf suite and exact case; effective `software` and `physical`
tags must match the declared kind. Robot's parser resolves inherited tags.

R1 C references require `scenario`, naming a key in the nearest `testcase.yaml`,
and the exact C `suite` and `case`. `configuration` is descriptive text and
cannot substitute for a scenario. Scenario validation checks the declared key
and C case; actual compilation and execution must still prove that the case
runs in that configuration. Python references name one unittest class/method.
Robot and bench-script backlinks use the existing `tests/hil/catalog.yaml`;
no extra requirement tags or script headers are needed.

From the repository, using the workspace Python environment:

```bash
python3 tools/requirement_trace.py --write
python3 tools/requirement_trace.py --check
python3 tools/requirement_trace.py tests/requirements/bootloader/requirements.json
```

`--write` validates all `tests/requirements/*/requirements.json` manifests and
generates `docs/requirements/index.md`. `--check` validates that complete set,
rejects duplicate IDs across manifests and checks the page without writing it.
The positional form still checks one manifest for release-tooling callers.
`quality.sh` runs the complete check, its regression fixtures and the HIL
catalog backlink checks. A broken selector or stale generated page fails it.

The page describes available verification and unresolved obligations. A valid
source link proves neither a passing software run nor physical acceptance.
`software.json` and `l496.json` remain Robot execution selections consumed by
`robot-counts.py`; their exact-report result gates are unchanged.
