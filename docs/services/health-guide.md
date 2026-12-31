# Using health {#health-guide}

Health watches the components that have to keep running, and it is the only
thing that feeds the hardware watchdog. If a component stops reporting inside
its deadline, health stops feeding, and the watchdog resets the node.

Health answers "is this component still reporting on time", not "is this unit
fit to use". It does not switch to a spare or degrade instead of resetting;
`limits` and the command registry do that, as the last section shows.

![What takes part](../media/health-shape.svg)

## Where it runs

`CONFIG_KFSW_HEALTH` depends on `CONFIG_KFSW_WATCHDOG`. The NUCLEO L496 and
Pico W images carry it, both checking every 500 ms. NUCLEO Golden runs it
too; the F746 Golden image does not. The hosted `linux` image has no
hardware watchdog and no `health` command; the unit suites switch the
service on explicitly on `native_sim`.

Deadline checks run in a preemptible thread named `health`, at
`CONFIG_KFSW_HEALTH_SUPERVISOR_PRIORITY` (default 1). They do not run on the
system workqueue. Provisional priority order, lowest number first: CSP
router 0 (`CONFIG_KFSW_CSP_ROUTER_PRIORITY`), supervisor 1, system
workqueue 2 (`CONFIG_SYSTEM_WORKQUEUE_PRIORITY` when the queue heartbeat is
on), main 3 (`CONFIG_MAIN_THREAD_PRIORITY` when health is on). The queue sits
above main so a long non-blocking startup stage cannot starve the `sys_workq`
heartbeat and be reported as a stuck queue. The
build requires the supervisor priority to be 0 or above. When the queue
heartbeat is on, it also requires the system workqueue's priority number to
be greater than the supervisor's, so a busy work item cannot starve the
thread that would diagnose it. The thread stack is
`CONFIG_KFSW_HEALTH_SUPERVISOR_STACK_SIZE` (default 1536), provisional until
there is stack evidence from the target.

| Option | Default | Effect |
| --- | --- | --- |
| `CONFIG_KFSW_HEALTH` | off | The service |
| `CONFIG_KFSW_HEALTH_MAX_COMPONENTS` | 8 (1 to 32) | Components that may register |
| `CONFIG_KFSW_HEALTH_INTERVAL_MS` | 1000 (50 to 60000) | How often deadlines are checked |
| `CONFIG_KFSW_HEALTH_SUPERVISOR_PRIORITY` | 1 (0 to 14) | Priority of the `health` thread. Provisional. |
| `CONFIG_KFSW_HEALTH_QUEUE_HEARTBEAT` | on | Watch the system workqueue as `sys_workq` |
| `CONFIG_KFSW_HEALTH_SLOTS` | on in the application | Publish each named component in table 31 |
| `CONFIG_KFSW_HEALTH_SLOTS_HEADER` | `kfsw/app/health_slots.h` | The header naming this composition's slots |

`health_interval_ms` changes the check interval at run time and refuses a
value slower than the watchdog feed interval. The supervisor uses the new
interval on its next wait.

## Startup supervision

`CONFIG_KFSW_APP_STARTUP_SUPERVISION` is on by default when health is on.
`app/src/main.c` calls `kfsw_health_startup_begin()` for the `identity`
stage immediately after the watchdog is armed. It calls
`kfsw_health_startup_next()` at each later stage, and `kfsw_health_start()`
after the readiness work. Without this option, `kfsw_health_start()` still
runs, once the application and the CSP probe are registered, and that call
takes the watchdog over itself.

Phases are `none`, then `startup`, then `runtime`. A startup failure moves
to `failed` and stays there.

The stage budgets, the queue period and deadline, the takeover limit, the
supervisor priority and the main-thread priority are provisional
implementation defaults, not measured limits. Final values come from
characterisation and owner approval, described below.

Stage IDs only move forward. A disabled stage may be skipped. A repeated or
backward ID returns `-EPERM` and does not renew the current budget: the
check happens before the stage ends.

`kfsw_health_startup_begin()` waits at most
`CONFIG_KFSW_HEALTH_TAKEOVER_TIMEOUT_MS` (default 1000 ms, provisional) for
the `health` thread to take the watchdog over and evaluate once.
`kfsw_platform_watchdog_release()` does not wait. It revokes keep-alive
ownership under the spinlock the keep-alive feeds under, then cancels the
pending keep-alive work without waiting. Once it returns, the keep-alive
does not feed again, including a handler that was already running.

These events latch `failed` and stop feeding for good
(`kfsw_platform_watchdog_stop_feeding()`):

- the current stage runs past its budget (`failure` is `budget`)
- the takeover is not acknowledged in time, or the release fails for any
  reason other than a missing watchdog (`failure` is `takeover`)
- no watchdog is bound (`failure` is `no_watchdog`; a reset cannot be
  guaranteed)

The latch sets the service state to faulted, `feeding` to no, and
`faulted_by` to the stage name. A later stage report, `kfsw_health_start()`,
`kfsw_health_evaluate()` or a component report cannot clear the latch, and
none of them feeds the watchdog. The watchdog stays starved until it resets
the board.

During startup the stage budget is checked, and so is `sys_workq` when the
queue heartbeat is on. Other components count as just reported when runtime
begins. The queue heartbeat keeps the age it already has.

A runtime fault stops feeding and leaves the watchdog running, so a later
feed is still accepted. If the component reports again before the watchdog
expires, the next check feeds again. `kfsw_health_evaluate()` returns a feed error from the driver. That
sets `feeding` to no, and the feed counter increases only when the feed
succeeds.

### System workqueue

With `CONFIG_KFSW_HEALTH_QUEUE_HEARTBEAT` (on by default) the service
registers an internal component named `sys_workq`. A short work item on the
system workqueue is its only progress report: the item has to run.
Scheduling it is not enough. `kfsw_health_report()` and
`kfsw_health_unregister()` on that handle return `-EPERM`. The composition
publishes it as health slot 4 in `app/include/kfsw/app/health_slots.h`.
`tools/ci/health-slots.py` treats the name as owned by the service.

The period is `CONFIG_KFSW_HEALTH_QUEUE_PERIOD_MS` (default 250 ms) and the
deadline is `CONFIG_KFSW_HEALTH_QUEUE_DEADLINE_MS` (default 3000 ms). Both
are provisional. The CSP probe has its own thread so that a slow reply
does not delay the heartbeat or UART receive work.

`health block-workqueue confirm` blocks the system workqueue until the
board resets. The command exists when the queue heartbeat is on. Without
`confirm` it refuses and does not block. The work item never finishes, so
the fault does not clear. After runtime supervision has started, and before
the reset, `health status` shows:

```text
state: faulted
feeding: no
faulted_by: sys_workq
```

### Command server {#health_command_server}

The CSP command server registers itself as `command`, health slot 5, when it
starts. It serves one request at a time and runs the handler on its own thread,
so a handler that never returns would keep the node from reading any other
remote command. The server reports before it waits for a request, before the
handler and before the reply. A stuck handler then misses
`CONFIG_KFSW_COMMAND_HEALTH_DEADLINE_MS` (180 s by default), and the watchdog
resets the node.

Size the deadline for the longest interval between reports. A request can wait
up to 120 s and an RDP reply up to 60 s. All remote entries in `hk_define`
share one descriptor budget (`CONFIG_KFSW_PARAM_LIST_TIMEOUT_MS`, 10 s by
default). Allow for the configuration lock and storage latency too. If no
health slot is free, the server starts and logs a warning.

### Stage budgets

Every value below is a provisional implementation default, not a measured
limit. The symbols are in `app/Kconfig.startup`. Each budget is 10 to 600000 ms,
except the boot-delay allowance, which is 10 to 60000 ms.

| ID | Name | What the budget covers | Symbol | Default |
| --- | --- | --- | --- | --- |
| 1 | `identity` | Takeover wait, identity and composition inspection | `CONFIG_KFSW_APP_STAGE_IDENTITY_MS` | 2000 ms (above the 1000 ms takeover limit) |
| 2 | `storage` | Persistent storage initialization and mount | `CONFIG_KFSW_APP_STAGE_STORAGE_MS` | 30000 ms |
| 3 | `boot` | Boot diagnostics and firmware slot mount | `CONFIG_KFSW_APP_STAGE_BOOT_MS` | 5000 ms |
| 4 | `tmp` | Temporary filesystem mount | `CONFIG_KFSW_APP_STAGE_TMP_MS` | 5000 ms |
| 5 | `param_init` | Parameter table initialization | `CONFIG_KFSW_APP_STAGE_PARAM_INIT_MS` | 10000 ms |
| 6 | `param_restore` | Parameter restore and restart-count save | `CONFIG_KFSW_APP_STAGE_PARAM_RESTORE_MS` | 10000 ms |
| 7 | `boot_delay` | Restored boot delay plus an allowance | `CONFIG_KFSW_APP_STAGE_BOOT_DELAY_ALLOWANCE_MS` | allowance 1000 ms |
| 8 | `setup` | Module and command setup | `CONFIG_KFSW_APP_STAGE_SETUP_MS` | 5000 ms |
| 9 | `csp` | CSP startup | `CONFIG_KFSW_APP_STAGE_CSP_MS` | 5000 ms |
| 10 | `remote` | Remote services | `CONFIG_KFSW_APP_STAGE_REMOTE_MS` | 5000 ms |
| 11 | `monitors` | Housekeeping and monitors | `CONFIG_KFSW_APP_STAGE_MONITORS_MS` | 5000 ms |
| 12 | `ready` | Final readiness work | `CONFIG_KFSW_APP_STAGE_READY_MS` | 5000 ms |

`identity` starts in `kfsw_health_startup_begin()`. Each following row starts
in `kfsw_health_startup_next()`. `kfsw_health_start()` ends `ready` and
enters runtime. That `ready` budget covers the shell settings, the supply
watch, the native host clock and the journal. `CONFIG_KFSW_PARAM` enables
stages 5–7 and their budget settings. `param_restore` and `boot_delay` run
only after parameter initialization succeeds. The boot-delay budget
uses the same restored value as the sleep, at most 65535 ms, plus the
allowance. Without CSP, startup skips both `csp` and `remote`. IDs remain
fixed even when a stage is skipped. Automatic trial confirmation, when
enabled, requires runtime health and zero startup failures.

The NUCLEO Golden composition runs health, startup supervision and the queue
heartbeat. `config/profiles/nucleo-golden.conf` sets the check interval to
500 ms and sets `CONFIG_KFSW_HEALTH_TIMING=n`. `tools/ci/golden.py` requires
health, startup supervision and the queue heartbeat on `nucleo_l496zg`, and
forbids timing capture there. The F746 recovery composition stays
health-disabled: `config/profiles/f746-minimal.conf` sets
`CONFIG_KFSW_HEALTH=n`, and `golden.py` does not require health on
`nucleo_f746zg`.

### How long until a fault is seen

Diagnosis and reset are different times.

- Dq is `CONFIG_KFSW_HEALTH_QUEUE_DEADLINE_MS`.
- P is `CONFIG_KFSW_HEALTH_INTERVAL_MS`, the supervisor period.
- J is how late that wait can return. With `CONFIG_KFSW_HEALTH_TIMING`, the
  longest value seen is `late_max_ms`.
- Tmax is the watchdog timeout.
- budget is the current stage budget.

A stalled system workqueue is diagnosed within Dq + P + J of its last
heartbeat. The hardware reset is at most Dq + P + J + Tmax from that
heartbeat: the last successful feed is no later than the diagnosis, and the
watchdog then has up to Tmax left. On a runtime fault the component can
still recover before that reset.

A stage that runs long is latched within budget + P + J of the stage start.
That latch does not recover.

### Replacing the defaults

Final budgets and deadlines come from characterisation and owner approval.
Enable `CONFIG_KFSW_HEALTH_TIMING` (off in flight images; NUCLEO Golden
forbids it), run `health timing`, and summarise the captures with
`tools/startup-supervision-timing.py`. The command prints `@TIMING` lines
the tool parses: stage id, name, budget and duration, takeover time,
evaluation count, longest lateness, longest evaluation and the longest
queue gap, and how many stage samples overflowed the store. Put `@META`
lines for fingerprint, profile, clock and workload in the capture, ahead of
the `@TIMING` block. `health timing` prints only the `@TIMING` lines. The
tool's candidates are proposals. Observed maxima are not worst-case guarantees. A host capture
does not measure MCU flash latency or the physical watchdog bounds. Those
need HIL.

`health startup` prints the phase, the stage id and name, the budget, the
elapsed and total time, and the failure reason (`none`, `budget`,
`takeover` or `no_watchdog`). Elapsed and total freeze when the phase
leaves `startup`.

## To have a component watched

1. Register the component with `kfsw_health_register()`, giving a name of 15
   characters or fewer and the deadline in milliseconds.
2. Call `kfsw_health_report(handle)` from the component's own loop, inside
   every deadline.
3. Add the name to `app/include/kfsw/app/health_slots.h` with an index from 0
   to 12 that no other slot has used.
4. Run `tools/ci/quality.sh` and confirm the `HEALTH SLOTS` line names the
   component.
5. On the target, confirm `health list` shows the component and
   `param get health_<name>_state` reads 0.

```c
static uint8_t handle;

int start(void)
{
	int result = kfsw_health_register("myservice", 5000U, &handle);
	if (result != 0) {
		return result;
	}
	/* then, from the component's own loop, inside every 5000 ms: */
	return kfsw_health_report(handle);
}
```

A component that registers and never reports resets the node, so register
only once the component can report.

```c
/* app/include/kfsw/app/health_slots.h */
#define KFSW_HEALTH_SLOTS(SLOT)                                                \
	SLOT(app, 0)                                                           \
	SLOT(csp, 1)                                                           \
	SLOT(kiss, 2)                                                          \
	SLOT(can, 3)                                                           \
	SLOT(sys_workq, 4)                                                     \
	SLOT(myservice, 5)
```

The index fixes the slot's offsets on the wire, so it is never reused or
renumbered. Removing a component leaves its index unused. Table 31 holds at
most 13 slots.

Nothing in C ties the registered name to the slot name.
`tools/ci/health-slots.py`, run by `quality.sh`, reads the
`kfsw_health_register()` calls under `app/src`, except the shell's, and refuses
a slot nothing registers, a registration no slot names, and an index given
twice. `sys_workq` is the exception: the health service registers it, and the
check treats that name as service-owned. Slot 4 is that component. Do not
reuse it.

## Reading it

From the shell:

```text
health status            whether the watchdog is being fed, and why
health list              each watched component and its deadline
health startup           phase, stage, budget, elapsed time, failure
health timing            @TIMING samples; needs CONFIG_KFSW_HEALTH_TIMING
health block-workqueue confirm
                         block the system workqueue until the board resets
health watch <name> <ms> confirm
                         watch a component nothing reports, for testing
health report <handle>   report one alive by hand
```

Table 31 carries the service as a whole:

| Parameter | Meaning |
| --- | --- |
| `health_state` | 0 ok, 1 faulted, 2 stopped |
| `health_feeding` | Whether health is the one feeding the watchdog |
| `health_faults` | Times the node went from ok to faulted since boot |
| `health_feeds` | Watchdog feeds that succeeded; a refused feed is not counted; stops at 4294967295 |
| `health_faulted_by` | The component holding the fault, or empty |
| `health_components` | Components currently watched |
| `health_interval_ms` | Check interval; writable, refused above the feed interval |
| `health_kiss_tx_action` | A KISS link stopped sending: 0 only report (default), 1 stop the feed; saved, takes the PIN |

and two parameters for each slot the composition names:

| Parameter | Meaning |
| --- | --- |
| `health_<slot>_state` | 0 ok, 1 overdue, 2 absent |
| `health_<slot>_since_ms` | Milliseconds since its last report; `4294967295` when absent |

`absent` means no component of that name is registered: on a build expected
to carry it, the registration is missing or misspelled. Ok is zero for both the
service and a slot, so `> 0` is the comparison for a `limits` rule.

## What happens when a component goes overdue

![One component stops reporting](../media/health-overdue.svg)

At its next check, health takes the first component past its deadline, sets
`health_state` to faulted, names it in `health_faulted_by` and stops feeding
the watchdog. It logs the fault once, emits `KFSW_EVENT_HEALTH_FAULT` from
source `health` (12; `app` before ICD version 2) with the name as payload, kept
as protected fault evidence in the event ring and the journal, and writes a last-words note when `CONFIG_KFSW_LASTWORDS` is
on.

Health does not restart the component. If the component reports again before
the watchdog expires, the next check feeds again and withdraws the note.
Otherwise the watchdog resets the node, and the next `@BOOT` line carries
`reset_cause=watchdog`. That recovery is a runtime fault. A latched startup
failure does not feed again; see Startup supervision.

A feed the driver refuses is returned by `kfsw_health_evaluate()`. `feeding`
goes to no, and `health_feeds` does not increase.

One late component resets the whole node, so set each deadline to survive the
component's worst cycle. The margin is the watchdog timeout, 8000 ms on the
NUCLEO, less the time since the last feed.

## Reacting before the reset

A `limits` rule can watch a slot and release a command before the watchdog
expires. Rules live in a text file in the `limits` directory of the FTP root,
`limits.txt` by default: five whitespace-separated fields, then the action.
The action is a command from the command registry with its arguments, not a
shell command; a file naming an unknown command is refused whole.

```text
# parameter            cmp  bound  dwell  node  action
health_csp_state       >    0      2      0     event_stats
health_app_since_ms    >    3000   1      0     event_tail 0
```

`dwell` is how many consecutive sweeps the comparison must hold. A rule fires
once per crossing and re-arms when the comparison is false again. The `node`
column is where the action is released.

Limits sweeps every 10000 ms by default, longer than the 8000 ms watchdog
timeout on the NUCLEO. For a rule on a health slot to fire before the reset,
set `limits_interval_ms` so that dwell times the interval is well below the
watchdog timeout.

## Verification

The unit suites cover the service and the slots on `native_sim`:

```bash
./k-fsw/tools/ci/unit.sh -s kfsw.services.health -s kfsw.services.health.parameters
./k-fsw/tools/ci/unit.sh -s kfsw.services.startup_supervision.stage_expiry
./k-fsw/tools/ci/unit.sh -s kfsw.app.startup.staged -s kfsw.app.startup.parameter_failure
```

`tests/unit/services_startup_supervision` is allowed only on
`native_sim/native/64`. It covers healthy stages, an expired stage, a blocked
queue, a busy queue, a failed takeover, a refused feed, a full or duplicate
registration, a failed heartbeat start and a build without the heartbeat.

The `health.parameters` suite covers the slots, including ok, overdue and absent states, the age
advancing, slots independent of registration order, and fixed offsets.

On hardware, with a NUCLEO L496 on its ST-LINK:

```bash
KFSW_DEBUG_SERIAL=/dev/serial/by-id/usb-...-if02 \
  ./k-fsw/tests/hil/health/health-reset.sh
```

The script checks that the board stays up past three watchdog timeouts while
healthy, both slots read ok and their age changes, a component that stops
reporting resets the board, the next boot names the watchdog, and the slots
read ok afterwards. It also checks that a component registered at run time
creates no parameter, since a table that grew would move the wire offsets.

## Quiet links and stalled receivers

The `csp` component still probes this node through the router. Two more fixed
slots cover opened receivers when `CONFIG_KFSW_CSP_LIVENESS=y`: `kiss` at slot
2 for polling UART reception, and `can` at slot 3 for CAN. Each uses
`CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS`, normally 8000 ms. Crypto is optional.

The libcsp RX threads count every pass, including idle passes. `comms uart
info` and `comms can info` print `rx_passes`. The wrapping count advances on a
quiet link and freezes when the receiver stalls. Packet counters alone cannot
make that distinction. The liveness work item reports `kiss` only when every
watched polling receiver advances, and reports `can` independently. A receiver
missing from a later snapshot remains an obligation. A receiver that never
opened is a startup failure and is not registered; UART's `receiver_opened`
signal is separate from `interface_started`, which can survive a failed open.

Quiet links keep feeding indefinitely, including between ground passes. Ground
contact expiry remains the separate ground watchdog (24 h by default). CAN bus-off alone
is not a health fault: an external bus fault is not repaired by resetting the
node, and resets consume boot attempts. Starvation that stops a receiver from
running does count as a stall.

The probe sleeps for `CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS` before each
sample. Budget for the previous ping and thread scheduling delay as well.
The probe thread defaults to priority 3 with a 2048-byte stack. Adjust
`CONFIG_KFSW_CSP_LIVENESS_PRIORITY` and `CONFIG_KFSW_CSP_LIVENESS_STACK_SIZE`
only after measuring scheduling latency and stack use on the target.

The health supervisor checks deadlines every `health_interval_ms`. When a
report expires, it withholds the next feed within one check interval plus
scheduling delay. A final sample may reflect progress before suspension.
Measure from the last report. The separate `sys_workq` heartbeat detects a
blocked system queue.

Interrupt-driven KISS on NUCLEO and Pico has no polling loop, so its `kiss`
component watches the transmitter only. A link that stopped sending raises
`KFSW_EVENT_HEALTH_KISS_TX_STOPPED` once and counts in `csp_kiss_tx_stopped`.
With `health_kiss_tx_action` 0, the default, `kiss` stays ok and the watchdog is
fed. With 1, `kiss` stops reporting and the watchdog resets the node; every such
reset spends a boot attempt, so a transmitter that fails soon after each
start ends in Golden. A silently disabled RX interrupt on a quiet link is an accepted
coverage gap. The `app` component, router
self-ping and the ground watchdog provide the remaining coverage. The UART
codec worker is also outside this supervision; successful receiver open does
not prove that worker is healthy. NUCLEO Golden leaves CSP liveness off,
runs health and startup supervision, and retains its ground watchdog. The
F746 Golden image leaves health off. Default Linux still leaves health and
watchdog off.

### Software fault injection

Run `tests/kiss-rx-stall-smoke.sh` for a dedicated Linux diagnostics image with
a counter watchdog, or `tests/can-rx-stall-smoke.sh` for vcan0 and ground node
17. The latter reports NOT RUN when vcan0 is unavailable. Both leave the link
quiet for more than three deadlines, check increasing feeds, discover the RX
thread ID, suspend it, and check frozen progress and feeds with `faulted_by`
naming the link. They report hosted reset evidence separately. A hosted result
is software evidence only.

### Hardware procedure

HIL: NOT RUN until a human observes and records this procedure.

Build NUCLEO-L496ZG with `config/profiles/nucleo-can.conf` and its overlay,
plus `tests/hil/fwu/flight-diagnostics.conf`, `CONFIG_KERNEL_SHELL=y`,
`CONFIG_THREAD_MONITOR=y`, `CONFIG_THREAD_NAME=y`, `CONFIG_INIT_STACKS=y` and
`CONFIG_THREAD_STACK_INFO=y`. Thread suspend/resume commands are selected by
this diagnostics configuration. It differs from the flight image.

Use the human-confirmed ST-LINK `/dev/serial/by-id/...` console. CAN requires
an external transceiver on PD0/PD1, termination and common ground, with PCAN
`can0` at 500 kbit/s. KISS uses USART3 PD8 TX/PD9 RX, crossed FTDI wiring,
common ground, 3.3 V logic and 115200 baud. Board node is 2, CAN peer 17,
and KISS peer 1.

1. Record image and dependency SHAs, device IDs, effective routes on both ends,
   interfaces and the initial boot-budget state.
2. Leave both links quiet for at least 30 seconds and more than three
   deadlines. Confirm `state: ok`, `feeding: yes`, increasing `feeds`, no reset.
3. Ping both ways on CAN and KISS. Record `tx/rx/txerr/rxerr/drop/frame`.
4. Run `kernel thread list`, find `csp_rx_CAN`, and copy its hexadecimal ID.
   Run `kernel thread suspend <hex-id>` once. Names are not accepted as IDs.
5. Record frozen CAN `rx_passes`, `faulted_by: can`, `feeding: no`, stopped
   feeds, IWDG reset, the second `@BOOT`, reset cause and recovery.
6. Record actual boot-budget accounting. Repeat only with owner agreement,
   because resets can exhaust the flight boot budget and enter Golden.
7. Confirm the interrupt-driven `kiss` component is absent, including
   `health_kiss_state=2` in table 31.
