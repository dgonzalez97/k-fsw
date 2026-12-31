# Firmware update over CAN

NUCLEO-L496ZG node 2, ground node 17, 500 kbit/s. Connect and terminate the
bench before starting. Keep the ST-LINK console available throughout the test.

`can-update.py` uses prebuilt images. It uploads a candidate through FTP,
reads both slots back, checks trial rollback, then repeats through FWU lite
and confirms the candidate. It refuses to start unless the initial image is
confirmed. Slot readbacks are compared byte for byte on the ground node.

The script does not build or install a bootloader. Running it changes the
firmware slots and reboots the board several times. The confirmed candidate
remains running at the end. Logs and the ground flash file are kept on failure.

## Build

From the workspace root, with the virtual environment active:

```bash
P="$PWD/k-fsw/config/profiles"
H="$PWD/k-fsw/tests/hil/fwu"
B="$PWD/build/fwu-can"

KFSW_BUILD_DIR="$B/ground" \
KFSW_EXTRA_CONF_FILE="$H/ground-can.conf" \
KFSW_EXTRA_DTC_OVERLAY_FILE="$H/ground-can.overlay" \
  k-fsw/tools/build.sh linux

KFSW_IMAGE_VERSION=fwu-can-after \
KFSW_SYSBUILD=1 \
KFSW_MCUBOOT_KEY="$HOME/.config/kfsw/mcuboot-signing-key.pem" \
KFSW_BUILD_DIR="$B/after" \
KFSW_EXTRA_CONF_FILE="$P/nucleo-mcuboot.conf;$P/nucleo-mcuboot-fwu.conf;$P/nucleo-mcuboot-fwu-lite.conf;$P/nucleo-can.conf" \
KFSW_EXTRA_DTC_OVERLAY_FILE="$P/nucleo-mcuboot-flash.overlay;$P/nucleo-mcuboot.overlay;$P/nucleo-mcuboot-fwu.overlay;$P/nucleo-can.overlay" \
KFSW_MCUBOOT_DTC_OVERLAY_FILE="$P/nucleo-mcuboot-flash.overlay" \
  k-fsw/tools/build.sh nucleo_l496zg
```

Build the baseline with `KFSW_IMAGE_VERSION=fwu-can-before` in `$B/before`.
Both images must include the slot-file support and use the same signing key.
`can-images.sh` builds all three images this way. The ground node is 17, and any
node may upload and activate with the board's PIN.
These labels identify bench images; release images use their release version.

Install and confirm the baseline before running the test. Back up the board
first. Program only the bootloader and image slots; preserve the golden region
at `0x080c0000` and LittleFS at `0x080f0000`. Do not use a whole-chip erase.

## Run

```bash
sudo bash k-fsw/tests/hil/stm32/nucleo-l496zg/can-up.sh 500000 normal

python k-fsw/tests/hil/fwu/can-update.py \
  --ground "$B/ground/zephyr/zephyr.exe" \
  --image "$B/after/app/zephyr/zephyr.signed.bin" \
  --revision fwu-can-after \
  --serial "$KFSW_DEBUG_SERIAL" \
  --interface can0 \
  --output "$B/run-1"
```

`KFSW_DEBUG_SERIAL` must be the ST-LINK `/dev/serial/by-id/...` path. The output
directory must be new. This fixture's ground overlay provides 2 MiB of LittleFS
space for the candidate and readbacks; the board's storage geometry is unchanged.
Use `--reboot-pin` if the board's PIN differs from `1234`; the FTP upload and
the activation use it too. The ground profile
uses 1,000 clock ticks per second for SocketCAN's transmit-completion polling.

`can-up.sh` sets `can0`'s `txqueuelen` to 1000 and checks the value before
bringing the interface up. Both `can-update.py` and `can-acceptance.py` require
`ERROR-ACTIVE` at 500000 bit/s and a queue of at least 1000. A short or missing
queue length fails before opening the serial port or starting an upload. For
another adapter name, set `sudo ip link set dev <interface> txqueuelen 1000`
after configuring its bitrate, then check `ip -details link show <interface>`
for `qlen 1000` or higher.

The default SocketCAN queue of 10 is too short for CFP1 FWU bursts. A larger
queue reduces queue exhaustion; it does not fix the native driver's failure
to report a refused write. If CAN TX stops, restore an acknowledged bus and
restart the ground process. Driver error handling and retry remain required.

## Campaign with restoration

`can-campaign.py` wraps `can-update.py` for a board whose starting flash must be
put back. Install and confirm the baseline first, then run:

```bash
python k-fsw/tests/hil/fwu/can-campaign.py \
  --baseline "$B/before/app/zephyr/zephyr.signed.bin" \
  --image "$B/after/app/zephyr/zephyr.signed.bin" \
  --stlink "$KFSW_STLINK_SERIAL" \
  --output "$B/campaign-1" \
  --ground "$B/ground/zephyr/zephyr.exe" \
  --revision fwu-can-after \
  --serial "$KFSW_DEBUG_SERIAL" \
  --interface can0
```

It reads the whole 1 MiB over SWD and refuses to start the update unless the
primary slot holds `--baseline`. After a passing update it reads the flash again
and checks that the primary slot holds `--image`. Once the update has started,
the backup is written back and compared byte for byte whether the update passed,
failed or was interrupted. `campaign.json` records the baseline, candidate,
backup and restored hashes. Its phase entries resolve the observed slot file to
those captured image hashes, including completed phases before a failure.
`update/phases.json` records the revision, observed confirm state and matching
slot file for the baseline, FTP trial, revert, FWU lite trial and confirmation
phases. If restoration fails, keep `backup.bin`. RTC backup
registers, retained RAM, option bytes and external state are not part of the
restored state. The byte comparison uses a readback captured while halted;
booting afterwards may legitimately change persistent flash.

Inputs must be distinct, nonempty signed images no larger than the 352 KiB
primary slot. The wrapper captures private read-only copies before accessing
hardware and passes the candidate copy to the updater. It rejects duplicate or
conflicting image/output arguments and OpenOCD paths containing braces,
backslashes or newlines. The Linux runner stops the updater process group and reaps the updater and
any orphaned ground children before SWD restoration. SIGTERM and Ctrl+C produce failed records and
restoration; further interrupts are ignored during cleanup and restoration.
SIGKILL, host power loss and a disconnected probe cannot guarantee restoration.
Keep the backup until a human has checked the bench state. This wrapper has
software regression coverage; physical backup, update and restoration remain
**HIL: NOT RUN**.

Activation acceptance is followed by a bounded wait for target `state: ready`
and `swap_scheduled: yes` before reboot. An unknown activation outcome fails the
campaign and requires reconciliation rather than an activation retry.

## Reference-image load

`can-acceptance.py` uses the existing CAN ground node and an explicitly selected
minimal or OBC baseline. It does not build or flash the baseline. Verify its
installation independently before running. Use the reference-image recipes in
[the requirements guide](../../requirements/README.md) and retain each image's
resolved configuration and independently recorded build context.

The ground executable needs its adjacent `.config`, address 17, CSP2, CAN at
500,000 bit/s and `0/0 CAN`. The fixture verifies those inputs before opening a
serial device or launching the executable. It copies the executable and ground
filesystem snapshot into a new output directory and launches that copy. The
original ground filesystem remains unchanged. The target is flight node 2;
its route to 17 must use CAN. Native `--device_id=17` does not change the
compiled CSP address, which is also checked through runtime interface output.

For a short minimal smoke run, set the paths to the actual controlled build:

```bash
python k-fsw/tests/hil/fwu/can-acceptance.py \
  --ground "$B/ground/zephyr/zephyr.exe" \
  --flash "$KFSW_FWU_CAN_FLASH" \
  --flight-image "$KFSW_REFERENCE_IMAGE" \
  --flight-config "$KFSW_REFERENCE_CONFIG" \
  --context "$KFSW_REFERENCE_CONTEXT" \
  --profile minimal --seconds 60 \
  --serial "$KFSW_DEBUG_SERIAL" \
  --output "$B/minimal-load-1"
```

`KFSW_FWU_CAN_FLASH` names an existing ground flash file with the CAN fixture's
2 MiB filesystem. Preparing this ground file does not require running the
firmware-update campaign. `KFSW_REFERENCE_IMAGE` is the selected baseline BIN,
`KFSW_REFERENCE_CONFIG` its resolved `.config`, and `KFSW_REFERENCE_CONTEXT` the
version 1 context described in [image binding](../../requirements/image-binding.md).
The context must name `minimal-l496`, physical evidence and the actual config
SHA-256. The fixture checks the resolved reference requirements and records
input hashes, the supplied context, fixture-source hashes and pre/post target
revision strings. These consistency checks do not attest installed bytes or
prove the named sources produced the binary. Controlled build, installation and
readback records establish that connection separately.

The minimal load uses built-in `board_node_id`, read-only `status 2`, verified 4,096-byte
FTP file round trips and primary-slot downloads. It issues no HK, temperature,
UTC-setting or timing-probe commands. It changes the target test file
`/soak.bin`; preserve and restore filesystem state through the bench campaign.

For the OBC image, use `--profile obc` and the matching `obc-l496` build/context.
This adds local and remote HK at 1 Hz using board/storage parameters and node
17, plus a beacon every 5 seconds. It verifies advancing collection counters and
rejects new collection failures or absent values. When measured active time reaches
the 5-second beacon interval, the beacon count must also advance. This includes
a short requested run extended by an in-flight transfer. There is no dependency
on the temperature example. The fixture records HK settings before and after, then
stops the periods and beacon. It does not restore overwritten report definitions
or their persisted state; back up and restore the bench state separately.

Before the load and the OBC housekeeping setup, the fixture times 20 PARAM and
status reads with no file transfer of its own. `soak.json` records the conditions
under `idle` and the maxima under `idle_param` and `idle_control` in
`operations`. Target services run as found, including persisted housekeeping
periods.

A ground console serialises commands. PARAM and status latency is therefore
measured between completed transfers, not during concurrent FTP. Measurements
use host monotonic time around each command and include ground console,
scheduling, link and target work. Full OBC HK runs concurrently on the target.
A concurrent minimal PARAM/FTP test needs a separately declared client/link and
remains outside this fixture's current claim.

`soak.json` records requested and active duration, overshoot, attempts, successes,
failures, verified cycles, PARAM/control counts and observed maxima.
`verified_roundtrip_bytes` counts verified file contents, 4,096 bytes per successful
comparison; it does not count both directions or protocol overhead. Per-operation
durations and commands are in `operations.jsonl`. `run.json` records artifact
inputs, target revisions and overall status. Console logs and CAN state preserve
raw observations. A first failure remains recorded if cleanup also fails.

After the 60-second smoke succeeds, use `--seconds 3600` and a fresh output
directory for the sustained run. A started transfer can finish after the requested
duration; the result records the actual duration. Zero seconds without an
interruption campaign, or a run with no completed transfer/PARAM/control work,
fails. Maxima are observed samples, not a WCET proof or a mission deadline bound.
No physical load result is implied by these commands or the offline runner tests.

## Optional timing probes

For an explicitly instrumented OBC bench image, put `probes.conf` after the
reference fragment and pass `--probes`. Its context profile is
`obc-l496-probes`. The runner derives that selection from OBC requirements with
only the probe expectation changed; this is a distinct instrumented selection,
not a pass of the unmodified reference-profile checker or evidence for an
uninstrumented binary. The fixture never enables a firmware option itself.
Minimal load rejects probes.

The probes measure wake-to-run latency, HK collection time, local PARAM reads
and PARAM sampling. `timing.txt` records observed maxima; no measured HK
collections or nonzero untracked threads fail the probe check. Stack observations
are saved separately. Both the actual image and configuration must identify the
instrumented build. Host probe tests do not establish Cortex-M timing.

## Interrupted uploads

Interruption testing remains a separate operation on a confirmed, probes-enabled
baseline. The existing zero-duration invocation is valid for this operation:

```bash
python k-fsw/tests/hil/fwu/can-acceptance.py \
  --ground "$B/ground/zephyr/zephyr.exe" \
  --image "$B/after/app/zephyr/zephyr.signed.bin" \
  --flash "$B/run-1/ground-flash.bin" \
  --serial "$KFSW_DEBUG_SERIAL" \
  --seconds 0 --interruptions --output "$B/interruptions-1"
```

Here `--image` is the candidate for the update operation. It is not the running
baseline artifact. The legacy interruption-only invocation does not bind a
baseline build context and cannot satisfy reference-load evidence. Combining
positive-duration load and interruptions requires an explicit OBC probe selection.
Keep baseline, candidate, trial/revert/confirmed and restored identities in the
enclosing campaign rather than bind all phases to one image hash.

The reset cases interrupt FTP and FWU lite after 1 or 80 erased pages, then
after 512 or 65,536 written bytes. Each case checks that the confirmed image
still boots and reads back unchanged. Resets happen between flash operations;
this does not test loss of power during an individual erase/program pulse.
Golden storage and the primary slot are never selected by the probes.

The update script leaves its confirmed candidate running; use `can-campaign.py`
to restore the starting flash after an update. The load and interruption runner
does not restore it. Preserve and verify that flash separately.

Add `flight-diagnostics.conf` to the flight configuration and pass `--stack-check`
to `can-update.py` to record stack high-water marks after candidate PARAM requests.

The Robot case `fwu.can-both-images` builds the images, installs the baseline
and uses the selected L496 console and CAN interface. It checks that the
readback directory is new before clearing saved parameters or installing
firmware. The default is `fwu-can` inside the Robot output directory. Set
`KFSW_FWU_CAN_OUTPUT` to a new path for another run.

## Adapter recovery

If bringing up a PCAN-USB fails with `Broken pipe` and the kernel reports a USB
command error `-32`, reset that adapter, then repeat the setup command:

```bash
sudo usbreset "PCAN-USB"
sudo bash k-fsw/tests/hil/stm32/nucleo-l496zg/can-up.sh 500000 normal
```

Check `ip -details -statistics link show can0` before transmitting.
Require `ERROR-ACTIVE`, bitrate 500000 and `qlen 1000` or higher; record the
error counters too. Repeat `can-up.sh` after an adapter reset to restore the
queue length.

## Hosted staging recovery (H2)

All eight between-operation checkpoints have native_sim analogues. Each Robot
case runs `tests/fwu-smoke.py` through the production FTP or FWU-lite path over
PTY KISS, using the existing `probes.conf` on the receiver only. No physical
hardware is needed. The receiver has MCUboot disabled and a 512-byte stream
buffer; the deterministic candidate contains 131,089 bytes.

| Checkpoint | FTP Robot case | Lite Robot case |
| --- | --- | --- |
| First erased page | Hosted FTP Update Recovers After Erased Page 1 | Hosted Lite Update Recovers After Erased Page 1 |
| Eightieth erased page | Hosted FTP Update Recovers After Erased Page 80 | Hosted Lite Update Recovers After Erased Page 80 |
| 512 committed bytes | Hosted FTP Update Recovers After Written Byte 512 | Hosted Lite Update Recovers After Written Byte 512 |
| 65,536 committed bytes | Hosted FTP Update Recovers After Written Byte 65536 | Hosted Lite Update Recovers After Written Byte 65536 |

From the workspace root, build the exact images without starting either node:

```bash
./.venv/bin/python k-fsw/tests/fwu-smoke.py --protocol ftp --interrupt erase-1 --build-only
./.venv/bin/python k-fsw/tests/fwu-smoke.py --protocol lite --interrupt write-65536 --build-only
./k-fsw/tests/hil/run.sh --dryrun --include interrupted
```

The four checkpoints share an image per protocol; the cut is armed at runtime.
For runtime execution in the parent environment:

```bash
./k-fsw/tests/hil/run.sh --include softwareANDfwuANDinterrupted
./.venv/bin/python k-fsw/tools/ci/robot-counts.py build/robot/software/output.xml \
  --required k-fsw/tests/requirements/software.json
```

The second command applies to the complete `tools/ci/robot.sh` software output,
which also contains the existing required startup and persistence cases. CI's
ROBOT job requires all eight interrupted cases to PASS; absent cases and SKIPs
fail the required-selection check. Do not set `KFSW_FWU_TEST_IMAGE` for these
cases. `--lossy` and `--contacts` remain separate link-loss regressions and
cannot be combined with a flash checkpoint.

Each cut requires its exact marker and offset, followed by new native restart,
ready and successful-service markers. The bridge is stopped at the cut. Only
after the interrupted sender terminates within its deadline and the new PTY is
found may the bridge reconnect. While still isolated, local status must be
idle with zero received bytes and no scheduled swap; lite must also report
zero identity, generation and committed session bytes. The entire persisted
secondary slot must match the exact erased extent or committed candidate
prefix. FTP may report an unknown interrupted PUT outcome; the local restart
and flash checks establish the stored state before recovery.

After reconnecting a lite erase case, queued BEGIN retries may create a new
empty receiving session. It must have the interrupted BEGIN's transfer ID,
the first post-restart generation, and the candidate's exact size, CRC32 and
SHA-256, with zero received and committed bytes, zero actual CRC and no swap.
Only erase cases accept this replay; write cases still require idle. The
missing-file probe must leave the entire observed session unchanged. The next
upload completes that candidate from the start. Lite must reject activation
before verification, verify explicitly, then activate once; an unknown outcome
is reconciled through local ready status without retrying activation.

Final status must report no scheduled swap. Byte-for-byte slot readback, CRC32,
SHA-256 and remote byte-count/CRC parameters must match. Seeded primary and
adjacent guards are compared after the cut and recovery. Boot-budget and
filesystem regions are excluded because startup and uploads legitimately write
them. These guards establish containment, not bootability.

Robot retains evidence beneath `${OUTPUT DIR}/fwu-interrupted`, including node,
bridge and build logs, resolved configs, executable/DTS/candidate hashes,
`interruption.json`, `result.json` with elapsed time, and baseline/interrupted/
recovered flash snapshots. The interruption bridge statistics and recovery
statistics are separate. Lite records block offsets and lengths by transfer ID
and generation. FTP captures the successful PUT's nonzero request ID from
`ftp status client` immediately after completion, with idle state, exact byte
counts and zero last error. The bridge records FTP offsets and lengths per
request, bound to node 19, destination 16, port 9, `firmware.bin`, image size and
CRC32. The completed request or target session must contain exactly the expected
block set, including the final short block; queued stale blocks and retries
remain visible in aggregate statistics. For the deterministic candidate this
requires 820 lite blocks, while FTP still requires exactly 683. A failed
assertion keeps the evidence and fails the case; no missing checkpoint is
accepted as a skip. Measured case durations must come from runtime evidence;
build-only and dry-run checks provide no such result.

On an FTP reconnect the bridge forwards the pending PTY traffic through
the same KISS readers and block accounting. It signals readiness on the
first empty poll, within the ten-second startup limit. Check
`recovery-bridge.log` for frame counts in both directions, bytes forwarded,
bytes dropped and elapsed time. The bridge preserves any partial frame.

At most three ping transactions must establish reachability after the
bridge signals readiness. The recorded attempt count distinguishes a
lost probe from a successful first response. Three unanswered probes
still fail the case. No queue flush or fixed sleep is used.

The requirement links are partial: KFSW-BOOT-003 and KFSW-FWU-001 cover offset
placement and containment, KFSW-FWU-002 stored integrity, KFSW-FWU-009 discarded
RAM session state with partial flash retained, and KFSW-FWU-015 flight-status
readback. FTP additionally links KFSW-FWU-006 reserved-name routing. Existing
flash-error, ownership, digest-failure and Golden-update gaps remain unchanged.

All eight complete physical outcomes remain bench-only: actual boot selection,
trial, unconfirmed revert, confirmed persistence, boot-attempt consumption and
electrical cuts during erase/program pulses. Hosted staging does not close
KFSW-BOOT-004, KFSW-BOOT-006 or KFSW-BOOT-012. The native 4 KiB erase geometry
does not model STM32 flash timing. Physical CAN and required UART/KISS
acceptance, Golden preservation and the human-operated power-cut campaign
remain separate. **HIL: NOT RUN** for this hosted suite.
