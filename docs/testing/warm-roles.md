# Cooperative warm roles<!-- {#warm_roles_tests} -->

This software demonstrator hands an active role between core A (node 2) and core
B (node 3). Selection is simulated even when built for NUCLEO. No hardware test
has run.

| Area | Status |
| --- | --- |
| Selection sense, quiescence, low clocks, storage recovery | Simulated inputs |
| Shared-memory clients, mission outputs | None |
| ACTIVE_CORE drive, GPIO wake, Stop mode, TPS3430 PE0 feed | Not implemented |
| Full application storage and early recovery | Need access controls before integration |

A heartbeat timeout, changed session, local health failure, ownership loss or
incomplete handoff latches the suspect-safe state. Returning traffic cannot
promote either core. To recover, start a new boot session and a new default-A
handshake.

## Reproduction

Run from `k-fsw/` with a writable build root.

```bash
KFSW_OUTPUT_ROOT=/tmp/kfsw-warm tests/build-warm-roles.sh
../.venv/bin/python tests/warm-roles-smoke.py \
  --build /tmp/kfsw-warm/tests/warm-roles --output /tmp/kfsw-warm/run-1
KFSW_OUTPUT_ROOT=/tmp/kfsw-warm tools/ci/unit.sh -s kfsw.services.warm -s kfsw.services.warm.adapter
KFSW_OUTPUT_ROOT=/tmp/kfsw-warm tools/ci/quality.sh
KFSW_OUTPUT_ROOT=/tmp/kfsw-warm tools/ci/docs.sh
```

Use a new output directory for each run. If a run fails, read the logs there. For
CSP 1, set `KFSW_CSP_VERSION=1` on the build command and pass the
`warm-roles-csp1` build directory to the same test.

The hosted test follows these steps.

1. Starts two native processes and bridges their peer PTYs with `socat`.
2. Supplies distinct sessions.
3. Checks default A authority and increasing receive counters.
4. Requests A-to-B and B-to-A transfers.
5. Kills A. B enters suspect-safe while healthy local virtual watchdog feeds
   continue.

The Ztest suite covers:

| Area | Cases |
| --- | --- |
| Boot and transfer | Both boot orders, forced initial selection, repeated bidirectional transfers |
| Traffic | Duplicate/reordered/lost traffic, one-way partitions, wrong session echoes, malformed wire frames |
| Interruption | Reboot invalidation at each handoff stage, interruptions before/after each handoff step, revoked release |
| Deadlines | Release, recovery and selection deadlines |
| Health | Frozen workload progress, local health failure, clock reversal, continued healthy standby supervision |
| Watchdog window | Early wakes, exact window boundaries, late edges |

Inspect each NUCLEO image's generated `.config` and `zephyr.dts` before flashing.
On an authorized bench, continue with these steps.

1. Connect the confirmed UART4 cross-link.
2. Run `warm start <unique-session>` on both consoles.
3. Run `warm status` on each.
4. Run `warm handoff` on B.

**Warning.** Do not use this test for memory switching acceptance, physical fault
injection or power acceptance.

## Configuration and protocol

`tests/warm_roles/core-a.conf` and `core-b.conf` fix each core's identity. Native
simulation uses separate PTYs for the two KISS links.

| NUCLEO port | Use |
| --- | --- |
| UART4 PC10/PC11 | `PEER`, with an exact route to the other core |
| USART3 PD8/PD9 | `KISS`, for other traffic |
| LPUART1 | Console |

The adapter needs an exact route through an initialized KISS UART and a running
router. It rejects a default route, gateway or local destination, and checks
again before each transmission. There is no CAN fallback.

**Wire format**

| Item | Value |
| --- | --- |
| CSP port | 7. libcsp ports 0 through 6 and existing service ports 8 through 16 stay available. The compile-time port collision check covers the peer service. |
| Snapshot | Forty bytes, version 1, CRC32 required |
| Fields | Core, role, phase, selection, target, health/release flags, both 64-bit sessions, and 32-bit sequence, generation and supervised progress |
| Encoding | Multi-byte fields are big endian. Reserved bytes must be zero. |
| Checks | Source node and source port. Existing CSP HMAC policy applies when configured. |

**Warning.** CRC and node identity provide no authentication. Only the local B API
requests a transfer in this fixture. Production command ingress is undefined.

**Sessions.** Run `warm start <session>` after both peer links are ready. The
caller supplies the session, which must be unique across reboots. The service
neither creates a persistent identity nor accesses shared storage from standby.

**Transfer**

1. B requests transfer and waits for the acknowledgement. Only B starts a handoff.
2. The old owner quiesces and reports release.
3. B requests selection.
4. The new owner observes selection, recovers storage and reports completion.

- Sequence numbers reject duplicate and reordered messages. Progress must also
  advance to refresh liveness.
- Both sessions and the generation bind each transfer.
- An interrupted transfer never rolls selection back.
- Only the ACTIVE role may run its owned workload. A selection request alone
  never grants access.

**Timing.** These are simulation settings. Flight values need a measured board
wake/load budget.

| Setting | Value |
| --- | --- |
| Main loop poll | 20 ms |
| Work per poll | At most four datagrams drained and one due heartbeat sent |
| Snapshot interval | 250 ms |
| Progress timeout | 1000 ms |
| Handoff timeout | 3000 ms |

If traffic stops, check the counters for send attempts, accepted/rejected packets,
buffer misses and route failures. The libcsp/UART counters show transport errors
and queue drops. A rising send count does not confirm delivery.

`KFSW_WARM_PORT_FOLLOW_MASK` defaults to zero, so no external port follows a
transfer. The fixture reports the mask and drives no external ports.

## Scheduling the external watchdog

The platform watchdog cannot drive the TPS3430 yet. It feeds at one third of the
timeout with a zero lower window and has no external WDI edge.

The software schedule returns due, wait, expired or unhealthy.

- It records an edge only after the caller reports successful feeding.
- Every wake checks the window. Early traffic wakes cannot feed early.
- Scheduling is anchored to the last actual edge.
- Missed windows latch expiry without catch-up pulses.
- Peer suspicion does not stop healthy local supervision.

The example SoM D defaults assume a 150 nF capacitor.

| Value | Calculation or limit |
| --- | --- |
| Nominal upper window | (77.4 * 0.150 + 0.055) = 11.665 s |
| Lower bound | Half-window |
| Tolerance | 9.5 percent |
| Safe interval, lower bound rounded up and upper bound rounded down | 6387 through 10556 ms inclusive |
| Scheduled period | 8500 ms |
| Configuration rule | Nonzero periods, minimum <= period < maximum |
| Real feed rule | minimum <= elapsed <= maximum |

These bounds depend on that capacitor and tolerance. The board component is not
selected and the jitter is unmeasured. The bootloader/application handover must
preserve the last actual edge.

| Fixture | Watchdog behavior |
| --- | --- |
| NUCLEO | Keeps the 8000 ms internal-watchdog budget, zero lower window and 2666 ms feed period. Releases the platform keep-alive and feeds from the main loop, including while its peer is suspect-safe. |
| Native simulation | Records virtual edges. |

External watchdog timing remains untested. Platform support for it must do the
following.

- Configure PE0's idle level and falling edge
- Return the actual edge time
- Maintain it across bootloader/Golden/FWU handovers
- Propagate driver failures
- Sample PE1 and gate shared-memory clients before enabling access

**Warning.** Never feed from a timer or PWM without local health. It would hide a
stalled workload.

## Remaining board acceptance

Before board testing, complete these steps.

- Define which ports follow a handoff and their mask bits.
- Define how to provision unique sessions and which links may carry commands.
- Select the watchdog capacitor. Measure wake latency and jitter.
- Integrate the PE2/PE3 wake acknowledgement and UART clock restoration.
- Review back-feed into an unpowered core, supply protection, external cables
  and debugger connections.
- Check the memory selector during brownout and during a reset of B in the
  middle of a write.

**Warning.** The software policy alone cannot prevent both cores from running at
high power.

Record this evidence for the normal and Golden images.

| Evidence | Content |
| --- | --- |
| Identity | Build SHA, board and stable probe/serial IDs |
| Hardware state | Actual selection, power/current on both rails, clocks, wake latency and storage integrity |
| Transport commands | `csp interfaces`, `csp routes`, `comms uart info`, bidirectional `csp ping <node>` and `comms uart test [interface]` on the full application transport fixture |
| Counters | `tx/rx/txerr/rxerr/drop/frame` plus the raw and link-test counters |

CAN and KISS each require observed acceptance. Results from this role fixture do
not count toward it or toward flight qualification.
