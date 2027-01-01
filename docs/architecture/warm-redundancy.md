# Peer link and warm redundancy {#warm_redundancy}

[TOC]

Design proposal, 2026-11-30. The shipped node does not elect an active core.
Use the existing CSP/KISS transport on UART4 for the SoM D peer link. B224
now has a pure cooperative role policy and fixed A/B software fixtures; see
@ref warm_roles_tests.
Physical memory handoff and low-power operation are not implemented.
HIL: NOT RUN.

## What exists

`kfsw-comms/src/uart.c` already creates independently named KISS interfaces
from a `kfsw,csp-kiss-uarts` devicetree container. Each has its own receive
context and counters. CSP routes choose the link. B223 removes a configured
UART neighbour, not the transport or node-to-node communication.
`comms uart test [interface]` exchanges one private KISS frame and does not use a CSP route.
`kfsw-comms/src/can.c` provides the other existing CSP transport.

The role policy is opt-in and absent from the normal application. Health
checks local software progress;
it neither elects an active core nor proves another core stopped executing.
`kfsw-platform/src/watchdog.c` configures a zero lower window and feeds at
one third of the timeout. It cannot be used unchanged for the external
window watchdog.

The supplied SoM D hardware design has two powered STM32L496VG devices:
UART4 PC10 TX crosses to peer PC11 RX through 1 kOhm; PE2 crosses to peer
PE3/EXTI3 for wake/heartbeat. B alone drives ACTIVE_CORE using PC2, while
both PE1 inputs sense it. Low selects A; high selects B. The reset gate on
B's drive releases memory to A on B reset. PE4/PE5 report peer/own load-switch
faults, not CPU progress. These are design inputs, not observed board results.

## Link choice

The rates below are peripheral limits or proposed settings, not measured
payload throughput. The Stop capabilities are from ST DS11585 rev 20,
tables 4, 5 and 11, and sections 3.31, 3.33 and 3.36 [1]. Driver and board
acceptance remain separate.

| Link | Wake from Stop | Rate | Dead/reset peer and isolation | K-FSW reuse |
| --- | --- | --- | --- | --- |
| UART4, KISS/CSP | UART4 supports Stop 0/1 wake, not Stop 2. Use PE3 wake and an awake acknowledgement before data. | Start at 115200 baud, 8N1: 11520 byte/s before framing. | Dedicated link confines a stuck TX to the peer receiver. A lost packet times out. Series resistors do not establish powered-off isolation. | Existing multi-UART KISS, route table, ping and service APIs. Add board wiring, wake and policy only. |
| SPI | Wake the target by GPIO before clocks; do not depend on SPI reception in Stop. | Peripheral ceiling 40 Mbit/s; board rate unknown. | Fixed controller/target roles, NSS, data-ready and bounded transfers needed. If the fixed controller dies, the target cannot initiate clocks. Swapping roles adds contention risk. | No K-FSW CSP/SPI adapter or target protocol. SPI1 already owns shared memory; SPI2 goes to the edge. |
| I2C | I2C1/2 address match supports Stop 0/1; Stop 2 requires I2C3. | Peripheral ceiling 1 Mbit/s; shared SYS bus budget is 100 kHz. | A stuck SDA/SCL can block both cores and shared devices. Recovery and powered-off isolation need design. | Zephyr device drivers exist, but no K-FSW CSP/I2C peer adapter. Shared sensor/EEPROM access is an additional ownership problem. |
| CAN1/2, CSP | Do not infer MCU Stop wake from CAN controller sleep wake. Use PE3, then restore controller/transceiver readiness. | Classic CAN ceiling 1 Mbit/s; existing NUCLEO profile uses 500 kbit/s. | Arbitration tolerates simultaneous senders; a dominant fault or shared-bus failure can affect other nodes. Bus-off does not fence a CPU. | Existing CSP/CAN transport binds one chosen controller. Simultaneous CAN1/2 needs comms work and board validation. |

The pinned libcsp already has `csp_if_i2c` driver hooks. An I2C option would
reuse those in `kfsw-comms`, but still needs a Zephyr transfer/target backend,
physical addressing and bus recovery. It is not a configured peer link today.

The UART byte rate is calculated as 115200 / 10. KISS escaping, CRCs, CSP
headers and wake handshakes reduce it. No state-replication bandwidth target
has been supplied. A dedicated UART avoids adding a transport and avoids
making peer supervision depend on the shared spacecraft CAN bus. Keep CAN
available for explicit diagnostics; do not silently reroute a timed-out peer
heartbeat. GPIO pulses alone never grant authority.

UART4 AF8 on PC10/PC11 is verified in the workspace's LQFP-100 file
`modules/hal/stm32/dts/st/l4/stm32l496v(e-g)tx-pinctrl.dtsi`, nodes
`uart4_tx_pc10` and `uart4_rx_pc11`. Retain these pins. No alternate-pin
proposal or OBC hardware edit is needed. SPI3 would also conflict with the
current UART4/SD pin allocation on PC10/PC11/PC12; it offers no drop-in gain.

Published examples support separating communication from fault authority.
BIRDS connects its PICs over UART and uses a separate Reset PIC to supervise
responses [3]. Surrey's DualPi uses redundant compute modules plus an MSP430
monitor [4]. S4 describes warm-backup processors, bus isolation during recovery
and multiple watchdog levels [5]. These are examples of design choices, not
evidence that SoM D implements their fault containment.

## Proposed roles and handoff

Keep both supplies enabled. A stable per-core identity must select the build
or board configuration; ACTIVE_CORE is an ownership input, not an identity.
Use distinct CSP node addresses on both cores. The NUCLEO fixture uses 2
locally and routes node 3 through `PEER`; these are test addresses, not a
mission allocation. Internal and external KISS links must remain separate
from the console. Boot initially uses internal memory and low clocks on both
cores, before any shared storage mount or application output.

| State | Entry and allowed actions | Exit condition |
| --- | --- | --- |
| Safe boot | Keep shared SPI/CS and controlled outputs inactive. Establish identity, sample selection and overrides, start watchdog supervision and the peer link. | A fresh boot handshake agrees on the selected owner and the peer's low-power state. Otherwise stay safe. |
| Standby | Low-power supervision, wake acknowledgement, local health and watchdog service. No shared NOR/FRAM access or mission output. | Valid cooperative handoff; a missing heartbeat enters suspect. |
| Active | Selection readback matches this core, memory recovery completed, peer release acknowledged; enable workload and owned outputs. | Handoff request or lost ownership. Lost ownership immediately inhibits further work and enters safe state. |
| Quiescing | Stop new shared-storage clients, drain outstanding work, finish NOR operations, deassert both CS and disable SPI driving. Enter low clocks before releasing the high-power token. | Send release for the current handoff generation. Any failure leaves the new core ungranted. |
| Suspect / safe | Record reason, ages, selection mismatch and fault flags. Continue healthy local supervision. No automatic promotion on timeout. | Fresh handshake and recovery, or a later approved fault policy with an independently verified fence. |

For a healthy transfer, B serializes one handoff: the old owner quiesces and
reports release; B changes PC2 only after release; both read PE1; the new
owner verifies selection and recovers storage before acknowledging activation.
A switching failure grants nobody. U11/U12 do not switch all memory lines
atomically. If a deadline expires, do not roll selection back while the new
owner may be writing. Remain safe and reconcile the actual owner first.

Peer messages need version, core identity, boot/session identity, handoff
generation, sequence, role, selection sense and health status. Use fixed-width
fields with explicit encoding, bounded queues and deadlines. Bind release and
grant to both current sessions; stale, duplicate or reordered messages never
repeat a switch. A reboot invalidates outstanding grants. Session identity
across power loss and the authorised command ingress remain design decisions;
do not invent a shared-memory counter accessible to standby.

Proposed heartbeat interval is 250 ms, with suspicion after 1000 ms without
fresh progress. These are simulation inputs awaiting a measured wake/load
budget, not accepted flight timing. A valid CSP message must advance sequence
and report the supervised workload's progress; a timer interrupt toggling PE2
does not establish health. Arm wake before sleep, request wake, receive an
awake acknowledgement, then transmit KISS data. Bound retries; a lost wake
acknowledgement inhibits transmission and promotion. Test both directions and
EXTI3 conflicts. PE3 cannot be treated as a Standby/Shutdown wake pin.

Timeout cannot distinguish a failed core from a partition. In particular,
B selecting itself cannot stop A executing or driving external ports.
B reset while active can switch memory to a still-running A mid-write.
Failing back to A does not prove B stopped its high-power workload. Therefore
autonomous takeover is blocked on D-025's failure policy. Retain the owner's
firmware-only warm policy; no new hardware interlock is authorised here.
Carrier force-A/force-B overrides and static external-port selectors must be
detected or declared by the operator. Memory selection moves neither UART
ports nor mission I/O. A failover claim must name which ports actually move.

## Low power and watchdogs

Start with supervised low-power run/sleep. Stop is a later board integration:
RTC/LPTIM wake, elapsed-time accounting, EXTI3 and UART clock restoration need
proof before enabling it. Every wake stays at low clocks unless activation
has completed. The present application startup mounts storage before any
role gate; a standby build must gate that path and early recovery hooks too.

TPS3430 with CWD unconnected and SET0=SET1=1 has a nominal 800–1600 ms
window. Use the tolerance-safe bounds, 920–1360 ms [2]. A proposed WDI falling
edge schedule is 1100 ms with at most 100 ms total interval error, including
clock drift, wake and scheduling. That gives 1000–1200 ms, inside those
bounds. This is an unmeasured budget requiring D-010 approval. Early wake or
traffic must never feed early. Schedule from the last actual feed; do not
send catch-up pulses. Bootloader, Golden, FWU and normal firmware must all
meet the initial pulse deadline and preserve the window across handovers.

Health must gate each core's watchdog independently. A dead peer must not
cause the healthy standby to stop feeding and reset both cores. A local
health failure stops its own service deliberately. A free-running PWM feed
would conceal a hung workload. Indefinite Stop violates the watchdog policy;
the current 8 s internal IWDG setup does not service the external PE0 input.

## Software checks and later work

The bounded implementation reuses transport code. `tests/multi-kiss-smoke.sh`
checks bidirectional traffic, exact routes, independent counters, one absent
peer's timeout, continued traffic on the other UART, and recovery after peer
restart. Run a fresh build, separately for CSP 2 and CSP 1:

```bash
KFSW_OUTPUT_ROOT=/tmp/kfsw-peer tests/build-multi-kiss.sh
KFSW_OUTPUT_ROOT=/tmp/kfsw-peer tests/multi-kiss-smoke.sh
KFSW_OUTPUT_ROOT=/tmp/kfsw-peer KFSW_CSP_VERSION=1 tests/build-multi-kiss.sh
KFSW_OUTPUT_ROOT=/tmp/kfsw-peer KFSW_CSP_VERSION=1 tests/multi-kiss-smoke.sh
```

Build the interrupt backend with both physical UART peripherals from `k-fsw/`:

```bash
KFSW_OUTPUT_ROOT=/tmp/kfsw-peer KFSW_PRISTINE=always \
KFSW_EXTRA_CONF_FILE="$PWD/tests/config/nucleo-peer-uart.conf" \
KFSW_EXTRA_DTC_OVERLAY_FILE="$PWD/tests/config/nucleo-peer-uart.overlay" \
tools/build.sh nucleo_l496zg
```

This fixture retains the NUCLEO console, internal storage and watchdog. It is
not a SoM D target and enables no role policy, GPIO wake or shared memories.
No dependency changes or manifest pin moves are required.

Proposed backlog numbers B224–B227 follow the inspected backlog's B223.
They must be reconciled into the private tracker before another allocation.

| Item | Owner and acceptance | Owner question |
| --- | --- | --- |
| B224: role/heartbeat policy | `kfsw-services`: pure transition core with injected time and inputs, CSP adapter using existing comms; no hardware side effects in the policy. Tests for boot ordering, session changes, lost/duplicate messages, timeout without promotion, and every handoff interruption. | Approve cooperative-only transfer with suspect/safe on timeout, or specify an acceptable autonomous partition/fencing policy under D-025? Recommend cooperative-only first. |
| B225: SoM D integration | `k-fsw` board/boot composition, `kfsw-platform` GPIO/PM and memory access mechanisms, `kfsw-comms` multi-CAN support. Gate every shared-memory client, boot hook and output; prove NOR busy/CS, PE1 mismatch and interrupted-write recovery. Add CAN1/CAN2 and external UART profiles under D-016. | How is immutable core identity provisioned, and which external ports must follow takeover under D-009? Recommend fixed A/B compositions and an explicit port matrix for the demonstrator. |
| B226: external window watchdog | `kfsw-platform` mechanism, health policy in services, composition in `k-fsw`. Test window boundaries, first pulse, standby wake jitter and bootloader/application/FWU transitions. | Approve the 1100 ms / 100 ms budget under D-010, or supply a different measured budget/window? |
| B227: observed fault acceptance | `k-fsw` HIL procedures after electrical review. Record build SHA, stable probe/serial IDs, current on both rails, clocks, wake latency, ownership and write integrity for each failed/reset core and link partition. | Close D-012 powered-off/back-feed exposure and D-024 supply/protection review before fault injection; resolve D-028 debug/external-cable restrictions. No first-power-up approval is implied. |

HIL must include `csp interfaces`, `csp routes`, `comms uart info`, bidirectional
`csp ping <node>` and `comms uart test [interface]`, recording
`tx/rx/txerr/rxerr/drop/frame`. Verify normal and Golden CAN and KISS separately.
Test a dead peer, stuck heartbeat, missing wake acknowledgement, forced
selection, B reset during a write and simultaneous boot. Host PTYs prove
neither wire timing nor prevention of dual high-power operation. The build
fixture is ready for software review; firmware activation and physical
acceptance remain blocked on the questions above.

## Sources

All URLs were read on 2026-11-30. Hardware contract inputs were the supplied
SoM D redundancy and pin plans and open decisions D-010, D-012, D-016 and
D-025, inspected on that date. Their open findings remain open.

1. [ST STM32L496xx datasheet, DS11585 rev 20, October 2025](https://www.st.com/resource/en/datasheet/stm32l496vg.pdf).
2. [TI TPS3430 datasheet, SBVS366A, October 2021, sections 6.6 and 7.3.3](https://www.ti.com/lit/ds/symlink/tps3430.pdf).
3. [BIRDS Bus Open Source, On Board Computer Board, undated](https://birdsopensource.github.io/obc-members/obc-page.html).
4. [A. Pirie and C. Bridges, Dual-Redundant CubeSat Flight Computer, OSCW, 13 December 2020](https://events.libre.space/event/4/contributions/137/).
5. [S4 On-Board Computer product sheet, undated](https://www.s4-space.com/files/S4_OBC.pdf).
