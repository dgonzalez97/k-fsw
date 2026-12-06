# Cooperative warm roles {#warm_roles_tests}

B224 software fixture, 2026-11-30. `kfsw-services` owns the pure role policy,
wire encoding, watchdog window schedule and caller-polled CSP adapter. The
fixture builds fixed A (node 2) and B (node 3) identities. B alone serializes
cooperative handoff generations. A heartbeat timeout, changed established
session, local health failure, ownership loss or incomplete handoff enters
latched suspect-safe. Returning traffic cannot promote either core. Restarting
the policy requires a new boot session and a new default-A handshake.

This is a software demonstrator, including when built for NUCLEO. It has no
shared-memory clients or mission outputs. Selection sense, quiescence, low
clocks and storage recovery are simulated inputs. No ACTIVE_CORE drive, GPIO
wake, Stop mode or TPS3430 PE0 feed is implemented. Full application storage
and early recovery remain outside this fixture and must be gated in B225.
HIL: NOT RUN.

## Configuration and protocol

`tests/warm_roles/core-a.conf` and `core-b.conf` fix identity independently of
selection. On NUCLEO the overlay includes the existing peer UART fixture:
UART4 PC10/PC11 is `PEER`, USART3 PD8/PD9 is `KISS`, and LPUART1 remains the
console. Native simulation uses separate PTYs for those two KISS links. Each
peer has an exact route to the other through `PEER`; other traffic uses
`KISS`. The adapter rejects a default route, gateway, local destination,
missing router or interface that is not an initialized KISS UART. It checks
the route again before each transmission. There is no CAN fallback.

The peer service uses CSP port 7, leaving libcsp ports 0 through 6 and
existing service ports 8 through 16 available. The existing compile-time port
collision check also covers the peer service. Forty-byte version-1 snapshots
contain core, role, phase,
selection, target, health/release flags, both 64-bit sessions, and 32-bit
sequence, generation and supervised progress. Multi-byte fields are big
endian; reserved bytes must be zero. CRC32 is required. Existing CSP HMAC
policy applies when configured. Source node and source port are checked, but
CRC and node identity are not authentication. A production command ingress and
its authentication remain a separate decision. Only the local B API requests
a transfer in this fixture.

A boot session must be unique across reboots. The caller supplies it; the
service neither invents persistent identity nor accesses shared storage from
standby. `warm start <session>` supplies an explicit test session after both
peer links are ready. Reusing these example sessions after a restart is not a
production provisioning scheme.

B requests transfer, the old owner quiesces and reports release, B requests
selection, and the new owner observes selection, recovers storage and reports
completion. Request acknowledgement prevents B from skipping a request before
A receives it. Sequence numbers reject duplicates and reordered messages;
progress must also advance to refresh liveness. Both sessions and the generation
bind each transfer. Every deadline is bounded. An interrupted transfer does
not roll selection back. Only an ACTIVE role permits a caller to run its
owned workload; a selection request alone never grants access.

The adapter adds no thread. The fixture's main loop polls every 20 ms, drains
at most four datagrams and sends at most one due heartbeat. Snapshot interval
is 250 ms, progress timeout 1000 ms, and handoff timeout 3000 ms. These are
simulation settings awaiting a measured board wake/load budget. Counters expose
send attempts, accepted/rejected packets, buffer misses and route failures;
libcsp/UART counters retain transport and queue-drop evidence. Counter values
are not acknowledgements of delivery.

`KFSW_WARM_PORT_FOLLOW_MASK` defaults to zero. No external port follows a
transfer. Nonzero bit assignments and board actions need the owner's K-2 port
list. The fixture reports the configured mask and drives no external ports.

## B226 scheduling and mechanism boundary

The existing platform watchdog uses a zero lower window and feeds at one
third of the timeout. It has no external WDI edge or nonzero lower-window
mechanism, so changing it to drive TPS3430 would require new platform work.
The software schedule therefore emits a due/wait/expired/unhealthy decision
and records an edge only after the caller reports successful feeding. Every
wake checks the window; early traffic wakes cannot feed early. Scheduling is
anchored to the last actual edge, and missed windows latch expiry without
catch-up pulses. Peer suspicion does not stop healthy local supervision.

The illustrative SoM D defaults use the plan's 150 nF example: nominal upper
window (77.4 * 0.150 + 0.055) = 11.665 s, half-window lower bound, and
9.5 percent tolerance. Rounding the lower bound up and upper bound down gives
a safe interval of 6387 through 10556 ms inclusive; the scheduled
period is 8500 ms. These bounds are conditional on that capacitor and tolerance,
not approval of the final board component or a measured jitter budget. Reject
zero periods and require minimum <= period < maximum. A real feed requires
minimum <= elapsed <= maximum. The initial reference is the last actual
edge, which bootloader/application handover must preserve.

The NUCLEO fixture instead keeps its existing 8000 ms internal-watchdog budget,
zero lower window and 2666 ms feed period. It releases the platform keep-alive
and feeds from the main loop, including while its peer is suspect-safe. Native
simulation records virtual edges. Neither establishes external watchdog timing.

A later platform mechanism must configure PE0's idle level and falling edge,
return the actual edge time, maintain it across bootloader/Golden/FWU handovers,
and propagate driver failures. It must sample PE1 and gate shared-memory
clients before enabling access. PE2/PE3 wake acknowledgement and UART clock
restoration need separate hardware integration. A timer or PWM that feeds
without local health would hide a stalled workload and is rejected.

## Reproduction

Run from `k-fsw/`, with a writable build root:

```bash
KFSW_OUTPUT_ROOT=/tmp/kfsw-warm tests/build-warm-roles.sh
../.venv/bin/python tests/warm-roles-smoke.py \
  --build /tmp/kfsw-warm/tests/warm-roles --output /tmp/kfsw-warm/run-1
KFSW_OUTPUT_ROOT=/tmp/kfsw-warm tools/ci/unit.sh -s kfsw.services.warm -s kfsw.services.warm.adapter
KFSW_OUTPUT_ROOT=/tmp/kfsw-warm tools/ci/quality.sh
KFSW_OUTPUT_ROOT=/tmp/kfsw-warm tools/ci/docs.sh
```

The hosted test creates two native processes, bridges their peer PTYs with
`socat`, supplies distinct sessions, checks default A authority and increasing
receive counters, requests A-to-B and B-to-A transfers, kills A, and verifies
B enters suspect-safe while healthy local virtual watchdog feeds continue.
Set `KFSW_CSP_VERSION=1` on the build command to build CSP 1 fixtures into
`warm-roles-csp1`, then pass that build directory to the same hosted test.
Logs remain in the requested output directory. Output directories must be new.

The Ztest suite exercises both boot orders, forced initial selection, repeated
bidirectional transfers, duplicate/reordered/lost traffic and one-way
partitions, wrong session echoes, reboot invalidation at each handoff stage,
frozen workload progress, interruptions before/after each
handoff step, release/recovery/selection deadlines, revoked release, local
health failure, clock reversal, malformed wire frames, early wakes, exact
window boundaries, late edges and continued healthy standby supervision.

For an unflashed NUCLEO software fixture, inspect each image's generated
`.config` and `zephyr.dts`. On a separately authorized bench, connect the
confirmed UART4 cross-link and issue `warm start <unique-session>` on both
consoles, `warm status` on each, and `warm handoff` on B. These commands exercise
simulated selection even on hardware; they cannot accept memory switching.
Do not use the test for physical fault injection or power acceptance.

## Remaining board acceptance

The owner still needs to list ports that follow ownership and approve their
bit assignments. Final watchdog capacitor, measured wake/jitter budget,
unique session provisioning and authorized command ingress remain open.
Keep D-012 powered-off/back-feed, D-024 supply/protection, D-028 debug/external
cables, brownout selection behavior, B reset during a write and prevention of
dual high-power execution unresolved. The firmware-only cooperative policy
adds no independent hardware fence.

Normal and Golden board acceptance must record build SHA, board and stable
probe/serial IDs, actual selection and power/current on both rails, clocks,
wake latency and storage integrity. Record `csp interfaces`, `csp routes`,
`comms uart info`, bidirectional `csp ping <node>` and `comms uart test [interface]`
with `tx/rx/txerr/rxerr/drop/frame` plus the raw and link-test counters on the full application transport fixture.
CAN and KISS each require observed acceptance. The role fixture is not a SoM D
target, a Golden image, proof of either physical link, or flight qualification.
