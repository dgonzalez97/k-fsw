# Firmware update<!-- {#firmware_update} -->

Upload a signed image, reboot into it, check the node, then confirm it.

| Target | If the new image fails |
| --- | --- |
| L4 swap profile | The next reset restores the previous image if the trial is unconfirmed |
| F746 | A + Golden recovery, described below |

A hung image resets on its own only when the watchdog and health monitoring are
configured.

## Slots and image states

The NUCLEO-L496ZG swap profile uses three image partitions.

- **Slot 0** holds the running flight image.
- **Slot 1** receives the upload. After a swap it holds the previous image.
- **Golden** holds a recovery image that runs in place. Provision it with
  `tools/golden.sh flash` (@ref development).

See @ref targets for the flash addresses.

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

| State | Meaning |
| --- | --- |
| `Confirmed` | Normal node |
| `Staged` | The image is in slot 1 and checked, and a trial swap is requested (`boot_request_upgrade(BOOT_UPGRADE_TEST)` in `kfsw-services/src/fwu/fwu.c`). Nothing changes until the next reset |
| `Trial` | MCUboot checked the signature, swapped the slots and started the new image |
| `Golden` | Recovery image running in place |

**Ending a trial.** Write `boot_confirmed` (table 32, offset `0x28`) to keep the new
image. **Any earlier reset restores the previous one.** Uploads and aborts return `busy`
while the trial runs.

**Entering Golden.** Every primary start spends one boot attempt, including commanded
resets. A valid trial runs even at zero. A confirmed image with zero budget, or an invalid
slot0, selects Golden. MCUboot checks Golden's signature and runs it from `0x080c0000`.
The flight image stays in slot0.

**Running Golden.** The budget stays at zero. Golden cannot confirm the flight image. Its
ground watchdog defaults to 24 hours.

**Leaving Golden.** Refill `boot_attempts_left`, or activate a new flight image, then
reboot. Activation through FTP or FWU lite refills the budget.

## An update from the ground

Send a signed image with FWU lite from the ground node's console.

```mermaid
sequenceDiagram
    box Ground node
        participant OP as Operator console
        participant GND as CSP client
    end
    box Flight node
        participant NODE as Flight application
        participant MCU as MCUboot
    end

    OP->>GND: fwu_lite send 2 /path/zephyr.signed.bin
    GND->>NODE: BEGIN with image descriptor
    NODE->>NODE: erase slot 1
    loop every block
        GND->>NODE: BLOCK offset, bytes, CRC32
        NODE-->>GND: accepted
    end
    OP->>GND: fwu_lite validate 2
    GND->>NODE: VERIFY
    NODE->>NODE: check CRC32 and SHA-256 in slot 1
    OP->>GND: fwu_lite flash 2 PIN
    GND->>NODE: START_FLASHING
    NODE->>NODE: schedule trial and refill boot budget
    OP->>GND: csp reboot 2 PIN
    GND->>NODE: reboot
    NODE->>MCU: reset
    MCU->>MCU: verify signature and swap slots
    MCU->>NODE: start trial image
    OP->>GND: check identity, links and health
    GND->>NODE: query trial image
    NODE-->>GND: report status
    GND-->>OP: show results
    opt Checks pass
        OP->>GND: param set 2 boot_confirmed 1 PIN
        GND->>NODE: confirm trial image
    end
```

- If the link drops, repeat `send` with the same image to resume.
- Check `fwu_swap_scheduled` in table 30 before issuing `csp reboot`.
- After the reset, `boot_image` in table 32 identifies the running image.

FTP upload to `/firmware.bin` ends in the same `Staged` state after a CRC32 check.

## Selecting the update paths

Both paths need `CONFIG_KFSW_FWU`. Select the front ends separately.

| Selection | Configuration |
| --- | --- |
| Normal commands and reserved FTP upload | `CONFIG_KFSW_FWU_STANDARD=y`, `CONFIG_KFSW_FWU_LITE=n` |
| Lite only | `CONFIG_KFSW_FWU_STANDARD=n`, `CONFIG_KFSW_FWU_LITE=y` |
| Both | `CONFIG_KFSW_FWU_STANDARD=y`, `CONFIG_KFSW_FWU_LITE=y` |
| Neither (build warning) | `CONFIG_KFSW_FWU_STANDARD=n`, `CONFIG_KFSW_FWU_LITE=n` |

- Lite over CSP also needs `CONFIG_KFSW_FWU_LITE_CSP=y`.
- Standard is on by default.
- L496 Golden selects lite only. F746 Golden carries both FTP and lite.
- In a lite-only build, `firmware.bin` is an ordinary FTP filename and the `fwu` shell
  group is absent.

Both paths accept `zephyr.signed.bin`, built separately for each target. Native tests
check transfer and stored bytes. They do not execute a received MCU image.

## Replacing Golden from flight

Only a confirmed flight image can replace Golden. Finish or cancel any pending swap
first. Slot 0 stays untouched.

**Golden is unavailable during the copy.** A power loss after the erase can leave the node
without a recovery image. MCUboot can still start a valid flight image, even at zero
attempts. If that image also fails, the node has no recovery until a valid copy is
installed.

### Build the flight image

Replacement is off by default (`CONFIG_KFSW_GOLDEN_UPDATE=n`). On the NUCLEO-L496ZG swap
profile, add `nucleo-mcuboot-fwu-lite.conf` and then `nucleo-golden-update.conf` to the
usual MCUboot and FWU configuration.

- Golden itself cannot include the writer. Pico W leaves it disabled.
- A receiver built without the writer rejects the command.
- The profile requires MCUboot ECDSA P-256 signatures and embeds the application's public
  key.
- **Downgrades are accepted.** MCUboot runs a correctly signed older version.
- The upload server stack is 6144 bytes. Peak use on the board is not measured.

### Stage and install the image

Build `zephyr.signed.bin` for the Golden address with `nucleo-golden.overlay`. Only the last
command writes Golden.

```text
fwu_lite send <node> /absolute/path/to/golden/zephyr.signed.bin
fwu_lite validate <node>
fwu_lite golden <node> <pin>
```

The `golden` command (FWU lite opcode 7) requires the target node's PIN and the current
verified transfer. Stale requests and active readers are rejected.

Before erasing Golden, the receiver checks:

- the image against the partition size
- the MCUboot header and TLVs
- the signer key hash and P-256 signature
- the SHA-256 digest over the header, body and protected TLVs
- that the reset vector selects Thumb code inside the image body at Golden's
  address

A failed check leaves the existing Golden image intact.

The header is written last and the destination is checked again. Other FWU operations wait
during the copy. The command neither reboots the node nor schedules a flight swap.

### Check the result

The copy can take longer than a ground contact. If the reply is lost, check
`fwu_lite status <node>` and table 30 before retrying. Repeating a successful request in the
same session erases nothing. Free the staging slot with `fwu_lite abort <node>`.

| Parameter | Offset | Meaning |
| --- | --- | --- |
| `golden_update_attempts` | `0x28` | Requests including refusals, excluding repeated success |
| `golden_update_completed` | `0x2c` | Successful replacements |
| `golden_update_failed` | `0x30` | Failed/refused requests |
| `golden_update_result` | `0x34` | Last signed errno; zero on success |
| `golden_update_state` | `0x38` | 0 idle, 1 accepted/writing, 2 completed, 3 failed/refused |

The 32-bit counters wrap and reset on boot. Parameter reads wait for the writer. The FWU log
and event (source 11, ID 1) record acceptance, completion and failure. The event payload
holds the state (`u8`), result (`i32`) and attempt count (`u32`) in big-endian order. Only
journaled records survive a restart.

### Software checks

- `tests/unit/services_golden_update` tests refusals, flash errors and repeated requests
  with real signatures on simulated flash.
- `platform_mcuboot_hook` checks that confirmed flight boots with an erased or invalid
  Golden.
- `tools/ci/golden-update.py <off-build> <on-build>` checks the writer and downgrade
  settings.
- `tools/ci/golden.py` checks the Golden image's features, size and link address.

## Permanent Golden replacement of A

This applies to the F746, where slot A holds the only flight image. End the upload with the
PIN of the board.

```text
ftp put 3 /build/zephyr.signed.bin /firmware.bin 1234
ftp get 3 /boot/firmware_1.bin /build/readback.bin
```

Compare the readback with the uploaded file. The upload does not reboot the node. MCUboot
checks the signature at the next boot.

**There is no previous-A rollback.** Golden writes A directly. Starting or aborting an
upload erases all of A. After an interrupted upload, MCUboot must reject A and return to
Golden.

**A complete valid signed A may boot after any reset**, even before validation or
activation.

**Layout.** There is no B slot.

| Region | Size |
| --- | --- |
| Boot | 64 KiB |
| Executable Golden | 192 KiB |
| A | 256 KiB |
| Files | 512 KiB |

**Build.** `tools/ci/golden.py --board nucleo_f746zg` builds the F746 recovery image with
FTP and FWU lite over CSP. It uses `f746-minimal.conf`, `f746-golden.conf`,
`f746-zms-storage.conf`, `f746-boot-budget.conf` and `f746-golden-upload.conf`, plus the
CAN, UART, flash-map, recovery-target and boot-mode overlays. Do not add the L496
`nucleo-mcuboot-fwu.conf` profile.

**Golden configuration.** Golden disables parameter persistence, swap integration, scrub,
Golden replacement, automatic confirmation and stable-run budget refill. If storage does
not mount, FTP is unavailable, and lite, parameters and commands still start. Unknown media
is never formatted.

**File views.** `firmware_1.bin` is A and `firmware_2.bin` is Golden. Both are read-only. An
open reader of A blocks uploads and aborts.

**Lite sequence.**

1. Upload and run `fwu_lite validate`. It checks the stored CRC32 and SHA-256.
2. Run `fwu_lite flash`. Expect state `ready` with `swap_scheduled=false`.
3. Reset the board with a separate command. MCUboot verifies the signature before it
   selects A.
4. If A is rejected, upload again from Golden. Transfer state is lost at a restart.

The codes in this support table combine target (H hosted native_sim, L L496, F F746), layout
(1 replacement of A, 2 A/B swap) and path (S standard FTP, L lite).

| Target/layout | Standard FTP | Lite |
| --- | --- | --- |
| Hosted replacement | H1S core coverage only | H1L |
| Hosted swap | H2S | H2L |
| L496 swap | L2S | L2L |
| F746 recovery replacement | F1S | F1L |

The table shows build support and gives no physical acceptance. H1S has core coverage only.

**Tests.** `tools/ci/unit.sh` runs the recovery guard and restart check after Twister. For
a focused run:

1. Build `tests/unit/services_fwu` with recovery enabled.
2. Run
   `python3 tests/unit/services_fwu/check_recovery.py /tmp/<build-directory>`.

It checks rejected configurations and a restart after a partial upload on simulated flash.
Signature enforcement and physical Golden fallback need a bench test.

## Firmware files

With `CONFIG_KFSW_FWU_FILES`, FTP exposes both flash slots:

| FTP path | Contents |
| --- | --- |
| `/boot/firmware_1.bin` | Primary slot (`slot0`): the running image |
| `/boot/firmware_2.bin` | Secondary slot (`slot1`): the uploaded or previous image |

```text
ftp ls 2 /boot
ftp get 2 /boot/firmware_1.bin /build/running.bin
ftp get 2 /boot/firmware_2.bin /build/previous.bin
```

- The previous image stays in the secondary slot until the next upload or `fwu abort`
  erases it.
- The files are read-only and use no LittleFS space. They contain the MCUboot header,
  payload and TLVs. The local mount is `/kfsw/boot`.
- A secondary-slot reader blocks upload, abort and swap requests until it closes.
- An incomplete or failed upload is unavailable. A readable image has passed structural
  checks. MCUboot checks its signature at boot.

## FTP upload

Place `zephyr.signed.bin` in the sending node's filesystem, then run:

```text
ftp put 2 /build/zephyr.signed.bin /firmware.bin 1234
```

- The last argument is the PIN of the receiving node. Leave it out only for a node from
  v1.2.5 or earlier, which accepts uploads from node 16.
- `/firmware.bin` is the reserved upload path (`CONFIG_KFSW_FTP_FIRMWARE_PATH`).
- Local paths are relative to `/kfsw/ftp` on the sending node. Linux host paths do not
  work here.

A complete upload passes a CRC32 check of the stored bytes and schedules a trial boot. Read
it back through `/boot/firmware_2.bin` before resetting the board. FTP uploads cannot
resume.

## Boot, check, confirm

Reboot into the candidate from the flight console.

```text
fwu status
reboot 1234
mcuboot
```

1. Check the running version with `csp ident 2`.
2. Check node health.
3. Read back the previous image.
4. Confirm the candidate with the PIN of the node.

```text
param set 2 boot_confirmed 1 1234
param get 2 boot_attempts
```

`boot_attempts` reads 0 once the confirmation is written. Above 0, the image is still on
trial and the next reset reverts it. On the board's own console, use `mcuboot confirm`.

To revert, reset without confirming.

| Case | Behavior |
| --- | --- |
| MCUboot needs the secondary image for trial rollback | Upload and abort requests return `busy` |
| Trailer unreadable | Erasure is blocked, including Golden replacement |
| TEST request cut short by a reset | The trailer magic is damaged. MCUboot ignores that image and the next upload erases it |
| TEST request succeeds but its readback fails | A reset may still install the trial. Keep the node powered, check the trailers and have the owning session cancel the request before resetting |

The service forgets session ownership at reset. Do not use the MCUboot
maintenance shell to change slots during an upload.

## CAN profile

1. Build the NUCLEO with the MCUboot, update and CAN profiles, plus FWU lite if wanted. See
   [tests/hil/fwu/README.md](https://github.com/dgonzalez97/k-fsw/blob/main/tests/hil/fwu/README.md)
   for the exact build and tests.
2. Set the host adapter and flight node to 500 kbit/s.
3. Send `build/<target>/app/zephyr/zephyr.signed.bin`, signed with the key of the installed
   bootloader.

The same commands work over the radio. Match the UART baud rate at each radio end. With
encryption, run `comms uhf connect` before uploading (@ref communications). Use separate keys
for firmware signatures and the radio.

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

**`fwu abort` erases the secondary slot, including any previous image kept there.** A failed
erase leaves the service in `failed`.

## FWU lite

Copy the signed image to the checkout root. Keep it out of Git.

```bash
cp /absolute/path/to/build/app/zephyr/zephyr.signed.bin ./firmware.bin
sha256sum ./firmware.bin
```

Send it from the ground node's console.

```text
fwu_lite send 2 /absolute/path/to/k-fsw/firmware.bin
fwu_lite status 2
fwu_lite validate 2
fwu_lite flash 2 1234
```

| Command | Effect |
| --- | --- |
| `send` | Reports receipt only. Does not validate, activate or reset the target |
| `validate` | Independently reads stored bytes and checks CRC32 and SHA-256, leaving `verified` |
| `flash` | Requires `verified` and the target's PIN, `CONFIG_KFSW_NODE_PIN`. Leaves `ready`. Repeating it returns the same outcome without scheduling or counting another update |
| `abort` | Erases the upload, from the owning sender |

Check `swap_scheduled` before a separate reset. `validate` does not authenticate the sender or
check the signature. MCUboot checks the signature at boot.

**PIN on older nodes.** Leave the PIN out for a node from v1.2.5 or earlier, its Golden image
included. It ignores a request with a PIN and the sender reports outcome-unknown. A newer
node refuses a request without one.

**Files.** Nodes built with `tools/k-ground` read absolute host paths outside `/kfsw/`
(`CONFIG_KFSW_FWU_LITE_HOST_FILES`). A hardware sending node reads its own filesystem.

**Links.** The CSP route selects CAN or UART/KISS. There is no automatic link switching.

**Resuming.** Restore the route and repeat the same `send`. The receiver must stay powered.
Accepted bytes are kept after a timeout. A changed image or another sender is refused. To
replace the image, run `fwu_lite abort <node>` from the original sender first.

**Progress.** Neither count means verified.

| Status field | Counts |
| --- | --- |
| `received` | Accepted bytes, including the live RAM buffer |
| `committed` | Bytes physically written |

Only the `failed` state can show more committed than received bytes. Retry abort in that case.

**After a receiver restart, begin a new upload.** Transfer progress is lost.

**Protocol.** Blocks have byte offsets and CRC32. Both ends must use the same block size, 160
bytes by default. RDP is optional and off by default. Older lite wire formats are
incompatible, so update the sender and receiver together.

### Hosted acceptance

These tests upload between two Linux nodes and compare the slot with the source bytes.
Without `KFSW_FWU_TEST_IMAGE` they create a temporary image.

```bash
KFSW_FWU_TEST_IMAGE="$PWD/firmware.bin" tests/k-ground-fwu-lite-smoke.sh --lossy --contacts
KFSW_FWU_TEST_IMAGE="$PWD/firmware.bin" tests/k-ground-fwu-ftp-smoke.sh --lossy
```

Set `KFSW_CSP_VERSION=1` to repeat with CSP v1. `--lossy` drops replies and `--contacts`
interrupts three contacts. These software checks provide no physical boot evidence.

## Returning from Golden over CAN<!-- {#firmware_golden_return} -->

Install a new application over CAN from a ground node. To restart the image the node already
has, see @ref fault_recovery.

Set the host CAN transmit queue to 1000 frames. With the default of 10, sends fail with
ENOBUFS and the upload stops.

```bash
sudo ip link set can0 txqueuelen 1000
```

1. Check which image the node runs:

   ```text
   log remote <node>
   ```

   The newest `@BOOT` line shows `image=golden`.

2. Upload `build/<target>/app/zephyr/zephyr.signed.bin`. The path is on the
   ground node's host and must be absolute. The ground node needs
   `CONFIG_KFSW_FWU_LITE_HOST_FILES`.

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

4. Schedule the swap. This does not reset the node.

   ```text
   fwu_lite flash <node> <pin>
   ```

   The output is `Node <node> activation accepted; swap scheduled: yes`, then
   `No reset requested; check target boot behavior before resetting`.

5. Reset the node. `<pin>` is the node PIN. The compiled default is `1234`.

   ```text
   csp reboot <node> <pin>
   ```

   The reply is `rebooting in 500 ms`. Allow about a minute. The watchdog reset takes about
   20 s and the MCUboot swap about 40 s.

   **Keep the bus quiet until the node answers again.** On the bench, housekeeping polls
   five times a second during the trial start used up the CSP buffers within about six
   seconds and the node panicked.

6. Wait for the application to start:

   ```text
   log remote <node>
   ```

   Repeat until the newest `@BOOT` line shows `image=application`. If it still shows
   `image=golden` after a minute, read the log for the cause and repeat from step 4. Do not
   go on to step 7.

7. Check the node's health as in Boot, check, confirm above. Then confirm the
   application with the PIN of the node.

   ```text
   param set <node> boot_confirmed 1 <pin>
   param get <node> boot_attempts
   ```

   The set command prints the stored value. `boot_attempts` reads 0 once the
   confirmation is written. `boot_confirmed` cannot be cleared once it is set.

**Without step 7, any reset restores the previous image.** The node then runs that image,
because activation refilled the boot attempts. Check it with step 1 and repeat from step 2.

Measured on a NUCLEO-L496ZG with CSP v1. Reboot and swap ran on 20 November 2026 with CAN at
1 Mbit/s. The upload ran on 21 November 2026 at 500 kbit/s with no block resent.

## Related

- @ref targets has the flash map and MCUboot configuration.
- `tests/hil/mcuboot/rollback.sh` has the bootloader revert and wrong-key tests.

## Boot budget and MCUboot

`boot_attempts_left` (table 32, `0x2b`) and `boot_attempts_max` (`0x3c`) are
read/write u8 parameters.

| Action | Effect |
| --- | --- |
| `golden attempts 3` or `param set boot_attempts_left 3` | Refills immediately in the platform boot store. `param save` is unnecessary |
| Set `boot_attempts_max` | Accepts 3, 5 or 10, default 3. Raising it never refills. Lowering it clamps |
| Stable healthy flight run | Refills after 600 s by default. While the ground watchdog is armed it also needs a ground feed in the same run. Golden never schedules this refill |
| FWU activation | Refills. A refill that cannot be stored is counted in `fwu_budget_refill_failed` (table 30, offset `0x3c`) and does not invalidate the activation |
| `golden_enter <pin>` (command ID 24), or shell `golden enter [node] <pin>` | Sets the budget to zero and schedules a commanded reboot. It does not copy an image or request a swap. MCUboot trial/revert precedence still applies |

Snapshots and defaults never overwrite the budget. Refill it before planned reboots.

`CONFIG_KFSW_MCUBOOT_HOOK` counts starts in MCUboot. `CONFIG_KFSW_BOOT_BUDGET` schedules the
stable flight refill. Linux does not count boots.

**L496 swap layout.** MCUboot completes swaps and reverts before selecting an image.

| Case | Result |
| --- | --- |
| Last attempt | Still runs |
| Zero, valid unconfirmed trial | Still runs, so MCUboot can revert it on the next reset |
| Zero otherwise | MCUboot validates Golden with its own hash/signature/TLV validator and populated swap geometry |
| Golden invalid, primary valid | Continues the primary |
| Both invalid | Panic, then the 30 s IWDG reset, with no store writes |
| Store I/O fault | Counting and writes are disabled for that boot |
| Store empty or without a valid budget | Uses the compiled maximum |

The complete Golden image must fit 192,512 bytes, and its reset vector must
point into its body in the Golden partition.

**F746.** MCUboot's firmware loader validates and selects A or Golden.

- Each launch of A consumes one attempt, and the last allowed attempt runs. Golden launches
  consume none.
- At zero, the hook requests Golden with `bootmode_set(BOOT_MODE_TYPE_BOOTLOADER)` and
  reboots.
- If Golden is invalid or the boot-mode request fails, a valid A still starts.
- Both images reserve `0x2004ff00..0x2004ffff` outside kernel SRAM for the boot-mode byte.
  Hardware retention across reset still needs bench acceptance.
- **This build does not arm a watchdog or detect a scheduler hang.**

**F746 ZMS store.** IDs are `0x10000` for budget and `0x10002` for entry evidence. Logical
disk sectors use IDs 1 through 48. Garbage collection can discard older history. ZMS CRC/I/O
failures grant no attempts.

Table 32 holds read-only evidence.

| Parameter | Offset | Meaning |
| --- | --- | --- |
| `boot_golden_reason` | `0x3f` (PROVISIONAL) | 0 no classified reason, 1 budget, 2 primary invalid (swap hook), 255 unavailable |
| `boot_golden_entries` | `0xb0` (PROVISIONAL) | PRIMARY to GOLDEN transitions, saturating at 65535; 65535 also unavailable |

On the F746, button entry and an invalid A both give reason 0 when the budget is nonzero.
Repeated Golden starts leave the count unchanged.

**L496 NVS store.** The boot budget uses the newest valid record under ID 1. ID 3 stores `G`,
version 2, last image, reason, little-endian u16 entries and CRC32. The two 2 KiB NVS pages
are at `0xef000..0xeffff`. No mount error formats them. NVS ID 2 and `boot_golden_blocked` at
offset `0x3e` are reserved.

**Provisioning.** Build Golden with `nucleo-golden.overlay` and **provision it before the new
bootloader**. An older image linked for slot0 fails the vector check.

Run the software checks.

```sh
./k-fsw/tests/boot-budget-smoke.sh
./k-fsw/tools/ci/golden.py --board nucleo_l496zg
```

The smoke test checks three primary starts, the Golden latch, the refill exit and interrupted
entry writes. It does not execute MCUboot or test physical links.

### Boot and recovery bench tests

**The full sequence has not run on hardware.** @ref project_status lists the L496 results so
far. These tests corrupt and rewrite flash, so use a dedicated bench session.

**Setup.** Use the bench `.env` identities, ST-Link, console by-id, CAN at 500 kbit/s and KISS
UART. Golden routes are `3 CAN,17 CAN,16 KISS,0/0 KISS`.

**Record.** Save repository SHAs and diffs, hook configuration, image sizes, both budget
parameters, reason and entries. In flight and Golden, save routes, CAN/KISS counters and pings
in both directions.

| Test | Action | Expect |
| --- | --- | --- |
| G3 | `tests/hil/golden-hang-smoke.sh confirmed`. The confirmed image spins in PRE_KERNEL_1, before the old budget init | After N+1 watchdog resets, `@BOOT ... image=golden`, reason 1. Slot0 dumps after the completed swap and after recovery are identical |
| G6 | `tests/hil/golden-slot0-smoke.sh` flips one byte at `0x08010400` | Golden on the next reset, reason 2. Only that byte differs in the full slot0 dump |
| G6b | Corrupt Golden too | ~30 s resets. Two budget dumps are identical |
| Latch | Reset Golden and expire its ground watchdog | Golden again and the same transition count |
| Exit | Refill `boot_attempts_left` to 3 and reboot | The retained flight image with 2 left, unless invalid |
| FWU from Golden | Upload through FWU lite, activate, reboot into the new trial and confirm it from the flight image. Repeat interrupted CAN uploads | Each primary boot after a cut spends exactly one attempt |
