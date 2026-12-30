# Project status {#project_status}

Linux and NUCLEO-L496ZG are the reference targets. NUCLEO-F746ZG builds as a
second CSP node. FRDM-K64F runs a shell only. Pico W builds with the core
services, which have not been run on the board.

## Recorded status

Bench results apply to the recorded image and configuration. Procedures live
under `tests/hil/`; use @ref testing to find the relevant fixture.

| Area | Recorded coverage | Limits |
| --- | --- | --- |
| CAN | `e21233f`: NUCLEO ping with `rtt_ms=50`, identity, and remote parameters, 1743 frames with no bus errors | External transceiver and termination required; the board has no transceiver |
| Holybro | Bidirectional CSP, remote parameters, file round trips | No RF range or endurance qualification |
| Radio encryption | Native peers: AES-256-GCM, key changes, plaintext refusal, replay rejection | Encrypted Holybro acceptance pending |
| Firmware update | `db64963`: radio upload, boot, and confirmation | Signature checked by MCUboot |
| Recovery image | `bc6bf7c`, with the earlier mechanism that copied Golden into a slot: installed on command over the console, swapped in by the bootloader, and reachable over CAN with the recovery parameter set | The automatic path needs an image that boots unconfirmed repeatedly, which a working revert prevents, so it is unproven on the bench. MCUboot now runs Golden in place; HIL for that is NOT RUN |
| CAN firmware update | `e21233f`: FTP and FWU lite uploads, both slot readbacks, a trial reverted without confirmation, then confirmed and rebooted | NUCLEO at 500 kbit/s; the acceptance leaves the board on the candidate, so the baseline is reinstalled between runs |
| Housekeeping | `54ac87f`: collection, radio retrieval, and Yamcs archive | Measurements cover one report and bench |
| Watchdog and health | Reset after starving the watchdog; runs with healthy and overdue components | STM32 watchdog cannot be disarmed once started |
| Persistence | Parameter snapshots preserved across MCUboot swaps | Configuration migration needs release-specific checks |
| Reset diagnostics | `e21233f`: the note says the reset was commanded and carries the previous uptime, the restart is counted, and the retained log ring continues its numbering with records from before the reset still readable | A power cycle clears RAM, so nothing is retained across one |
| Procedures | `e21233f` on the hosted target: `on-error` continue and stop, the `if-event` skip guard, `wait`, `stop` cancelling a wait, a missing procedure refused, and the line counters | Not yet run on a board |
| Button and LEDs | Debounce, press counts, and observed LED operation | Optional profile |
| FRDM-K64F / Pico W | Boot and shell commands | Recorded with services disabled. Pico W has since gained the core services; HIL for them is NOT RUN |

## Flash and RAM budget

Measured on `nucleo_l496zg`, the reference MCU composition, with
`size -A build/nucleo_l496zg/zephyr/zephyr.elf` for the sections and
`readelf -lW` for what is actually loaded. Record these again after any change
that is meant to move them.

| Section | Bytes |
| --- | --- |
| `text` | 203,332 |
| `rodata` | 80,780 |
| `datas` | 2,273 |
| `bss` | 83,701 |
| `noinit` | 131,344 |

That is 291,608 bytes of the 983,040-byte flash region, 29.7 per cent, and
218,384 bytes of the 262,144-byte main RAM region, 83.3 per cent. SRAM2, the
other 64 KiB, holds the RAM volume and the reset note. Measured on `75fd3b9`.
The `716e8b5` image used 264,572 bytes of flash and 236,308 bytes of RAM.
The figure is the plain image; a signed image under MCUboot is measured against
its slot instead, which is a different denominator and a different number.

The September size work took `text` down to 138,628 bytes. Composing the
diagnostics layer, meaning last words, the retained log ring, the hardware
watchdog and health, spent 8,860 of that back. Everything added since has spent
the rest: `text` is 64,704 bytes above that September figure.

Levers, each measured on its own against the `716e8b5` image:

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
- Routes are fixed once the CSP router starts; a saved route table applies at
  the next boot. There is no automatic failover.
- Optional radio encryption authenticates packets and rejects wire replays.
  On other links the node PIN and the ingress allowlists guard the protected
  actions, and neither authenticates the sender. Legacy commands can run twice if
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
