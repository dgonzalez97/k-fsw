# Using health<!-- {#health-guide} -->

Health feeds the hardware watchdog while every component reports on time. A
missed deadline stops the feeds and the watchdog resets the node. Run
`health status` to see the current state.

![Supervised components, health checks and the hardware watchdog](../media/health-shape.svg)

Health checks progress only. To act on a faulty reading, use a `limits` rule
with a registered command.

## Where it runs

`CONFIG_KFSW_HEALTH` requires `CONFIG_KFSW_WATCHDOG`.

| Image | Health |
| --- | --- |
| NUCLEO-L496ZG flight and Golden, Pico W | Checks every 500 ms |
| F746 Golden | Disabled |
| Default `linux` | No hardware watchdog or `health` command |
| `native_sim` health tests | Enabled explicitly |

Deadline checks run in a preemptible thread named `health`. The priority order
is provisional, lowest number first.

| Thread | Priority | Symbol |
| --- | --- | --- |
| CSP router | 0 | `CONFIG_KFSW_CSP_ROUTER_PRIORITY` |
| Supervisor | 1 | `CONFIG_KFSW_HEALTH_SUPERVISOR_PRIORITY` |
| System workqueue | 2 | `CONFIG_SYSTEM_WORKQUEUE_PRIORITY` when the queue heartbeat is on |
| Main | 3 | `CONFIG_MAIN_THREAD_PRIORITY` when health is on |

- The queue runs above main so a long startup stage cannot starve the
  `sys_workq` heartbeat.
- The build requires a supervisor priority of 0 or above. With the queue
  heartbeat on, the system workqueue's priority number must be greater than
  the supervisor's.
- `CONFIG_KFSW_HEALTH_SUPERVISOR_STACK_SIZE` sets the stack. Its default of
  1536 is provisional until measured on the target.

| Option | Default | Effect |
| --- | --- | --- |
| `CONFIG_KFSW_HEALTH` | off | The service |
| `CONFIG_KFSW_HEALTH_MAX_COMPONENTS` | 8 (1 to 32) | Components that may register |
| `CONFIG_KFSW_HEALTH_INTERVAL_MS` | 1000 (50 to 60000) | How often deadlines are checked |
| `CONFIG_KFSW_HEALTH_SUPERVISOR_PRIORITY` | 1 (0 to 14) | Priority of the `health` thread. Provisional. |
| `CONFIG_KFSW_HEALTH_QUEUE_HEARTBEAT` | on | Watch the system workqueue as `sys_workq` |
| `CONFIG_KFSW_HEALTH_SLOTS` | on in the application | Publish each named component in table 31 |
| `CONFIG_KFSW_HEALTH_SLOTS_HEADER` | `kfsw/app/health_slots.h` | The header naming this composition's slots |

`health_interval_ms` changes the check interval from the next wait. It refuses
a value slower than the watchdog feed interval.

## Startup supervision

`CONFIG_KFSW_APP_STARTUP_SUPERVISION` is on by default when health is on.
`app/src/main.c` makes these calls.

1. `kfsw_health_startup_begin()` starts `identity` immediately after the
   watchdog is armed.
2. `kfsw_health_startup_next()` starts each later stage.
3. `kfsw_health_start()` runs after the readiness work.

Without this option, `kfsw_health_start()` takes the watchdog over once the
application and the CSP probe are registered.

The phase moves from `none` to `startup` to `runtime`. A startup failure moves
it to `failed` and it stays there.

**Before flight**, measure the stage budgets, queue period and deadline,
takeover limit, and supervisor and main-thread priorities on the target board.
All of them are provisional.

- Stage IDs only move forward. A disabled stage may be skipped. A repeated or
  backward ID returns `-EPERM` before the stage ends and does not renew the
  current budget.
- `kfsw_health_startup_begin()` waits at most
  `CONFIG_KFSW_HEALTH_TAKEOVER_TIMEOUT_MS` (default 1000 ms, provisional) for
  the `health` thread to take the watchdog over and evaluate once.
- `kfsw_platform_watchdog_release()` returns without waiting. After that the
  keep-alive cannot feed again, even from a handler that was already running.

These failures latch `failed` and stop feeding for good
(`kfsw_platform_watchdog_stop_feeding()`).

| `failure` | Cause |
| --- | --- |
| `budget` | The current stage runs past its budget |
| `takeover` | The takeover is not acknowledged in time, or the release fails for any reason other than a missing watchdog |
| `no_watchdog` | No watchdog is bound. A reset cannot be guaranteed |

The service state then reads faulted, `feeding` reads no and `faulted_by`
names the stage. No later report or health call can clear the latch. The
watchdog resets the board.

Startup checks the stage budget, and `sys_workq` when the queue heartbeat is
on. Other components count as just reported when runtime begins. The queue
heartbeat keeps its age.

A runtime fault can recover. If the component reports again before the
watchdog expires, the next check feeds again. When the driver refuses a feed,
`kfsw_health_evaluate()` returns its error, `feeding` goes to no and the feed
counter stays unchanged.

### System workqueue

`CONFIG_KFSW_HEALTH_QUEUE_HEARTBEAT` (on by default) registers an internal
component named `sys_workq`. It reports only when a short work item runs on the
system workqueue.

| Setting | Symbol | Provisional default |
| --- | --- | --- |
| Period | `CONFIG_KFSW_HEALTH_QUEUE_PERIOD_MS` | 250 ms |
| Deadline | `CONFIG_KFSW_HEALTH_QUEUE_DEADLINE_MS` | 3000 ms |

`kfsw_health_report()` and `kfsw_health_unregister()` on that handle return
`-EPERM`. The composition publishes it as health slot 4 in
`app/include/kfsw/app/health_slots.h`. The CSP probe has its own thread so a
slow reply does not delay the heartbeat or UART receive work.

To test the reset, run `health block-workqueue confirm`. It blocks the system
workqueue until the board resets, and refuses without `confirm`. The command
exists when the queue heartbeat is on. Once runtime supervision has started,
`health status` shows this until the reset.

```text
state: faulted
feeding: no
faulted_by: sys_workq
```

### Command server<!-- {#health_command_server} -->

The CSP command server registers as `command`, health slot 5, when it starts.
It runs one request at a time, so a stuck handler blocks every other remote
command. It then misses `CONFIG_KFSW_COMMAND_HEALTH_DEADLINE_MS` (180 s by
default) and the watchdog resets the node.

The server reports before it waits for a request, before the handler and
before the reply. Size the deadline for the longest interval between reports.

| Contribution | Limit |
| --- | --- |
| Waiting for a request | Up to 120 s |
| RDP reply | Up to 60 s |
| All remote entries in `hk_define`, sharing `CONFIG_KFSW_PARAM_LIST_TIMEOUT_MS` | 10 s by default |
| Configuration lock and storage latency | Allow for these too |

If no health slot is free, the server starts and logs a warning.

### Stage budgets

These defaults from `app/Kconfig.startup` are provisional and unmeasured. Each
budget is 10 to 600000 ms. The boot-delay allowance is 10 to 60000 ms.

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

- `kfsw_health_start()` ends `ready` and enters runtime. The `ready` budget
  covers the shell settings, the supply watch, the native host clock and the
  journal.
- `CONFIG_KFSW_PARAM` enables stages 5–7 and their budgets. `param_restore`
  and `boot_delay` run only after parameter initialization succeeds.
- The boot-delay budget is the restored delay, at most 65535 ms, plus the
  allowance.
- Without CSP, startup skips `csp` and `remote`. The other IDs stay fixed.
- Automatic trial confirmation, when enabled, requires runtime health and
  zero startup failures.

| Composition | Configuration | `tools/ci/golden.py` check |
| --- | --- | --- |
| NUCLEO Golden, `nucleo_l496zg` | `config/profiles/nucleo-golden.conf` sets a 500 ms check interval and `CONFIG_KFSW_HEALTH_TIMING=n` | Requires health, startup supervision and the queue heartbeat. Forbids timing capture |
| F746 recovery, `nucleo_f746zg` | `config/profiles/f746-minimal.conf` sets `CONFIG_KFSW_HEALTH=n` | Does not require health |

### How long until a fault is seen

| Symbol | Meaning |
| --- | --- |
| Dq | `CONFIG_KFSW_HEALTH_QUEUE_DEADLINE_MS` |
| P | `CONFIG_KFSW_HEALTH_INTERVAL_MS`, the supervisor period |
| J | How late that wait can return. `CONFIG_KFSW_HEALTH_TIMING` reports the longest value seen as `late_max_ms` |
| Tmax | The watchdog timeout |
| budget | The current stage budget |

| Event | Limit | Measured from |
| --- | --- | --- |
| Stalled queue diagnosed | Dq + P + J | Last heartbeat |
| Stalled queue hardware reset | Dq + P + J + Tmax | Last heartbeat |
| Long stage latched | budget + P + J | Stage start |

A runtime fault can recover before the reset. A latched stage cannot.

### Replacing the defaults

1. Enable `CONFIG_KFSW_HEALTH_TIMING`. It is off in flight images and NUCLEO
   Golden forbids it.
2. Put `@META` lines for fingerprint, profile, clock and workload in the
   capture, ahead of the `@TIMING` block.
3. Run `health timing`. It prints stage durations, takeover time, evaluation
   and queue delays, and the count of stage samples that overflowed the store.
4. Summarise the captures with `tools/startup-supervision-timing.py`.

The tool proposes values from observed maxima, which do not bound the worst
case. MCU flash latency and the physical watchdog bounds need HIL.

`health startup` prints the phase, stage, budget, elapsed and total time, and
the failure reason (`none`, `budget`, `takeover` or `no_watchdog`). The times
freeze when the phase leaves `startup`.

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

Register only once the component can report. A component that registers and
never reports resets the node.

```c
/* app/include/kfsw/app/health_slots.h */
#define KFSW_HEALTH_SLOTS(SLOT)                                                \
	SLOT(app, 0)                                                           \
	SLOT(csp, 1)                                                           \
	SLOT(kiss, 2)                                                          \
	SLOT(can, 3)                                                           \
	SLOT(sys_workq, 4)                                                     \
	SLOT(command, 5)                                                       \
	SLOT(myservice, 6)
```

The index fixes the slot's offsets on the wire. Never reuse or renumber it,
even after removing a component. The example uses slot 6 after `command`. Check that the
slot is free in your build. Table 31 holds
at most 13 slots.

`quality.sh` runs `tools/ci/health-slots.py` on the `kfsw_health_register()`
calls under `app/src`, except the shell's. It refuses these errors.

- A slot nothing registers
- A registration no slot names
- An index given twice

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

If a component reads `absent` on a build that should carry it, check for a
missing or misspelled registration. Ok is zero for the service and for a slot,
so use `> 0` in a `limits` rule.

## What happens when a component goes overdue

![One component stops reporting](../media/health-overdue.svg)

At its next check, health acts on the first component past its deadline.

1. Sets `health_state` to faulted and names the component in
   `health_faulted_by`.
2. Stops feeding the watchdog.
3. Logs the fault once.
4. Emits `KFSW_EVENT_HEALTH_FAULT` from source `health` (12, or `app` before
   ICD version 2) with the name as payload. The event ring and the journal
   keep it as protected fault evidence.
5. Writes a last-words note when `CONFIG_KFSW_LASTWORDS` is on.

Health does not restart the component.

| Next | Result |
| --- | --- |
| The component reports before the watchdog expires | The next check feeds again and withdraws the note |
| It does not report | The watchdog resets the node and the next `@BOOT` line carries `reset_cause=watchdog` |
| The fault was a latched startup failure | Feeding never resumes. See Startup supervision |

One late component resets the whole node. Set each deadline above the
component's worst cycle. The margin to recover is the watchdog timeout,
8000 ms on the NUCLEO, less the time since the last feed.

## Reacting before the reset

A `limits` rule can watch a slot and release a command before the watchdog
expires.

```text
# parameter            cmp  bound  dwell  node  action
health_csp_state       >    0      2      0     event_stats
health_app_since_ms    >    3000   1      0     event_tail 0
```

Rules live in a text file in the `limits` directory of the FTP root,
`limits.txt` by default. Each line has five whitespace-separated fields, then
the action.

- `dwell` is how many consecutive sweeps the comparison must hold.
- `node` is where the action is released.
- The action is a command from the command registry with its arguments. Shell
  commands are not accepted. A file naming an unknown command is refused whole.
- A rule fires once per crossing and re-arms when the comparison is false
  again.

**Shorten the sweep first.** Limits sweeps every 10000 ms by default, longer
than the 8000 ms watchdog timeout on the NUCLEO. Set `limits_interval_ms` so
that dwell times the interval is well below the watchdog timeout.

## Verification

The unit suites cover the service and the slots on `native_sim`:

```bash
./k-fsw/tools/ci/unit.sh -s kfsw.services.health -s kfsw.services.health.parameters
./k-fsw/tools/ci/unit.sh -s kfsw.services.startup_supervision.stage_expiry
./k-fsw/tools/ci/unit.sh -s kfsw.app.startup.staged -s kfsw.app.startup.parameter_failure
```

| Suite | Coverage |
| --- | --- |
| `tests/unit/services_startup_supervision`, allowed only on `native_sim/native/64` | Healthy stages, an expired stage, a blocked queue, a busy queue, a failed takeover, a refused feed, a full or duplicate registration, a failed heartbeat start and a build without the heartbeat |
| `health.parameters` | Ok, overdue and absent states, the age advancing, slots independent of registration order, and fixed offsets |

On hardware, with a NUCLEO L496 on its ST-LINK:

```bash
KFSW_DEBUG_SERIAL=/dev/serial/by-id/usb-...-if02 \
  ./k-fsw/tests/hil/health/health-reset.sh
```

The script checks these results.

- The healthy board stays up past three watchdog timeouts.
- Both slots read ok and their age changes.
- A component that stops reporting resets the board.
- The next boot names the watchdog, and the slots read ok afterwards.
- A component registered at run time creates no parameter.

## Quiet links and stalled receivers

The `csp` component probes this node through the router. With
`CONFIG_KFSW_CSP_LIVENESS=y`, two more fixed slots cover opened receivers.

| Component | Slot | Covers |
| --- | --- | --- |
| `kiss` | 2 | Polling UART reception or interrupt-driven KISS transmission |
| `can` | 3 | CAN reception |

Each uses `CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS`, normally 8000 ms. Crypto is
optional.

To check a receiver, run `comms uart info` or `comms can info` twice and
compare `rx_passes`. The wrapping count advances on a quiet link and freezes
when the receiver stalls.

- `kiss` reports only when every watched polling receiver advances. `can`
  reports independently.
- A receiver stays watched even if it goes missing from a later snapshot.
- A receiver that never opened is a startup failure and is not registered.
  Check UART's `receiver_opened`, because `interface_started` can survive a
  failed open.
- Quiet links keep feeding indefinitely, including between ground passes. The
  ground watchdog (24 h by default) covers ground contact.
- CAN bus-off alone raises no health fault. A node reset cannot repair an
  external bus fault and consumes a boot attempt.
- Starvation that stops a receiver from running counts as a stall.

The probe sleeps for `CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS` before each sample.
Budget for the previous ping and scheduling delay as well. The probe thread
defaults to priority 3 with a 2048-byte stack. Measure latency and stack use on
the target before changing `CONFIG_KFSW_CSP_LIVENESS_PRIORITY` or
`CONFIG_KFSW_CSP_LIVENESS_STACK_SIZE`.

After a report expires, the supervisor withholds the next feed within one
`health_interval_ms` plus scheduling delay. Measure from the last report.

Interrupt-driven KISS on NUCLEO and Pico has no polling loop, so its `kiss`
component watches the transmitter only. A link that stopped sending raises
`KFSW_EVENT_HEALTH_KISS_TX_STOPPED` once and counts in `csp_kiss_tx_stopped`.

| `health_kiss_tx_action` | Result |
| --- | --- |
| 0 (default) | `kiss` stays ok and the watchdog is fed |
| 1 | `kiss` stops reporting and the watchdog resets the node |

**Warning.** Every such reset spends a boot attempt. A transmitter that fails
soon after each start ends in Golden.

These coverage limits apply.

- A silently disabled RX interrupt on a quiet link goes undetected here. The
  `app` component, router self-ping and the ground watchdog still run.
- The UART codec worker is outside this supervision, even when the receiver
  opened successfully.
- NUCLEO Golden leaves CSP liveness off, runs health and startup supervision,
  and retains its ground watchdog.
- The F746 Golden image leaves health off. Default Linux leaves health and
  watchdog off.

### Software fault injection

| Script | Setup |
| --- | --- |
| `tests/kiss-rx-stall-smoke.sh` | Dedicated Linux diagnostics image with a counter watchdog |
| `tests/can-rx-stall-smoke.sh` | vcan0 and ground node 17. Reports NOT RUN when vcan0 is unavailable |

Both scripts do the following.

1. Leave the link quiet for more than three deadlines and check increasing
   feeds.
2. Discover the RX thread ID and suspend it.
3. Check frozen progress and feeds with `faulted_by` naming the link.
4. Report hosted reset evidence separately.

A hosted result is software evidence only.

### Hardware procedure

HIL: NOT RUN. A person must observe and record this procedure.

Build NUCLEO-L496ZG with `config/profiles/nucleo-can.conf` and its overlay,
plus `tests/hil/fwu/flight-diagnostics.conf`, `CONFIG_KERNEL_SHELL=y`,
`CONFIG_THREAD_MONITOR=y`, `CONFIG_THREAD_NAME=y`, `CONFIG_INIT_STACKS=y` and
`CONFIG_THREAD_STACK_INFO=y`. This diagnostics image adds the thread suspend
and resume commands and differs from the flight image.

Confirm by hand which `/dev/serial/by-id/...` path is the ST-LINK console.

| Link | Wiring and rate | Peer |
| --- | --- | --- |
| CAN | External transceiver on PD0/PD1, termination and common ground, PCAN `can0` at 500 kbit/s | 17 |
| KISS | USART3 PD8 TX/PD9 RX, crossed FTDI wiring, common ground, 3.3 V logic, 115200 baud | 1 |

Board node is 2.

1. Record image and dependency SHAs, device IDs, effective routes on both ends,
   interfaces and the initial boot-budget state.
2. Leave both links quiet for at least 30 seconds and more than three
   deadlines. Confirm `state: ok`, `feeding: yes`, increasing `feeds`, no reset.
3. Ping both ways on CAN and KISS. Record `tx/rx/txerr/rxerr/drop/frame`.
4. Run `kernel thread list`, find `csp_rx_CAN`, and copy its hexadecimal ID.
   Run `kernel thread suspend <hex-id>` once. Names are not accepted as IDs.
5. Record frozen CAN `rx_passes`, `faulted_by: can`, `feeding: no`, stopped
   feeds, IWDG reset, the second `@BOOT`, reset cause and recovery.
6. Record the boot attempts spent. Get approval before repeating the test,
   because resets can exhaust the flight boot budget and enter Golden.
7. Check `health list` after reboot. With `CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT=y`,
   `kiss` monitors transmission. There is no polling receiver to suspend.
