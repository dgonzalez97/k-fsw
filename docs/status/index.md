# Project status<!-- {#project_status} -->

## Scope for 2.0

| Configuration | Use |
| --- | --- |
| Linux simulation (reference) | Repeatable protocol, command and recovery tests |
| NUCLEO-L496ZG (reference) | Timing under load, stack margins, flash behaviour and physical links |
| F746, Pico W, FRDM-K64F | Existing configurations remain available. Further development is deferred until after 2.0. |

Radio enhancements are also deferred until after 2.0.

To check a new CubeSat integration, follow these steps.

1. Record the application and module revisions, board, enabled profiles and
   connected equipment.
2. Run `version`, `status`, `resmon show` and `resmon threads` on the local
   console.
3. Run them again under the mission workload and compare. Stack watermarks
   apply only to the workload that was running.
4. Check each link in both directions and with a disconnected peer.

## Recorded status

Results apply to the recorded image and configuration. Procedures are under
`tests/hil/`. See @ref testing for fixtures.

| Area | Recorded coverage | Limits |
| --- | --- | --- |
| CAN | `e21233f`: NUCLEO ping with `rtt_ms=50`, identity, and remote parameters, 1743 frames with no bus errors | External transceiver and termination required; the board has no transceiver |
| Holybro | Bidirectional CSP, remote parameters, file round trips | No RF range or endurance qualification |
| Radio encryption | Native peers: AES-256-GCM, key changes, plaintext refusal, replay rejection | Encrypted Holybro acceptance pending |
| Firmware update | `db64963`: radio upload, boot, and confirmation | Signature checked by MCUboot |
| Recovery image | A previous Golden image booted in place when the startup budget was exhausted. See the L496 check below. | Interrupted swaps, forced hangs and invalid-slot recovery still need separate tests. |
| CAN firmware update | `e21233f`: FTP and FWU lite uploads, both slot readbacks, a trial reverted without confirmation, then confirmed and rebooted | NUCLEO at 500 kbit/s; the acceptance leaves the board on the candidate, so the baseline is reinstalled between runs |
| Housekeeping | `54ac87f`: collection, radio retrieval, and Yamcs archive | Measurements cover one report and bench |
| Watchdog and health | Reset after starving the watchdog; runs with healthy and overdue components | STM32 watchdog cannot be disarmed once started |
| Persistence | Parameter snapshots preserved across MCUboot swaps | Configuration migration needs release-specific checks |
| Reset diagnostics | `e21233f`: the note says the reset was commanded and carries the previous uptime, the restart is counted, and the retained log ring continues its numbering with records from before the reset still readable | A power cycle clears RAM, so nothing is retained across one |
| Procedures | `e21233f` on the hosted target: `on-error` continue and stop, the `if-event` skip guard, `wait`, `stop` cancelling a wait, a missing procedure refused, and the line counters | Not yet run on a board |
| Button and LEDs | Debounce, press counts, and observed LED operation | Optional profile |
| FRDM-K64F / Pico W | Boot and shell commands | Recorded with services disabled. Pico W has since gained the core services; HIL for them is NOT RUN |

### L496 CAN and recovery check

Run on the NUCLEO-L496ZG on 31 December 2026.

| Image | Build |
| --- | --- |
| Signed application, the only image programmed through the probe | `a7290df7`, Zephyr 4.4.3, with MCUboot, FTP, FWU lite and CAN |
| Existing bootloader | Zephyr 4.4.0 |
| Existing Golden | Zephyr 4.4.0, modified build of `0c0b9a0`. This does not qualify a new Golden build. |

1. The loader reported zero attempts left, reason 1, and selected Golden at
   offset `0xc0000`.
2. From ground node 17, the operator read the reason and limit over CAN.
3. The operator restored `boot_attempts_left` from 0 to 3, read it back and
   reset the board.
4. Node 2 reported the expected application revision, a confirmed image, no
   pending swap and zero health faults.

| Check | Observation |
| --- | --- |
| CSP ping and identity in both directions at 500 kbit/s | 14.100 ms from ground and 15.388 ms from flight in one exchange |
| Separate ground smoke test | 12.000 ms, identity and two parameter reads. The adapter reported zero transmit and receive errors before and after the test. |
| Stack watermark after traffic | All 21 threads measured. The smallest margin was 224 of 512 bytes on `csp_rx_CAN`, above the 128-byte test floor. |

Worst-case latency and a trial swap over CAN were not tested.

## Flash and RAM budget

To measure a build, run `./k-fsw/tools/ci/footprint.sh` from the workspace root.
Compare signed images with the size of their slot.

This linker report is from a previous `nucleo_l496zg` build on Zephyr 4.4.3.

| Region | Used bytes | Region bytes |
| --- | --- | --- |
| Flash | 290,412 | 983,040 |
| Main RAM | 216,272 | 262,144 |

SRAM2 holds a separate RAM volume and reset note.

| Section | Bytes |
| --- | --- |
| `text` | 206,636 |
| `rodata` | 76,328 |
| `datas` | 2,207 |
| `bss` | 79,557 |
| `noinit` | 133,456 |

Reproduce the section breakdown with
`size -A build/nucleo_l496zg/zephyr/zephyr.elf`. The region totals also include
alignment and other sections.

The same configuration at `c87075f` used 220,624 bytes of main RAM, 4,352 more.
Shared scratch space and in-queue UART frame encoding made the difference. Flash
use rose by 960 bytes, including the thread diagnostics.

These flash savings were measured separately against the `716e8b5` image and can
overlap.

| Change | Bytes saved in `text` | Use in K-FSW |
| --- | --- | --- |
| Format UTC directly without `strftime` | 6,528 | Enabled |
| `CONFIG_KFSW_PARAM_FLOAT=n` removes floating-point formatting and shell conversions | 6,688 | Both reference profiles reject parameter tables that declare a float. |
| `CONFIG_ASSERT_NO_COND_INFO=y` omits the assertion condition but keeps the file and line | 8,092 in flight | Enabled on MCUboot images. The OBC flight image with CAN and firmware updates went from 98.93% to 96.66% of its slot. |
| `CONFIG_ASSERT_VERBOSE=n` | 7,748 | Verbose assertions remain enabled so bench logs include the file and line. |
| `CONFIG_LTO=y` | Unmeasured | Requires `ISR_TABLES_LOCAL_DECLARATION`, which conflicts with shared interrupts in this build. |
| Log identifiers instead of format strings | 4,160 | Requires a change to the log format. It would also reduce downlink traffic. |

## Current limits

| Area | Limit |
| --- | --- |
| Startup | `@READY` marks completed startup. `@SERVICES` reports startup failures. Health monitoring covers runtime liveness. |
| Routes | Fixed once the CSP router starts. A saved route table applies at the next boot. There is no automatic failover. |
| Authentication | Optional radio encryption authenticates packets and rejects wire replays. On other links the node PIN guards the protected actions. It travels in clear and does not authenticate the sender. |
| Repeated commands | Legacy commands can run twice if resent. `--retry` suppresses duplicates within one invocation. Starting it again is a new operation. |
| Event storage | The ordinary event ring and retained reset notes are held in RAM. The optional persistent journal stores boot reports and selected important events. Queued records can be lost on power failure. |
| Journal evidence | Native restart and storage-fault tests cover the persistent journal. Physical power-cut qualification is pending. |
| HK timing | HK skips elapsed schedule slots after a slow collection. Remote reads have a shared budget. Local callbacks and drivers need their own time bounds. |
| Longer soak | Stopped after a console command was misread. The revised fixture keeps console writes outside flash traffic. Its full rerun and interrupted-update cases are NOT RUN. |

These values come from a 120-second loaded CAN run of `fwu-can-probes` with radio
encryption disabled.

| Measurement | Value |
| --- | --- |
| Maximum HK collection | 107.124 ms |
| Maximum router wake-to-run delay | 127 us |
| PARAM worker unused stack | 2,208 bytes |
| Temperature worker unused stack | 1,184 bytes |
