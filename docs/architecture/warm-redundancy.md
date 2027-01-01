# Peer link and warm redundancy<!-- {#warm_redundancy} -->

This proposed SoM D design links two cores with CSP over KISS on UART4. It has
not run on hardware, and physical memory handoff and low-power operation are
unimplemented. To try cooperative handoff in software, see
@ref warm_roles_tests.

## What exists

| Software | Behavior |
| --- | --- |
| `kfsw-comms/src/uart.c` | Creates independently named KISS interfaces from a `kfsw,csp-kiss-uarts` devicetree container. Each has its own receive context and counters. CSP routes select the link without a fixed UART neighbour. |
| `comms uart test [interface]` | Exchanges one private KISS frame without a CSP route. |
| `kfsw-comms/src/can.c` | Provides the other existing CSP transport. |
| Role policy | Opt-in. Absent from the normal application. |
| Health | Checks local software progress. It does not elect an active core or prove that another core stopped executing. |
| `kfsw-platform/src/watchdog.c` | Uses a zero lower window and feeds at one third of the timeout. It cannot drive the external window watchdog unchanged. |

The SoM D has two powered STM32L496VG devices. These signals come from its
design and have not been observed on a board.

| Signal | Design input |
| --- | --- |
| UART4 PC10 TX | Crosses to peer PC11 RX through 1 kOhm. |
| PE2 | Crosses to peer PE3/EXTI3 for wake/heartbeat. |
| PC2 on B | B alone drives ACTIVE_CORE. The reset gate on this drive releases memory to A on B reset. |
| PE1 on both cores | Senses ACTIVE_CORE. Low selects A. High selects B. |
| PE4/PE5 | Report peer/own load-switch faults. They do not report CPU progress. |

## Link choice

The proposed link is UART4 with KISS/CSP. Rates are peripheral limits or proposed
settings, and payload throughput is unmeasured. Stop capabilities come from ST
DS11585 rev 20, tables 4, 5 and 11, and sections 3.31, 3.33 and 3.36 [1].

| Link | Wake from Stop | Rate | Dead/reset peer and isolation | K-FSW reuse |
| --- | --- | --- | --- | --- |
| UART4, KISS/CSP | UART4 supports Stop 0/1 wake, not Stop 2. Use PE3 wake and an awake acknowledgement before data. | Start at 115200 baud, 8N1: 11520 byte/s before framing. | Dedicated link confines a stuck TX to the peer receiver. A lost packet times out. Series resistors do not establish powered-off isolation. | Existing multi-UART KISS, route table, ping and service APIs. Add board wiring, wake and policy only. |
| SPI | Wake the target by GPIO before clocks; do not depend on SPI reception in Stop. | Peripheral ceiling 40 Mbit/s; board rate unknown. | Fixed controller/target roles, NSS, data-ready and bounded transfers needed. If the fixed controller dies, the target cannot initiate clocks. Swapping roles adds contention risk. | No K-FSW CSP/SPI adapter or target protocol. SPI1 already owns shared memory; SPI2 goes to the edge. |
| I2C | I2C1/2 address match supports Stop 0/1; Stop 2 requires I2C3. | Peripheral ceiling 1 Mbit/s; shared SYS bus budget is 100 kHz. | A stuck SDA/SCL can block both cores and shared devices. Recovery and powered-off isolation need design. | Zephyr device drivers exist, but no K-FSW CSP/I2C peer adapter. Shared sensor/EEPROM access is an additional ownership problem. |
| CAN1/2, CSP | Do not infer MCU Stop wake from CAN controller sleep wake. Use PE3, then restore controller/transceiver readiness. | Classic CAN ceiling 1 Mbit/s; existing NUCLEO profile uses 500 kbit/s. | Arbitration tolerates simultaneous senders; a dominant fault or shared-bus failure can affect other nodes. Bus-off does not fence a CPU. | Existing CSP/CAN transport binds one chosen controller. Simultaneous CAN1/2 needs comms work and board validation. |

- **UART.** KISS escaping, CRCs, CSP headers and wake handshakes reduce the byte
  rate. A dedicated UART keeps peer supervision off the shared spacecraft CAN
  bus.
- **CAN.** Keep it for explicit diagnostics. Never silently reroute a timed-out
  peer heartbeat.
- **GPIO.** Pulses alone never grant authority.
- **I2C.** No I2C peer link is configured. The pinned libcsp has `csp_if_i2c`
  driver hooks. A Zephyr transfer/target backend, physical addressing and bus
  recovery are missing.
- **Pins.** Keep UART4 AF8 on PC10/PC11, as defined by nodes `uart4_tx_pc10` and
  `uart4_rx_pc11` in the LQFP-100 file
  `modules/hal/stm32/dts/st/l4/stm32l496v(e-g)tx-pinctrl.dtsi`. SPI3 would
  conflict with the UART4/SD allocation on PC10/PC11/PC12.

These published designs also separate communication from fault authority. SoM D
fault containment still needs its own evidence.

| Design | Example |
| --- | --- |
| BIRDS [3] | PICs connect over UART. A separate Reset PIC supervises responses. |
| Surrey DualPi [4] | Redundant compute modules plus an MSP430 monitor. |
| S4 [5] | Warm-backup processors, bus isolation during recovery and multiple watchdog levels. |

## Proposed roles and handoff

- Keep both supplies enabled.
- Select the build or board configuration from a stable per-core identity.
  ACTIVE_CORE indicates ownership only.
- Use distinct CSP node addresses. The NUCLEO fixture uses test address 2
  locally and routes test node 3 through `PEER`.
- Keep internal and external KISS links separate from the console.
- Boot both cores from internal memory at low clocks before any shared
  storage mount or application output.

| State | Entry and allowed actions | Exit condition |
| --- | --- | --- |
| Safe boot | Keep shared SPI/CS and controlled outputs inactive. Establish identity, sample selection and overrides, start watchdog supervision and the peer link. | A fresh boot handshake agrees on the selected owner and the peer's low-power state. Otherwise stay safe. |
| Standby | Low-power supervision, wake acknowledgement, local health and watchdog service. No shared NOR/FRAM access or mission output. | Valid cooperative handoff; a missing heartbeat enters suspect. |
| Active | Selection readback matches this core, memory recovery completed, peer release acknowledged; enable workload and owned outputs. | Handoff request or lost ownership. Lost ownership immediately inhibits further work and enters safe state. |
| Quiescing | Stop new shared-storage clients, drain outstanding work, finish NOR operations, deassert both CS and disable SPI driving. Enter low clocks before releasing the high-power token. | Send release for the current handoff generation. Any failure leaves the new core ungranted. |
| Suspect / safe | Record reason, ages, selection mismatch and fault flags. Continue healthy local supervision. No automatic promotion on timeout. | Fresh handshake and recovery, or a later approved fault policy with an independently verified fence. |

B serializes one healthy handoff at a time.

1. The old owner quiesces and reports release.
2. B changes PC2 after release.
3. Both cores read PE1.
4. The new owner verifies selection, recovers storage, then acknowledges
   activation.

**Warning.** A switching failure grants nobody, because U11/U12 do not switch all
memory lines atomically. If a deadline expires, stay safe and find the actual
owner first. Never roll selection back while the new owner may be writing.

### Peer messages

- Carry version, core identity, boot/session identity, handoff generation,
  sequence, role, selection sense and health status.
- Use fixed-width fields with explicit encoding, bounded queues and deadlines.
- Bind release and grant to both current sessions. Stale, duplicate or
  reordered messages never repeat a switch.
- A reboot invalidates outstanding grants.
- Session identity across power loss and the authorised command ingress are
  undefined. Standby must have no access to a shared-memory counter.

### Heartbeat and wake

The simulation sends a heartbeat every 250 ms and suspects the peer after
1000 ms without fresh progress. Flight timing needs a measured wake/load budget.
A valid CSP message must advance the sequence and report the supervised
workload's progress. PE2 toggling alone proves nothing about health.

1. Arm wake before sleep.
2. Request wake.
3. Receive an awake acknowledgement.
4. Transmit KISS data.

Bound retries. A lost wake acknowledgement inhibits transmission and
promotion. Test both directions and EXTI3 conflicts. PE3 cannot be treated as
a Standby/Shutdown wake pin.

### Takeover limits

This design supports cooperative handoff only. Autonomous takeover requires a
way to keep the other core from driving shared hardware.

- Timeout cannot distinguish a failed core from a partition.
- B selecting itself cannot stop A executing or driving external ports.
- B reset while active can switch memory to a still-running A mid-write.
- Failing back to A does not prove B stopped its high-power workload.
- Carrier force-A/force-B overrides and static external-port selectors must be
  detected or declared by the operator.
- Memory selection moves neither UART ports nor mission I/O. A failover claim
  must name which ports actually move.

## Low power and watchdogs

Start with supervised low-power run/sleep. Before enabling Stop, prove
RTC/LPTIM wake, elapsed-time accounting, EXTI3 and UART clock restoration.
Every wake stays at low clocks until activation completes.

**Warning.** Application startup currently mounts storage before any role gate.
A standby build must gate that path and the early recovery hooks.

| TPS3430 timing, CWD unconnected and SET0=SET1=1 | Value |
| --- | --- |
| Nominal window | 800–1600 ms |
| Tolerance-safe bounds [2] | 920–1360 ms |
| Proposed WDI falling edge schedule | 1100 ms |
| Maximum total interval error, including clock drift, wake and scheduling | 100 ms |
| Resulting interval | 1000–1200 ms |

This timing budget is unmeasured.

- Early wake or traffic must never feed early.
- Schedule from the last actual feed. Never send catch-up pulses.
- Bootloader, Golden, FWU and normal firmware must all meet the initial pulse
  deadline and preserve the window across handovers.
- Health must gate each core's watchdog independently, so a dead peer cannot
  reset the healthy standby.
- A local health failure must stop that core's feed. A free-running PWM feed
  would conceal a hung workload.
- Indefinite Stop violates the watchdog policy.
- The current 8 s internal IWDG setup does not service the external PE0 input.

## Software checks and later work

Run the two-link smoke test on a fresh build for CSP 2, then for CSP 1. It checks
traffic both ways, routes, separate counters, and recovery after one peer drops
out and restarts.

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

This NUCLEO fixture keeps its console, internal storage and watchdog. Role
policy, GPIO wake and shared memories are off.

### Checks before board integration

| Area | Required check |
| --- | --- |
| Handoff | Test the role policy in `kfsw-services` with both boot orders, session changes, lost and duplicate heartbeats, and interruption at each step. A timeout alone must never promote a core. |
| Shared devices | Define the immutable core identities and which ports follow a transfer. Gate every shared-memory client, boot hook and output. Test NOR busy and chip select, PE1 mismatch and interrupted writes. The board needs CAN1, CAN2 and external UART profiles. |
| Window watchdog | Measure the first pulse and jitter after standby. Verify the 1100 ms interval and 100 ms error budget through boot, normal operation and updates. |
| Fault tests | Review back-feed, supply protection and cable and debugger connections before applying faults. For each reset and link partition, record the build revision, probe and serial IDs, current on both rails, clocks, wake latency, ownership and write integrity. |

HIL must cover:

- `csp interfaces`, `csp routes`, `comms uart info`, bidirectional
  `csp ping <node>` and `comms uart test [interface]`, recording
  `tx/rx/txerr/rxerr/drop/frame`
- Normal and Golden CAN and KISS, each verified separately
- A dead peer, stuck heartbeat, missing wake acknowledgement, forced
  selection, B reset during a write and simultaneous boot

Host PTYs cannot establish wire timing or rule out simultaneous high-power
operation. Complete the board checks before enabling handoff in flight.

## Sources

Accessed on 30 November 2026.

1. [ST STM32L496xx datasheet, DS11585 rev 20, October 2025](https://www.st.com/resource/en/datasheet/stm32l496vg.pdf).
2. [TI TPS3430 datasheet, SBVS366A, October 2021, sections 6.6 and 7.3.3](https://www.ti.com/lit/ds/symlink/tps3430.pdf).
3. [BIRDS Bus Open Source, On Board Computer Board, undated](https://birdsopensource.github.io/obc-members/obc-page.html).
4. [A. Pirie and C. Bridges, Dual-Redundant CubeSat Flight Computer, OSCW, 13 December 2020](https://events.libre.space/event/4/contributions/137/).
5. [S4 On-Board Computer product sheet, undated](https://www.s4-space.com/files/S4_OBC.pdf).
