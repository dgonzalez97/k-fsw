# Project status {#project_status}

Linux and NUCLEO-L496ZG are the reference targets. FRDM-K64F is shell-only
until tag 2.0. Pico W builds the core services; the only run on the board
is USB shell bring-up.

## Recorded status

Bench results apply to the recorded image and configuration. Procedures live
under `tests/hil/`; use @ref testing to find the relevant fixture.

| Area | Recorded coverage | Limits |
| --- | --- | --- |
| CAN | `e21233f`: NUCLEO ping with `rtt_ms=50`, identity, and remote parameters, 1743 frames with no bus errors | External transceiver and termination required; the board has no transceiver |
| Holybro | Bidirectional CSP, remote parameters, file round trips | No RF range or endurance qualification |
| Radio encryption | Native peers: AES-256-GCM, key changes, plaintext refusal, replay rejection | Encrypted Holybro acceptance pending |
| Firmware update | `db64963`: radio upload, boot, and confirmation | Signature checked by MCUboot |
| Recovery image | `bc6bf7c`: installed on command over the console, selected in place at the golden address by the boot hook, and reachable over CAN with the recovery parameter set | The automatic path needs an image that boots unconfirmed repeatedly, which a working revert prevents, so it is unproven on the bench |
| CAN firmware update | `e21233f`: FTP and FWU lite uploads, both slot readbacks, a trial reverted without confirmation, then confirmed and rebooted | NUCLEO at 500 kbit/s; the acceptance leaves the board on the candidate, so the baseline is reinstalled between runs |
| Housekeeping | `54ac87f`: collection, radio retrieval, and Yamcs archive | Measurements cover one report and bench |
| Watchdog and health | Reset after starving the watchdog; runs with healthy and overdue components | STM32 watchdog cannot be disarmed once started |
| Persistence | Parameter snapshots preserved across MCUboot swaps | Configuration migration needs release-specific checks |
| Reset diagnostics | `e21233f`: the note says the reset was commanded and carries the previous uptime, the restart is counted, and the retained log ring continues its numbering with records from before the reset still readable | A power cycle clears RAM, so nothing is retained across one |
| Procedures | `e21233f` on the hosted target: `on-error` continue and stop, the `if-event` skip guard, `wait`, `stop` cancelling a wait, a missing procedure refused, and the line counters | Not yet run on a board |
| Button and LEDs | Debounce, press counts, and observed LED operation | Optional profile |
| FRDM-K64F | Boot and shell commands | Services disabled in the bring-up profile until tag 2.0 |
| Pico W | USB shell bring-up on the board | The image builds core services; service HIL has not been run |

## Flash and RAM budget

Measured on `nucleo_l496zg`, the reference MCU composition, with
`size -A build/nucleo_l496zg/zephyr/zephyr.elf` for the sections and
`readelf -lW` for what is actually loaded. Record these again after any change
that is meant to move them.

| Section | Bytes |
| --- | --- |
| `text` | 200,268 |
| `rodata` | 79,712 |
| `datas` | 2,282 |
| `bss` | 83,212 |
| `noinit` | 157,688 |

`size -A` on `build/nucleo_l496zg/zephyr/zephyr.elf`, 15 December 2026.
`k-fsw` was `9a184cd`. The Zephyr tree also had uncommitted edits in
`subsys/kvss/zms/zms.c` and `subsys/shell/shell.c`, so this is not a clean
upstream build. `readelf -lW` loads 284,176 bytes of the 983,040-byte flash
region, 28.9 per cent, and 244,216 bytes of RAM (`0xce8` + `0x3ad10`).
That RAM figure is 74.5 per cent of the 327,680-byte part total, and 93.2 per
cent of the 256 KiB region that ends at `__kernel_ram_end` (`0x20040000`).
`_image_ram_end` is `0x2003b9f8`, so 17,928 bytes (`0x4608`) remain there.
The link map names a second region at `0x10000000` (64 KiB) and places nothing
in that output section. The board overlay still puts a 32 KiB ram disk
(`/kfsw/tmp`, formatted at every boot) in that region at runtime, and neither
percentage includes it. Do not read 74.5 per cent as spare room for a payload
task.

The previous table, commit `716e8b5`, was `text` 183,908, `rodata`
73,196, flash 264,572 bytes (26.9 per cent) and RAM 236,308 bytes (72.1 per
cent). The figure is the plain image; a signed image under MCUboot is measured
against its slot instead, which is a different denominator and a different
number.

The September size work took `text` down to 138,628 bytes. Composing the
diagnostics layer, meaning last words, the retained log ring, the hardware
watchdog and health, spent 8,860 of that back. This image is 61,640 bytes of
`text` above that September figure.

Levers, each measured on its own against the `716e8b5` image, not repeated
on the 15 December elf:

| Lever | Bytes of `text` | State |
| --- | --- | --- |
| Format the UTC clock directly instead of through `strftime` | 6,528 | taken |
| `CONFIG_KFSW_PARAM_FLOAT=n`, which drops float `printf` and the shell's own conversions | 6,688 | taken on both reference profiles; a table that declares a float is refused while it is off |
| `CONFIG_ASSERT_VERBOSE=n` | 7,748 | available; kept on while bench work is ahead, because it drops the file and line behind every assertion |
| `CONFIG_LTO=y` | not measurable | unavailable: it needs `ISR_TABLES_LOCAL_DECLARATION`, which conflicts with shared interrupts in this composition |
| Log identifiers instead of format strings | 4,160 | design change; also reduces downlink bytes now that logs are read remotely |

## Current limits

- `@READY` marks completed startup. `@SERVICES` reports startup failures;
  runtime liveness is handled by health monitoring.
- Routes are fixed once the CSP router starts. There is no automatic failover.
- Optional radio encryption authenticates packets and rejects wire replays.
  Other links need their own access policy. Legacy commands can run twice if
  resent. A request sent with `--retry` suppresses duplicates within one
  invocation; starting it again is a new operation.
- The ordinary event ring and retained reset notes are held in RAM. The
  optional persistent journal stores boot reports and selected important
  events; queued records can be lost on power failure. Native restart and
  storage-fault tests cover it; physical power-cut qualification is pending.
- HK skips elapsed schedule slots after a slow collection. Remote reads have
  a shared budget; local callbacks and drivers need their own time bounds.
- A 120-second loaded CAN run measured a 107.124 ms maximum HK collection
  and 127 us maximum router wake-to-run delay. PARAM and temperature workers
  left 2,208 and 1,184 stack bytes unused. These are observed maxima for
  `fwu-can-probes`, with radio encryption disabled.
- The longer soak stopped after a console command was misread. The revised
  fixture keeps console writes outside flash traffic; its full rerun and
  interrupted-update cases are still to be run.
