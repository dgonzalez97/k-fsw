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
ran before it. The Golden partition holds the recovery image as data; MCUboot
never boots it from there, and nothing on the node writes it. It is flashed
once per board with `tools/golden.sh flash`, which @ref development covers,
and every runtime path only reads it. @ref targets has the addresses.

The state that matters is the state of the image in slot 0:

```mermaid
stateDiagram-v2
    [*] --> Confirmed: flashed and confirmed
    Confirmed --> Staged: upload verified, trial swap requested
    Staged --> Confirmed: fwu abort erases slot 1
    Staged --> Trial: reset, MCUboot checks slot 1 and swaps
    Trial --> Confirmed: ground writes boot_confirmed
    Trial --> Confirmed: reset before confirmation, MCUboot reverts
    Confirmed --> GoldenTrial: no boot attempts left, Golden copied to slot 1
    GoldenTrial --> Golden: Golden confirms itself at start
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

The boot budget is the second path, in builds with
`CONFIG_KFSW_BOOT_BUDGET` (the MCUboot update profile). Every reset that was
not a commanded reboot spends one attempt before `main()` runs. When none is left, the early
boot service copies the Golden partition into slot 1 and requests a trial
swap, exactly as an upload would. If a revert is still pending it reboots
first and lets MCUboot revert, so Golden is only installed over an image that
has had its chance. Golden confirms itself once it has started, because no
operator is there to do it, and waits for the ground to upload a replacement.
Installing an image through either update front end refills the budget.

The install that brings Golden in refills the record, but that write is allowed
to fail without failing the install, and no later path retries it. Golden
therefore refills again from a `SYS_INIT` at its own startup
(`kfsw-services/src/boot_budget.c`, `POST_KERNEL` 52, compiled only when
`CONFIG_KFSW_GOLDEN_IMAGE`). A failure there is logged and startup continues:
Golden spends no attempts itself, so an unwritable record costs it nothing, and
the next successful write restores the count for whatever it installs.
`tests/boot-budget-smoke.sh` drains the record and restarts Golden to prove it.

`fwu abort` from `Staged` erases slot 1, which also removes the previous
image kept there, and the node goes on running what it ran before, Golden
included. After the next upload the previous image is gone anyway.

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
does that with `csp reboot`. Only MCUboot checks the signature, at the swap.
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
selected, preserving existing compositions; Golden profiles explicitly select
lite only. Generic FTP remains independent. In a lite-only build, `firmware.bin`
is an ordinary FTP filename, and the normal `fwu` shell group is absent.

Both update paths accept the same target-specific artifact bytes. MCUboot
images include the header, payload and signature TLVs; use `zephyr.signed.bin`.
Build a separate artifact for each target. Native tests prove transfer and
stored bytes; they do not execute a received MCU image.

## Permanent Golden replacement of A

The opt-in F746 recovery composition uses the existing FWU-lite CSP service.
Apply `f746-minimal.conf`, `f746-golden.conf`, then
`f746-golden-upload.conf`, with the shared `f746-recovery-flash.overlay`
and `f746-golden-upload.overlay`. Retain the selected link configuration.
The layout is boot 64 KiB, executable Golden 192 KiB, A 256 KiB and files
512 KiB. There is no B slot. This profile does not enable storage.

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
MCUboot retains signature authority; the digest is content identity, not sender
authentication or pre-boot signature validation.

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

The NUCLEO swap composition uses two recovery mechanisms in this order:

1. MCUboot runs first. It swaps a trial image in and reverts an unconfirmed
   image on the following reset. The application cannot override that decision.
2. After flash and reset-cause drivers initialize, before `main()` and any
   filesystem mount, K-FSW reads the early flash record and consumes one attempt
   for an unexplained reset. Confirmation and reversion never refill it. A
   stable run does: after `CONFIG_KFSW_BOOT_BUDGET_STABLE_S` (600 s by
   default) with health supervision running, where the image has it, and no
   deadline fault in that window, the count goes back to the live maximum. An
   image that keeps resetting before then still runs out.
3. At zero, K-FSW calls `kfsw_golden_install()`. A pending revert returns
   `-EBUSY`: K-FSW resets immediately and lets MCUboot revert first. The reverted
   application's zero budget then installs Golden. A missing Golden image or
   an installation error is reported once at startup and normal startup proceeds.
4. Golden has no budget and cannot install itself. It confirms its trial image
   at startup, refills the record, and remains reachable for an operator to
   install a replacement. Its ground watchdog restarts it into itself after a
   day without a feed.
5. Either front end refills the budget, because both reach it through the same
   activation. Golden runs the lite front end, so the image it installs starts
   with a full budget.

`boot_golden_blocked` is a read-only u8 at table 32, offset `0x3e`:

```text
param get boot_golden_blocked
boot_golden_blocked = 1
```

Values are `0` eligible, `1` awaiting successful Golden confirmation, and `255`
when storage is unavailable or the state is not established. Sampling reads a
cache and performs no flash I/O. FWU persists pending after admission checks,
before the first installation erase. A failed destructive attempt stays blocked;
subsequent requests return `-EALREADY` without installation, cleanup, activation
or reboot. An explicit abort of the owned session can clean it up but cannot
rearm Golden. A pending revert or other pre-admission refusal consumes no guard.

Only successful confirmation by an executing Golden clears pending. Application
confirmation, stable runs, FWU budget refills, limit changes, defaults and
snapshots never clear it. Acknowledgement failure is logged without changing the
successful MCUboot confirmation result. Update the provisioned Golden to include
acknowledgement before relying on rearming; older Golden images cannot rearm it.

Damaged early-store mounts are refused without formatting, leaving budget and
guard unavailable until authorized repair. A damaged budget record in a store
that mounts continues from the newest good count still in NVS history
(`CONFIG_KFSW_BOOT_STORE_HISTORY_MAX` older records are tried); only when none
is left does the budget restart from `CONFIG_KFSW_BOOT_ATTEMPTS_MAX`, so a
damaged record cannot grant a failing image a fresh budget. A malformed guard also refuses
installation; successful Golden confirmation can replace it if the store mounts
and accepts the write. Fresh or legacy stores with no guard remain compatible.
Complete out-of-band erasure or arbitrary loss of all metadata cannot be
recognized as prior pending history. This guard does not repair an unbootable
primary or failures before the early boot check, authenticate Golden in the
application, or prove sustained health or physical transport availability.

`boot_attempts_left` (table 32, offset `0x2b`) and `boot_attempts_max`
(offset `0x3c`) are readable and writable u8 parameters. The compiled maximum
is `CONFIG_KFSW_BOOT_ATTEMPTS_MAX=3`; accepted maxima are 3, 5 and 10. Raising
it does not refill the count. Lowering it clamps the count. Remaining attempts
must be between zero and the live maximum. A watchdog feed refills nothing;
a stable run refills the count as described above, and writes only when an
attempt was spent. FWU activation refills the record to the live maximum after
installing an image; a store failure is reported without invalidating the image.

`golden attempts` reads the count and `golden attempts 3` writes it, in the
style of `gndwdt timeout`; it touches that parameter and nothing else. The
equivalent parameter operation is `param set boot_attempts_left 3`, followed by
`param save`.
These two parameters persist on an accepted write through their owner, so save
is harmless but unnecessary for them. They are excluded from filesystem
snapshot save, restore and `param defaults`: restoring an older snapshot must
never undo early boot consumption. Golden carries no budget of its own, but it
does serve both parameters, because an operator who has just recovered a node
needs to see and prime the budget of the image they are about to install.

The NUCLEO record uses the two 2 KiB erase pages at `0xEF000..0xEFFFF`, taken
from Golden's end. Boot and slot boundaries stay unchanged. Golden has 188 KiB
and the filesystem still starts at `0xF0000`. Zephyr NVS appends an 8-byte
versioned, CRC32-protected record and an 8-byte allocation entry, about 16 bytes
per changed budget on this target, plus sector-management entries. Garbage
collection rotates the two pages; an interrupted append leaves the preceding
committed record available. native_sim uses two 4 KiB erase pages because its
flash geometry differs. A read or write failure is reported and never prevents
a later reset; durable consumption cannot be guaranteed while flash is faulty.

A commanded reboot is exempt only with both a software reset mask and a
CRC-valid `KFSW_LASTWORDS_COMMANDED` note. STM32 can also report the PIN flag
with a software reset; any watchdog, brownout, power-on or unknown bit defeats
the exemption. Ground-watchdog expiry calls `sys_reboot()` without writing a
commanded note. native_sim cannot preserve the retained note across its process
restart and always spends an attempt, including on commanded reboot. NUCLEO
has the reset-mask and retained-note mechanism, but the note is ordinary
`.noinit` RAM without a bootloader-reserved handoff region. Its survival through
MCUboot is not established. Missing or invalid evidence spends an attempt,
which drains toward Golden instead of permitting an endless crash loop.
A power cut correctly spends an attempt regardless of any old note.

A budget of three is three startups. Blank budget flash starts at the compiled
maximum, so the application observes 2, then 1, then 0, and the startup that
spends the last attempt still runs: the one after it finds nothing left and
installs Golden. FWU writes the maximum before the reset, so the ground reads 3
on the image it has just installed. An image that never reaches the flash-ready
initialization cannot spend anything, and MCUboot's trial revert is what
answers for it.

Software checks:

```sh
./k-fsw/tests/boot-budget-smoke.sh
./k-fsw/tools/ci/unit.sh -s kfsw.services.boot_budget -s kfsw.services.gndwdt
```

The smoke uses the real flash record, early boot service, FWU writer and Golden
installer across process restarts. Its hosted bootloader model verifies the
copied bytes and then selects the Golden executable. It does not execute
MCUboot or validate a signature. The unit fixture supplies MCUboot TEST/REVERT
responses to prove that an outstanding revert protects the secondary slot and
does not refill the budget. NUCLEO acceptance must still exercise the actual
bootloader, commanded reboot, watchdog expiry and interrupted flash updates.

On the bench, install Golden first, read both table 32 budget parameters,
set the maximum to 3, then write `boot_attempts_left 3`. Record a commanded
reboot and its reset mask/lastwords note, then withhold watchdog contact across
restarts until Golden is reached. Repeat with real power cuts during record
updates and page rotation, checking that the previous valid record remains
readable. This sequence resets and replaces the application; run it only in
the owner's bench session with the recovery image and links verified.
