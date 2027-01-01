# Firmware update {#firmware_update}

[TOC]

Upload a signed image, reboot into it, then confirm it after checking the node.
The L4 swap profile restores the previous image if the trial is unconfirmed at
the next reset. F7 uses the A + Golden recovery arrangement described below.
The watchdog causes that reset only when it is configured and health
monitoring stops feeding it.

## Slots and image states

On the NUCLEO swap profile the flash holds three images. Slot 0 is the one
that runs. Slot 1 receives an upload and, after a swap, keeps the image that
ran before it. The Golden partition holds an executable recovery image; MCUboot
can boot it directly in place. Provision it with `tools/golden.sh flash`,
which @ref development covers. Runtime replacement is disabled by default;
the explicit B020 option below permits replacement from confirmed flight. @ref targets has the addresses.

The state that matters is the state of the image in slot 0:

```mermaid
stateDiagram-v2
    [*] --> Confirmed: flashed and confirmed
    Confirmed --> Staged: upload verified, trial swap requested
    Staged --> Confirmed: fwu abort erases slot 1
    Staged --> Trial: reset, MCUboot checks slot 1 and swaps
    Trial --> Confirmed: ground writes boot_confirmed
    Trial --> Confirmed: reset before confirmation, MCUboot reverts
    Confirmed --> Golden: budget exhausted or primary invalid
    Golden --> Confirmed: ground refills budget and reboots
    Golden --> Staged: operator uploads a new image
```

`Confirmed` is a normal node. An update moves it to `Staged`: the image is in
slot 1, checked, and MCUboot has been asked for a trial swap
(`boot_request_upgrade(BOOT_UPGRADE_TEST)` in `kfsw-services/src/fwu/fwu.c`).
Nothing changes until the next reset. At that reset MCUboot checks the
signature of slot 1, swaps the two slots and starts the new image as a
`Trial`.

A trial ends in one of two ways. The operator checks the node and writes
`boot_confirmed` (table 32, offset `0x28`), and the new image stays. Or the
node resets for any reason before that, and MCUboot swaps the previous image
back. While MCUboot still needs slot 1 for that revert, the update service
refuses a new upload and an abort with `busy`.

The MCUboot hook is the second recovery path. After swaps and reverts it
consumes an attempt before jumping to the primary, including on commanded
resets. A valid trial runs even at zero; a confirmed image with zero budget,
or an invalid slot0, selects Golden. MCUboot validates its signature and bounds
and executes it from `0x080c0000`, leaving the flight image in slot0.

Golden remains latched at zero and never confirms slot0. It runs B013 startup
and system workqueue supervision, plus the separate 24 h ground watchdog.
Ground can refill `boot_attempts_left`, or activate a new flight image through
FWU, then reboot. Both front ends refill at activation. A trial that reverts
returns to the previous slot0 flight image, subject to the remaining budget;
Golden is never stored in either swap slot.

## An update from the ground

FWU lite is the path a ground station uses when the node has no room or no
need for a file first. The ground node sends, the flight node writes straight
into slot 1, and the operator drives each step:

```mermaid
sequenceDiagram
    participant OP as Operator console
    participant GND as Ground node
    participant NODE as Flight node
    participant MCU as MCUboot

    OP->>GND: fwu_lite send 2 image
    GND->>NODE: BEGIN with size and SHA-256
    NODE->>NODE: erase slot 1
    loop every block
        GND->>NODE: BLOCK offset, bytes, CRC32
        NODE-->>GND: accepted
    end
    OP->>GND: fwu_lite validate 2
    GND->>NODE: VERIFY
    NODE->>NODE: read slot 1 back, check CRC32 and SHA-256
    OP->>GND: fwu_lite flash 2
    GND->>NODE: START_FLASHING
    NODE->>NODE: request a trial swap, refill the boot budget
    OP->>NODE: csp reboot 2 pin
    NODE->>MCU: reset
    MCU->>MCU: check the signature, swap the slots
    OP->>NODE: check health, then set boot_confirmed
```

Each step answers one question. `send` says the bytes arrived; a lost contact
is resumed by sending again. `validate` says the bytes in flash are the bytes
that were sent. `flash` says MCUboot accepted the request, which shows as
`fwu_swap_scheduled` in table 30. None of them resets the node; the operator
does that with `csp reboot`. For flight activation, MCUboot checks the
signature at the swap.
After the reset, `boot_image` in table 32 says which image is running.

FTP upload to `/firmware.bin` takes the same writer and ends in the same
`Staged` state, with a CRC32 check instead of the SHA-256.

## Selecting the update paths

`CONFIG_KFSW_FWU` is the shared flash writer, transfer ownership and bootloader
backend. The front ends are selected separately:

| Selection | Configuration |
| --- | --- |
| Normal commands and reserved FTP upload | `CONFIG_KFSW_FWU_STANDARD=y`, `CONFIG_KFSW_FWU_LITE=n` |
| Lite only | `CONFIG_KFSW_FWU_STANDARD=n`, `CONFIG_KFSW_FWU_LITE=y` |
| Both | Both options enabled |
| Neither | Both options disabled; the full application emits a build warning |

Enable the shared backend for either path. Lite over CSP also needs
`CONFIG_KFSW_FWU_LITE_CSP=y`. Standard defaults on when the shared backend is
selected, preserving existing compositions. L496 Golden selects lite only;
F746 Golden carries both FTP and lite. Generic FTP remains independent. In a
lite-only build, `firmware.bin`
is an ordinary FTP filename, and the normal `fwu` shell group is absent.

Both update paths accept the same target-specific artifact bytes. MCUboot
images include the header, payload and signature TLVs; use `zephyr.signed.bin`.
Build a separate artifact for each target. Native tests prove transfer and
stored bytes; they do not execute a received MCU image.

## In-orbit Golden replacement (B019/B020)

Owner decision, 2026-12-05: **B019 is decided: MCUboot downgrade prevention
stays OFF**, including software version and hardware security-counter guards.
Golden replacement needs no downgrade guard. A correctly signed older version
is eligible; signature verification remains mandatory.

**B020 is opt-in:** `CONFIG_KFSW_GOLDEN_UPDATE`, default `n`. For NUCLEO flight,
layer `nucleo-golden-update.conf` after `nucleo-mcuboot-fwu-lite.conf` and the
normal MCUboot/FWU profiles, using the B002 shared flash map and hook. Golden
composition cannot enable the writer. With the option off its receiver handler,
validator and copy implementation are absent from the build. Enabling the
option also selects the event service. The generic ground
client may still send the operation; disabled receivers refuse it.

PROVISIONAL support is the NUCLEO swap layout with MCUboot ECDSA P-256 signatures.
The build exports the public half of the same signing key sysbuild gives the
application; no private key enters firmware. Other signing algorithms fail the
build. The PROVISIONAL upload-server stack default is 6144 bytes; the optional
profile also sets it explicitly. Hardware stack high-water is not measured.
The Pico W leaves this feature off.

From the ground, upload the **Golden-linked** `zephyr.signed.bin`, built with
`nucleo-golden.overlay`, into the ordinary secondary staging slot:

```text
fwu_lite send <node> /absolute/path/to/golden/zephyr.signed.bin
fwu_lite validate <node>
fwu_lite golden <node>
```

The last operation (lite opcode 7) checks B041 **activation** authority using
transport-supplied node and actual ingress. It checks the owning transfer and
generation, and requires verified staging, confirmed flight, and no pending
swap. Trial, pending activation, Golden itself, wrong ingress, unknown provenance,
wrong owner and stale transfer are refused. Upload alone never writes Golden.
The FWU lock excludes upload, abort, slot readers and activation throughout
validation and copying; flight slot0 is never written. This preserves a valid
confirmed flight fallback during the whole write.

Before any Golden erase, independently validate the complete staged artifact:
MCUboot header and TLV bounds, size no greater than the Golden partition,
SHA-256 of header/body/protected TLVs, matching signer key hash and P-256
signature. Reject unsupported flags, malformed/duplicate or unsupported TLVs,
wrong linkage, and any reset vector that is not Thumb and inside the image body
at Golden's address. CRC/SHA transfer verification alone is insufficient.
A failed precheck leaves Golden untouched.

**Non-atomic recovery window:** from the first erase until the replacement header
is committed, Golden is unavailable. Copy body and signature first and commit
the header last, then validate destination flash again. A power cut or flash
error can leave Golden erased or incomplete. The B002 hook rejects that Golden
and continues valid flight even with zero boot budget. It cannot provide Golden
recovery if flight subsequently fails too; ground must stage a fresh replacement
from confirmed flight. A cut after complete valid bytes can leave a valid new
Golden. This operation neither resets nor schedules a flight swap. Never send
ordinary `flash` for a Golden-linked artifact. Successful repeated requests for
the same session return completion without another erase or attempt; use owned
`abort` to release staging for a new upload.

Table 30 appends since-boot evidence, without moving existing offsets:

| Parameter | Offset | Meaning |
| --- | --- | --- |
| `golden_update_attempts` | `0x28` | Requests including refusals, excluding repeated success |
| `golden_update_completed` | `0x2c` | Successful replacements |
| `golden_update_failed` | `0x30` | Failed/refused requests |
| `golden_update_result` | `0x34` | Last signed errno; zero on success |
| `golden_update_state` | `0x38` | 0 idle, 1 accepted/writing, 2 completed, 3 failed/refused |

Counters wrap at 32 bits and reset on boot. Logs and FWU event source 11, ID 1
report accepted/completed/failed; payload is state u8, signed result i32 and
attempt count u32, with multi-byte fields big-endian. Accepted precedes erase;
completion follows destination validation. The synchronous operation can outlast
a contact timeout: reconcile owned status and evidence before retrying. Lost
activation replies report outcome unknown; the client does not retry blindly.
Evidence is volatile unless retained by the existing journal. Parameter reads
wait for the writer lock; events record the accepted transition during copying.

Software acceptance: `tests/unit/services_golden_update` uses real signatures
and flash simulation for accepted and refused paths, erase/write/readback errors,
header-last ordering and idempotence. `platform_mcuboot_hook` explicitly tests
erased/partial-header Golden and bad signature with a valid confirmed primary.
`tools/ci/golden-update.py <off-build> <on-build>` checks compiled writer absence
and presence plus disabled downgrade guards. `tools/ci/golden.py` still checks
Golden composition, partition fit and linkage. No hardware evidence is implied.

## Permanent Golden replacement of A

The F746 recovery composition carries standard FTP and FWU lite over CSP.
`tools/ci/golden.py --board nucleo_f746zg` builds it with
`f746-minimal.conf`, `f746-golden.conf`, `f746-zms-storage.conf`,
`f746-boot-budget.conf` and `f746-golden-upload.conf`, plus the CAN, UART,
flash-map, recovery-target and boot-mode overlays. Do not layer the L496
`nucleo-mcuboot-fwu.conf` swap/scrub profile into it.

On the 1 MiB F746, read the flash offsets against ST RM0385 table 3.

| Contents | Offset | Size | Erase sectors |
| --- | --- | --- | --- |
| MCUboot | 0x00000 | 64 KiB | 0 and 1 |
| Golden | 0x10000 | 192 KiB | 2, 3 and 4 |
| Flight A | 0x40000 | 256 KiB | 5 |
| Files | 0x80000 | 512 KiB | 6 and 7 |

The first two Golden sectors are 32 KiB each. The third is 128 KiB.
Automatic sizing can fall back to a single sector on this device.
The F746 profile sets the limit to eight, the number on the whole chip.
The Golden build check reads MCUboot's resolved configuration and rejects
a limit below three or a recovery partition that cuts through a sector.

There is no B slot. FTP uses LittleFS over the shared ZMS owner.
Golden disables parameter persistence, swap integration, scrub, Golden
replacement, automatic confirmation and stable-run budget refill. If storage
mount fails, FTP is unavailable; lite, parameters and commands still start.
Unknown media is refused without formatting it.

From an authorized ground node with a matching return route:

```text
ftp put 3 /build/zephyr.signed.bin /firmware.bin
ftp get 3 /boot/firmware_1.bin /build/readback.bin
```

Compare the readback with the uploaded signed artifact. `firmware_1.bin` is
physical A and `firmware_2.bin` is permanent Golden. Both file views are
read-only. A reader of A excludes uploads and aborts; active or failed writes
exclude A readers. Recovery bounds reads by the complete partition without a
swap trailer, including F746's single-sector A. Golden bytes must remain
unchanged throughout both upload paths. Upload completion does not reboot the
node or establish MCUboot signature acceptance.

The supported composition matrix has seven full cells. H denotes hosted
native_sim, L denotes L496, F denotes F746, 1 means replacement of A from
recovery, 2 means the A/B swap layout, and S/L denote standard FTP/lite.

| Target/layout | Standard FTP | Lite |
| --- | --- | --- |
| Hosted replacement | H1S core coverage only | H1L |
| Hosted swap | H2S | H2L |
| L496 swap | L2S | L2L |
| F746 recovery replacement | F1S | F1L |

H1S supplements the seven full cells; it is not an eighth full acceptance
cell. L496 replacement and F746 swap cells remain excluded by layout. This
matrix describes composition support, not physical acceptance.

Only permanent Golden writes A. BEGIN erases all of A, destroying the previous
image. ABORT also erases A. An interrupted upload may leave A incomplete;
MCUboot must reject it and return to Golden. There is no previous-A rollback.
A complete valid signed A may boot after an independent reset before explicit
validation or activation: Golden writes A directly. These commands do not add
a boot gate to the approved A + Golden layout. Transfer state is volatile; after a restart
begin a new upload rather than resuming it.

VERIFY flushes flash and independently reads the declared artifact bytes,
checking their CRC32 and SHA-256. START_FLASHING requires that verification:
READY means the image is verified, with
`swap_scheduled=false`. It does not reset the board. Command a reset separately;
MCUboot verifies the signature before selecting A. CRC is not authentication.
Golden remains available for another upload if A is rejected. The existing L4
swap profiles retain their offset, trailer and trial rollback behavior.

The native FWU and FWU-lite suites include recovery variants. `tools/ci/unit.sh`
runs the recovery guard and restart check after Twister. For a focused run,
build `tests/unit/services_fwu` with recovery enabled, then run
`python3 tests/unit/services_fwu/check_recovery.py /tmp/<build-directory>`
to check rejected compositions and restart after a partial upload. The restart
process selects only the inspection test, which checks idle service state and
inherited partial bytes before any abort or BEGIN. These checks
use simulated flash; they do not establish signature enforcement or physical
Golden fallback.

## Firmware files

With `CONFIG_KFSW_FWU_FILES`, FTP exposes both flash slots:

| FTP path | Contents |
| --- | --- |
| `/boot/firmware_1.bin` | Primary slot (`slot0`): the running image |
| `/boot/firmware_2.bin` | Secondary slot (`slot1`): the uploaded or previous image |

On the NUCLEO swap profile, MCUboot moves the candidate into the primary slot.
The previous image remains in the secondary slot until the next upload or
`fwu abort` erases it. These names identify slots, not firmware versions.

```text
ftp ls 2 /boot
ftp get 2 /boot/firmware_1.bin /build/running.bin
ftp get 2 /boot/firmware_2.bin /build/previous.bin
```

The files read flash directly; they use no space in the board's LittleFS
partition. They contain the MCUboot header, payload and TLVs, without slot
padding or swap metadata. The local mount is `/kfsw/boot`.

Both files are read-only. A secondary-slot reader blocks upload, abort and swap
requests until it closes. An incomplete or failed upload is unavailable.
A readable image has passed structural checks; MCUboot checks its signature
before booting it.

## FTP upload

Place `zephyr.signed.bin` in the sending node's filesystem, then run:

```text
ftp put 2 /build/zephyr.signed.bin /firmware.bin
```

`/firmware.bin` is the reserved upload path
(`CONFIG_KFSW_FTP_FIRMWARE_PATH`). It writes the secondary slot directly.
FTP paths such as `/build/zephyr.signed.bin` are relative to `/kfsw/ftp` on the
sending node; they are not paths on its Linux host.

Successful completion checks the IEEE CRC32 against received and independently
read stored bytes, flushes the image to flash and schedules a trial boot. FTP
retains its existing CRC-only wire metadata; content-based resume belongs to
FWU lite. Read it back through `/boot/firmware_2.bin` before
resetting the board.

## Boot, check, confirm

On the flight console:

```text
fwu status
reboot 0000
mcuboot
```

Check the running version over the link with `csp ident 2`. A completed upload
does not prove that the candidate booted. Check node health and read back the
previous image before accepting the candidate. From a ground node, confirm it
through the boot table:

```text
param set 2 boot_confirmed 1
param get 2 boot_attempts
```

`boot_attempts` drops to 0 once the confirmation is written. A value above 0
means the image is still on trial and the next reset reverts it.

On the board's own console, `mcuboot confirm` does the same.

To revert, reset without confirming. Upload and abort requests return `busy`
while MCUboot needs the secondary image for trial rollback.

## CAN profile

The NUCLEO updates over CAN with the MCUboot, update and CAN profiles combined,
and FWU lite if wanted. The exact build, signed with the same key as the
installed bootloader, and the upload, readback, revert and confirmation tests
are in [tests/hil/fwu/README.md](https://github.com/dgonzalez97/k-fsw/blob/main/tests/hil/fwu/README.md). The image to
send is `build/<target>/app/zephyr/zephyr.signed.bin`.

The host adapter and flight node use 500 kbit/s. The radio uses the same
services; match the UART baud rate at each radio end. When radio encryption is
enabled, establish both sessions with `comms uhf connect` before uploading. See
@ref communications for key setup. Firmware signatures and radio keys serve
separate purposes; keep separate keys for them.

## Errors

| Result | Action |
| --- | --- |
| `busy` | Wait for the current upload or slot reader to finish |
| `-EFBIG` | Check `max_image_bytes` in `fwu status` |
| `-ESPIPE` | Send the next expected offset |
| `-EAGAIN` | Finish sending the declared image size |
| `-EILSEQ` | Check the whole-image IEEE CRC32 |
| `-EIO` when scheduling | Check MCUboot configuration and the write offset |
| `fwu abort` fails | Read the flash error and retry cleanup; the slot may still contain bytes |

`fwu abort` erases the secondary slot, including any previous image kept there.
A failed erase leaves the service in `failed` with its transfer details intact.

## FWU lite

FWU lite uploads directly through CSP without an intermediate receiver file.
Its protocol is independent of the underlying CSP interface: the effective CSP
route selects CAN or UART/KISS. I2C requires a working CSP interface in the
communications layer; this update does not add one or automatic link switching.

Nodes built with `tools/k-ground` enable `CONFIG_KFSW_FWU_LITE_HOST_FILES` by
default and can read an absolute host path outside `/kfsw/`. Put the generated
test artifact at the project checkout root, keeping it out of Git:

```bash
cp /absolute/path/to/build/app/zephyr/zephyr.signed.bin ./firmware.bin
sha256sum ./firmware.bin
```

Then use the Linux KFSW console:

```text
fwu_lite send 2 /absolute/path/to/k-fsw/firmware.bin
fwu_lite status 2
fwu_lite validate 2
fwu_lite flash 2
```

`send` reports receipt only. It does not validate, activate or reset the target.
`validate` independently reads stored bytes and checks CRC32 and SHA-256,
leaving `verified`. `flash` requires that state and leaves `ready`; repeating
it returns the same outcome without scheduling or counting another update.
Check `swap_scheduled` and the target's boot arrangement before a separate reset.
MCUboot retains flight signature authority; the digest is content identity,
not sender authentication or pre-boot signature validation. The separate
Golden operation above adds signature validation before writing recovery.

For a short contact, repeat the same `send` command after restoring the route.
The receiver must stay powered. The sender reconciles the artifact descriptor,
transfer identity and progress, checks the local prefix CRC, then continues
without erasing accepted bytes. A changed image or another sender is refused.
Timeout and retry exhaustion preserve the upload. Use `fwu_lite abort <node>`
from the owning sender to deliberately erase it before replacing the image.
Failed cleanup retains the identity so the owner can retry.

Status distinguishes `received` bytes, including the live RAM buffer, from
`committed` bytes physically written. A failed multi-buffer write can commit a
prefix without accepting the complete block; only `failed` may therefore report
more committed than received bytes. Status remains readable and the owner can
retry abort. Neither count means verified. Session state and
accepted RAM bytes do not survive a receiver restart; begin a fresh upload after
reset. No durable checkpoint or automatic failover is provided in this version.

Blocks have byte offsets and CRC32. Replies bind to the operation, request,
transfer and generation. Identical retries include the short final block;
changed duplicates and stale handles are rejected. Both ends use the same
configured block size, default 160 bytes. RDP remains optional and off by
default. Older lite wire formats are incompatible; update the sender and
receiver together. Firmware artifact format is unchanged.

A hardware sending node reads a file in its own filesystem. A receiving board
needs no filesystem staging for lite. FTP uses a file in the sending node's
filesystem, so stage the same root artifact there when testing the normal path.

### Hosted acceptance

The hosted fixtures run the production endpoints and compare the target slot
with the exact source bytes. Without an input override they create an ignored,
temporary test artifact at the checkout root. Use a signed target artifact for
the same-image check:

```bash
KFSW_FWU_TEST_IMAGE="$PWD/firmware.bin" tests/k-ground-fwu-lite-smoke.sh --lossy --contacts
KFSW_FWU_TEST_IMAGE="$PWD/firmware.bin" tests/k-ground-fwu-ftp-smoke.sh --lossy
```

Set `KFSW_CSP_VERSION=1` to repeat with CSP v1. Lite loss tests drop BEGIN and
final-block replies; contact tests interrupt three contacts while the receiver
stays running. These software checks provide no physical boot evidence.

### Reset during a hosted update

Use a fresh output directory so the review sees only one run per checkpoint.
The receiver reboots after the first or eightieth sector erase, or after
512 or 65,536 bytes written. The sender reconnects and retries the transfer.

```bash
export KFSW_OUTPUT_ROOT="$(mktemp -d)"
export KFSW_CSP_VERSION=2
for protocol in ftp lite
do
    for cut in erase-1 erase-80 write-512 write-65536
    do
        ../.venv/bin/python tests/fwu-smoke.py --protocol "$protocol" --interrupt "$cut" || exit 1
    done
done
../.venv/bin/python tests/fwu_matrix.py "$KFSW_OUTPUT_ROOT"/k-ground-fwu/interrupted-*/*-csp2-*
```

Save each case directory with its receiver log, flash snapshots and JSON
reports. The live test checks that no swap was scheduled. The offline review
reconstructs the expected slot at the cut and after recovery. It also checks
the reported guard status and compares the fixture, dependencies and flash
map across the eight cases. A passing run covers native simulation only.

## Returning from Golden over CAN {#firmware_golden_return}

A node that is running Golden stays on the recovery image until an application
is installed again. These steps do that over CAN from a ground node. The reboot
and swap times were measured on a NUCLEO-L496ZG on 20 November 2026, with CAN at
1 Mbit/s and CSP v1. The upload was measured there on 21 November at 500 kbit/s,
in one pass with no block resent.

The host CAN interface needs a transmit queue of 1000 frames. With the default
of 10, sends fail with ENOBUFS and the upload stops:

```bash
sudo ip link set can0 txqueuelen 1000
```

1. Check which image the node runs:

   ```text
   log remote <node>
   ```

   The newest `@BOOT` line shows `image=golden`.

2. Upload the application image. The path is read on the ground node's host, so
   it must be absolute, and the ground node needs
   `CONFIG_KFSW_FWU_LITE_HOST_FILES`. The image is
   `build/<target>/app/zephyr/zephyr.signed.bin`.

   ```text
   fwu_lite send <node> /absolute/path/to/zephyr.signed.bin
   ```

   A complete upload prints `Upload complete; no validation or activation
   requested; <n> block(s) resent`, then the status lines, then
   `Run: fwu_lite validate <node>`. If it stops, the command prints
   `Upload stopped` and `Receiver progress retained`. Repeat the same command
   with the same image to resume.

3. Check the bytes stored in the node:

   ```text
   fwu_lite validate <node>
   ```

   The output is `Stored image verified; activation not requested`, then status
   lines that include `state: verified`.

4. Schedule the swap:

   ```text
   fwu_lite flash <node>
   ```

   The output is `Node <node> image ready; swap scheduled: yes`, then
   `No reset requested; check target boot behavior before resetting`. This
   command does not reset the node.

5. Reset the node:

   ```text
   csp reboot <node> <pin>
   ```

   The reply is `rebooting in 500 ms`. The node does not restart at once: it
   waits for its watchdog, about 20 s on the bench, and then MCUboot takes about
   40 s to swap the slots and start the application as a trial. Allow about a
   minute in total. `<pin>` is the node's reboot pin; the compiled default is
   `0000`.

   Keep the bus quiet until the node answers again. On 20 November the ground
   polled housekeeping five times a second during the slower trial start. The
   node ran out of CSP buffers within about six seconds and panicked.

6. Wait for the application to start:

   ```text
   log remote <node>
   ```

   Repeat until the newest `@BOOT` line shows `image=application`. If it still
   shows `image=golden` after the wait in step 5, the application has not
   started. Do not go on to step 7. Read the log for the cause, then repeat from
   step 4.

7. Confirm the application:

   ```text
   param set <node> boot_confirmed 1
   param get <node> boot_attempts
   ```

   The set command prints the stored value. `boot_attempts` reads 0 once the
   confirmation is written. Check the node's health before this step, as in the
   Boot, check, confirm section above. `boot_confirmed` cannot be cleared once
   it is set.

If step 7 is skipped, the application stays on trial until the next reset. Any
reset, including a watchdog reset or a commanded reboot, makes MCUboot swap the
previous image back. The node then runs Golden again. Check it with step 1 and
repeat from step 2.

## Related

- @ref targets has the flash map and MCUboot configuration.
- `tests/hil/mcuboot/rollback.sh`: bootloader revert and wrong-key tests.

## Boot budget and MCUboot

The NUCLEO composition completes swaps and reverts before selecting an image.
`CONFIG_KFSW_MCUBOOT_HOOK` supports swap-using-offset with the dedicated
NVS partition and F746 firmware-loader mode with the shared ZMS owner.
`CONFIG_KFSW_BOOT_BUDGET` schedules the stable flight
refill; it performs no application-side counting. Linux does not count boots.

On the L496 swap layout every primary start spends one attempt, including a
commanded reset. The last
attempt still runs. At zero, a valid unconfirmed trial still runs so MCUboot
can revert it on the next reset. Otherwise MCUboot validates Golden using its
own hash/signature/TLV validator with populated swap geometry. The complete
image must fit 192,512 bytes, and its reset vector must point into its body in
the Golden partition. Both images invalid means panic followed by the 30 s
IWDG reset, with no store writes. Invalid Golden with valid primary continues
the primary. A store I/O fault disables counting and writes for that boot;
a store that is empty or has no valid budget uses the compiled maximum.

F746 uses the same durable B002 budget API. Its MCUboot hook first calls the
pinned firmware loader, which validates and selects A or Golden. An actual A
launch consumes one attempt; the last allowed attempt runs. At an already
exhausted budget, the hook checks `bootmode_set(BOOT_MODE_TYPE_BOOTLOADER)`
and reboots only if it succeeds. On the next boot MCUboot consumes that
request and tries Golden. Invalid Golden retains MCUboot's valid-A fallback;
the hook remembers the consumed request and does not request another reset
on that boot. A boot-mode read/write error also keeps valid A and logs the
error. Golden launches never consume A attempts.

Both F746 recipes reserve `0x2004ff00..0x2004ffff` outside kernel SRAM and
select the same retained boot-mode byte. Cache management enables the pinned
retained-RAM driver's flush before reset on Cortex-M7. Hardware retention
across reset remains a bench acceptance requirement. The F746 composition
uses the application's existing fatal-error reboot and commanded reset;
it does not arm a watchdog or detect a scheduler hang.

The F746 ZMS store uses IDs `0x10000` for budget and `0x10002` for entry
evidence; logical disk sectors use IDs 1 through 48. Bootloader, A and Golden
use the same format, initialization, locking and failed-append recovery.
No second store mounts over the region. Record CRC validation and bounded
history recovery remain unchanged. Garbage collection can discard older
history. ZMS CRC/I/O failures remain errors rather than granting attempts.

`boot_attempts_left` (table 32, `0x2b`) and `boot_attempts_max` (`0x3c`) remain
read/write u8 parameters. Accepted maxima are 3, 5 and 10; default 3. Raising
the maximum never refills, lowering clamps. `golden attempts 3` or
`param set boot_attempts_left 3` refills immediately in the platform boot store;
`param save` is unnecessary. Snapshots and defaults never overwrite it.
Operators refill before planned reboots if they need to preserve the budget.
Stable healthy flight runs refill after 600 s by default. Golden never
schedules this refill. FWU activation refills. A refill that cannot be stored
is counted in `fwu_budget_refill_failed` (table 30, offset `0x3c`) and does not
invalidate the activation.

`golden_enter <pin>` (command ID 24), or shell `golden enter [node] <pin>`,
sets the budget to zero and schedules a commanded reboot. It does not copy an
image or request a swap. MCUboot trial/revert precedence still applies.

Read-only evidence in table 32:

| Parameter | Offset | Meaning |
| --- | --- | --- |
| `boot_golden_reason` | `0x3f` (PROVISIONAL) | 0 no classified reason, 1 budget, 2 primary invalid (swap hook), 255 unavailable |
| `boot_golden_entries` | `0xb0` (PROVISIONAL) | PRIMARY to GOLDEN transitions, saturating at 65535; 65535 also unavailable |

F746 firmware-loader selection does not distinguish button entry from invalid
A; both have reason 0 when the budget is nonzero. A blank entry history starts
with primary and zero transitions. Repeated Golden
starts leave the count unchanged. NVS ID 3 stores `G`, version 2, last image,
reason, little-endian u16 entries and CRC32. Reads walk valid history, including
an interrupted append. Budget ID 1 and B204 history recovery are unchanged.
The two 2 KiB NVS pages remain at `0xef000..0xeffff`; no mount error formats them.

B007's guard only protected the removed app-side copy path: check/claim/ack,
the FWU local-install claim and Golden-confirm acknowledgement are removed.
Legacy guard ID 2 is reserved and ignored. `boot_golden_blocked` is retired;
offset `0x3e` remains reserved. No legacy G/version-1 record can be read as
entry evidence. Golden confirmation, including a manual parameter write, is
refused so an in-place recovery image cannot confirm slot0's trial.

Build Golden with `nucleo-golden.overlay` and provision it before the new
bootloader. An older image linked for slot0 fails the vector check. The flash
layout is unchanged. Build checks enforce hook configuration, equal compiled
attempt limits, MCUboot's 64 KiB limit, Golden composition, size and vector.

Software checks:

```sh
./k-fsw/tests/boot-budget-smoke.sh
./k-fsw/tools/ci/golden.py --board nucleo_l496zg
```

The hosted model calls the real decision functions and NVS across process
restarts; it proves three primary starts, Golden latch, refill exit, unchanged
image partitions and byte cuts during an entry append. It does not execute
MCUboot or prove physical transport behaviour.

### B002 hardware acceptance (NOT RUN)

Use the bench `.env` identities, ST-Link, console by-id, CAN at 500 kbit/s and
KISS UART. Golden routes remain `3 CAN,17 CAN,16 KISS,0/0 KISS`. Record repository
SHAs, dirty diffs, hook configuration, image sizes, both budget parameters,
reason and entries. Capture effective routes, CAN/KISS tx/rx/txerr/rxerr/drop/frame
and bidirectional pings in flight and Golden. Hardware scripts require the
owner's bench session and must not be run as software checks.

- G3: use `tests/hil/golden-hang-smoke.sh confirmed`. The confirmed image spins
  in PRE_KERNEL_1, before the old budget init. After N+1 watchdog resets expect
  `@BOOT ... image=golden`, reason 1. Compare slot0 dumps after the completed
  swap and after recovery: identical bytes.
- G6: `tests/hil/golden-slot0-smoke.sh` flips one byte at `0x08010400`; expect
  Golden on the next reset, reason 2. Compare the full slot0 dump, allowing
  only that byte to differ.
- G6b: corrupt Golden too. Expect ~30 s resets. Dump budget twice: identical.
- Latch: reset Golden and expire its ground watchdog. Expect Golden again and
  the same transition count.
- Exit: refill `boot_attempts_left` to 3 and reboot. Expect the retained flight
  image with 2 left, unless invalid.
- FWU from Golden: upload through FWU lite, activate, reboot into the new trial
  and confirm it from the flight image. Repeat interrupted CAN uploads; each
  primary boot after a cut spends exactly one attempt.

HIL: NOT RUN. No physical acceptance is claimed by the software checks.
