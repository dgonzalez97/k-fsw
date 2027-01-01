# Project status<!-- {#project_status} -->

## Scope for 2.0

Linux simulation and the NUCLEO-L496ZG are the reference configurations.
Use Linux for repeatable protocol, command and recovery tests. Use the
L496 to verify timing under load, stack margins, flash behaviour and the
physical links. Radio enhancements and further development of the F746,
Pico W and FRDM-K64F targets are deferred until after 2.0. Their existing
configurations remain available.

For a new CubeSat integration, record the application and module revisions,
board, enabled profiles and the connected equipment. On the local console,
check `version`, `status`, `resmon show` and `resmon threads`. Capture a second
snapshot while the workload runs. Check each link in both directions and
verify the response to a disconnected peer before relying on it. A stack
watermark describes the observed workload. It cannot establish a worst-case
execution time or a safe stack size for another mission.

## Recorded status

Bench results apply to the recorded image and configuration. Procedures live
under `tests/hil/`; use @ref testing to find the relevant fixture.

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

On 31 December 2026 the NUCLEO-L496ZG ran signed application
`a7290df7` on Zephyr 4.4.3 with MCUboot, FTP, FWU lite and CAN enabled.
Only the primary application was programmed through the probe. The existing
bootloader and Golden image used Zephyr 4.4.0. Golden identified itself as
a modified build of `0c0b9a0`, so this does not qualify a new Golden build.

The loader reported zero attempts left, reason 1, and selected Golden
at offset `0xc0000`. From ground node 17, the operator read the reason and
limit over CAN, restored `boot_attempts_left` from 0 to 3, read it back
and reset the board. Node 2 reported the expected application revision,
a confirmed image, no pending swap, and zero health faults.

| Check | Observation |
| --- | --- |
| CSP ping and identity in both directions at 500 kbit/s | 14.100 ms from ground and 15.388 ms from flight in one exchange |
| Separate ground smoke test | 12.000 ms, identity and two parameter reads. The adapter reported zero transmit and receive errors before and after the test. |
| Stack watermark after traffic | All 21 threads measured. The smallest margin was 224 of 512 bytes on `csp_rx_CAN`, above the 128-byte test floor. |

These observations cover exit from recovery and a short CAN exchange.
They do not measure worst-case latency or exercise a trial swap over CAN.

## Flash and RAM budget

In a previous `nucleo_l496zg` build on Zephyr 4.4.3, the linker reported
290,412 bytes in the 983,040-byte flash region and 216,272 bytes in the
262,144-byte main RAM region. SRAM2 holds a separate RAM volume and reset
note. Compare signed images with the size of their slot. To measure your
build, run `./k-fsw/tools/ci/footprint.sh` from the workspace root.

| Section | Bytes |
| --- | --- |
| `text` | 206,636 |
| `rodata` | 76,328 |
| `datas` | 2,207 |
| `bss` | 79,557 |
| `noinit` | 133,456 |

Reproduce the section breakdown with
`size -A build/nucleo_l496zg/zephyr/zephyr.elf`. Use the linker's region
totals to include alignment and sections outside this table. The same
configuration at `c87075f` used 220,624 bytes of main RAM. Sharing scratch
space between mutually exclusive operations and encoding UART frames in
the queue saved 4,352 bytes after alignment. Thread stack sizes and queue
depths are unchanged. Flash use rose by 960 bytes including the thread
diagnostics.

The table shows how much flash each change saved when measured separately
against the `716e8b5` image. The savings can overlap.

| Change | Bytes saved in `text` | Use in K-FSW |
| --- | --- | --- |
| Format UTC directly without `strftime` | 6,528 | Enabled |
| `CONFIG_KFSW_PARAM_FLOAT=n` removes floating-point formatting and shell conversions | 6,688 | Both reference profiles reject parameter tables that declare a float. |
| `CONFIG_ASSERT_NO_COND_INFO=y` omits the assertion condition but keeps the file and line | 8,092 in flight | Enabled on MCUboot images. The OBC flight image with CAN and firmware updates went from 98.93% to 96.66% of its slot. |
| `CONFIG_ASSERT_VERBOSE=n` | 7,748 | Verbose assertions remain enabled so bench logs include the file and line. |
| `CONFIG_LTO=y` | Unmeasured | Requires `ISR_TABLES_LOCAL_DECLARATION`, which conflicts with shared interrupts in this build. |
| Log identifiers instead of format strings | 4,160 | Requires a change to the log format. It would also reduce downlink traffic. |

## Current limits

- `@READY` marks completed startup. `@SERVICES` reports startup failures;
  runtime liveness is handled by health monitoring.
- Routes are fixed once the CSP router starts; a saved route table applies at
  the next boot. There is no automatic failover.
- Optional radio encryption authenticates packets and rejects wire replays.
  On other links the node PIN guards the protected actions. It travels in clear
  and does not authenticate the sender. Legacy commands can run twice if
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
